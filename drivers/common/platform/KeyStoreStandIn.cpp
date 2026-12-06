// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, NativeKeyStoreEvents contributors. All rights reserved.
//
// Software AppleKeyStore service adapted from UniXNU/AppleKeyStoreState (pins/keystore.lock.toml).
// Provides the device/system keybag (handles 0 and -3) for bluetoothd link keys, per-user software keybags
// (session handle -2, -uid, and dynamic handles) for secd's Data Protection Keychain using keys derived from
// /chosen/unique-chip-id and the calling UID, and read-only session lock-state queries on system bags and a
// caller's own -2/-uid handles for non-admin session daemons/UI (useractivityd, sharingd, rapportd, ShareSheetUI).
// loginwindow, opendirectoryd, keybagd and unentitled root (APFS) receive kIOReturnNotReady on open, keeping
// password changes, loginwindow and APFS on their no-SEP fallback paths.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/crypto/sha2.h>
#include <string.h>
#include <sys/kauth.h>

namespace erhai_aks {
constexpr uint32_t kSelCreateBag = 2, kSelCopyBagData = 3, kSelReleaseBag = 4, kSelLoadBag = 6;
constexpr uint32_t kSelLockState = 7, kSelWrapKey = 10, kSelUnwrapKey = 11, kSelUnlockBag = 12, kSelLockBag = 13;
constexpr uint32_t kSelGetSystem = 14, kSelDeviceState = 17, kSelBagUuid = 23, kSelExtendedDeviceState = 35;
constexpr uint32_t kSelGeneration = 40, kSelCacheFlow = 160;
constexpr size_t kMinChipIdBytes = 8, kTagBytes = 8, kMaxKeyBytes = 256, kMaxUserBags = 16, kUserBlobBytes = 36;
constexpr uint64_t kSystemHandle = 0, kLockedState = 1, kUnlockedSinceBoot = 4;
constexpr uint32_t kStateFlags = 4, kUnlockedState = 0;
constexpr int32_t kSessionHandle = -2, kMinUidHandle = 500;
constexpr IOReturn kAksError = static_cast<IOReturn>(0xe00002bc);

struct UserBag { bool active = false, unlocked = false; uint32_t uid = 0, generation = 0; uint8_t uuid[16]{}; };
void putLe32(uint8_t o[4], uint32_t v) { o[0]=v; o[1]=v>>8; o[2]=v>>16; o[3]=v>>24; }
uint32_t getLe32(const uint8_t i[4]) { return uint32_t(i[0]) | (uint32_t(i[1])<<8) | (uint32_t(i[2])<<16) | (uint32_t(i[3])<<24); }
bool normHandle(uint64_t raw, int32_t &out) {
    uint64_t hi = raw >> 32;
    if (hi != 0 && hi != 0xffffffffULL) return false;
    out = static_cast<int32_t>(static_cast<uint32_t>(raw));
    return !(hi == 0xffffffffULL && out >= 0);
}

void wipe(void *buf, size_t n)
{
    volatile uint8_t *p = static_cast<volatile uint8_t *>(buf);
    for (size_t i = 0; i < n; ++i)
        p[i] = 0;
}

bool isSystemBag(uint64_t raw)
{
    int32_t h = 0; return normHandle(raw, h) && (h == 0 || h == -3);
}

size_t readUniqueChipId(uint8_t *out, size_t capacity)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *data = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
    size_t len = data ? data->getLength() : 0;
    const uint8_t *bytes = len ? static_cast<const uint8_t *>(data->getBytesNoCopy()) : nullptr;
    uint8_t nonZero = 0;
    if (bytes && len >= kMinChipIdBytes && len <= capacity) {
        for (size_t i = 0; i < len; ++i) {
            out[i] = bytes[i];
            nonZero |= bytes[i];
        }
    } else {
        len = 0;
    }
    if (chosen)
        chosen->release();
    return nonZero ? len : 0;
}

bool deviceKey(uint8_t key[SHA256_DIGEST_LENGTH])
{
    uint8_t id[32];
    size_t n = readUniqueChipId(id, sizeof(id));
    if (!n)
        return false;
    static const char kDomain[] = "UniXNU AppleKeyStore v1";
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, kDomain, sizeof(kDomain) - 1);
    SHA256_Update(&ctx, id, n);
    SHA256_Final(key, &ctx);
    wipe(id, sizeof(id));
    return true;
}

void sha256Parts(uint8_t out[SHA256_DIGEST_LENGTH], const void *a, size_t al, const void *b = nullptr, size_t bl = 0,
                 const void *c = nullptr, size_t cl = 0, const void *d = nullptr, size_t dl = 0) {
    SHA256_CTX ctx; SHA256_Init(&ctx);
    if (al) SHA256_Update(&ctx, a, al);
    if (bl) SHA256_Update(&ctx, b, bl);
    if (cl) SHA256_Update(&ctx, c, cl);
    if (dl) SHA256_Update(&ctx, d, dl);
    SHA256_Final(out, &ctx);
}

bool defaultUserUuid(uint32_t uid, uint8_t uuid[16]) {
    uint8_t id[32], ule[4], dig[SHA256_DIGEST_LENGTH]; size_t n = readUniqueChipId(id, sizeof(id));
    if (!n) return false;
    putLe32(ule, uid);
    static const char kDom[] = "UniXNU AppleKeyStore user uuid v1";
    sha256Parts(dig, kDom, sizeof(kDom) - 1, id, n, ule, 4);
    memcpy(uuid, dig, 16); wipe(id, sizeof(id)); wipe(dig, sizeof(dig)); return true;
}
bool userClassKey(uint32_t uid, const uint8_t uuid[16], uint32_t keyclass, uint8_t out[SHA256_DIGEST_LENGTH]) {
    uint8_t id[32], bag[SHA256_DIGEST_LENGTH], ule[4], cle[4]; size_t n = readUniqueChipId(id, sizeof(id));
    if (!n) return false;
    putLe32(ule, uid); putLe32(cle, keyclass);
    static const char kBDom[] = "UniXNU AppleKeyStore user v1", kCDom[] = "UniXNU AppleKeyStore class v1";
    sha256Parts(bag, kBDom, sizeof(kBDom) - 1, id, n, ule, 4, uuid, 16);
    sha256Parts(out, kCDom, sizeof(kCDom) - 1, bag, sizeof(bag), cle, 4);
    wipe(id, sizeof(id)); wipe(bag, sizeof(bag)); return true;
}
bool userBlobTag(const uint8_t hdr[28], uint8_t tag[kTagBytes]) {
    uint8_t dev[SHA256_DIGEST_LENGTH], dig[SHA256_DIGEST_LENGTH]; const uint8_t lbl = 'K';
    if (!deviceKey(dev)) return false;
    sha256Parts(dig, dev, sizeof(dev), &lbl, 1, hdr, 28);
    memcpy(tag, dig, kTagBytes); wipe(dev, sizeof(dev)); wipe(dig, sizeof(dig)); return true;
}
bool encodeUserBlob(const UserBag &b, uint8_t out[kUserBlobBytes]) {
    memcpy(out, "UKB1", 4); putLe32(out + 4, b.uid); memcpy(out + 8, b.uuid, 16); putLe32(out + 24, 0);
    return userBlobTag(out, out + 28);
}
bool decodeUserBlob(const uint8_t *in, size_t n, uint32_t callerUid, uint32_t &uidOut, uint8_t uuidOut[16]) {
    if (!in || n != kUserBlobBytes || memcmp(in, "UKB1", 4) != 0 || getLe32(in + 24) != 0) return false;
    uint32_t uid = getLe32(in + 4); uint8_t exp[kTagBytes], diff = 0;
    if ((callerUid != 0 && uid != callerUid) || !userBlobTag(in, exp)) return false;
    for (size_t i = 0; i < kTagBytes; ++i) diff |= static_cast<uint8_t>(exp[i] ^ in[28 + i]);
    wipe(exp, sizeof(exp));
    if (diff) return false;
    uidOut = uid; memcpy(uuidOut, in + 8, 16); return true;
}
struct UserBagStore {
    IOLock *lock = nullptr; UserBag bags[kMaxUserBags]{}; uint32_t seq = 0;
    bool init() { lock = IOLockAlloc(); return lock != nullptr; }
    void destroy() { if (!lock) return; IOLockLock(lock); wipe(bags, sizeof(bags)); IOLockUnlock(lock); IOLockFree(lock); lock = nullptr; }
    int findLocked(uint32_t uid, const uint8_t uuid[16]) const {
        for (size_t i = 0; i < kMaxUserBags; ++i)
            if (bags[i].active && bags[i].uid == uid && memcmp(bags[i].uuid, uuid, 16) == 0) return static_cast<int>(i);
        return -1;
    }
    int freeSlotLocked() const { for (size_t i = 0; i < kMaxUserBags; ++i) if (!bags[i].active) return static_cast<int>(i); return -1; }
    static bool sessionUid(int32_t h, uint32_t callerUid, uint32_t &uid) {
        if (h != kSessionHandle && h > -kMinUidHandle) return false;
        uid = (h == kSessionHandle) ? callerUid : static_cast<uint32_t>(-static_cast<int64_t>(h));
        return callerUid == 0 || uid == callerUid;
    }
    bool lookupSession(int32_t h, uint32_t uid, UserBag &out, uint64_t &canon) {
        uint8_t uuid[16]; if (!defaultUserUuid(uid, uuid)) return false;
        IOLockLock(lock);
        int idx = findLocked(uid, uuid);
        if (idx >= 0) out = bags[idx]; else { out = UserBag{true, true, uid, 0, {}}; memcpy(out.uuid, uuid, 16); }
        IOLockUnlock(lock);
        canon = static_cast<uint64_t>(static_cast<uint32_t>(h)); return true;
    }
    bool resolveSession(uint64_t raw, uint32_t callerUid, UserBag &out, uint64_t &canon) {
        int32_t h = 0; uint32_t uid = 0;
        return lock && callerUid != 0 && normHandle(raw, h) && sessionUid(h, callerUid, uid) &&
               lookupSession(h, uid, out, canon);
    }
    bool resolve(uint64_t raw, uint32_t callerUid, UserBag &out, uint64_t &canon) {
        int32_t h = 0; uint32_t uid = 0;
        if (!lock || !normHandle(raw, h)) return false;
        if (sessionUid(h, callerUid, uid))
            return lookupSession(h, uid, out, canon);
        if (h < 1 || static_cast<size_t>(h) > kMaxUserBags) return false;
        IOLockLock(lock);
        const bool ok = bags[h - 1].active && (callerUid == 0 || bags[h - 1].uid == callerUid);
        if (ok) out = bags[h - 1];
        IOLockUnlock(lock);
        if (ok) canon = static_cast<uint64_t>(h);
        return ok;
    }
    IOReturn create(uint32_t uid, uint32_t &hOut, UserBag &bOut) {
        uint8_t dev[SHA256_DIGEST_LENGTH], uuid[16];
        if (!lock || !deviceKey(dev) || !defaultUserUuid(uid, uuid)) { wipe(dev, sizeof(dev)); return kAksError; }
        IOLockLock(lock);
        int idx = freeSlotLocked();
        if (idx < 0) { IOLockUnlock(lock); wipe(dev, sizeof(dev)); return kAksError; }
        if (findLocked(uid, uuid) >= 0) {
            uint8_t ule[4], sle[4], dig[SHA256_DIGEST_LENGTH]; const uint8_t lbl = 'C';
            putLe32(ule, uid); putLe32(sle, ++seq); sha256Parts(dig, dev, sizeof(dev), &lbl, 1, ule, 4, sle, 4);
            memcpy(uuid, dig, 16); wipe(dig, sizeof(dig));
        }
        bags[idx] = UserBag{true, true, uid, 0, {}}; memcpy(bags[idx].uuid, uuid, 16);
        bOut = bags[idx]; hOut = static_cast<uint32_t>(idx + 1); IOLockUnlock(lock); wipe(dev, sizeof(dev)); return kIOReturnSuccess;
    }
    IOReturn load(uint32_t callerUid, const uint8_t *blob, size_t n, uint32_t &hOut) {
        uint32_t uid = 0; uint8_t uuid[16];
        if (!lock || !decodeUserBlob(blob, n, callerUid, uid, uuid)) return kAksError;
        IOLockLock(lock);
        int idx = findLocked(uid, uuid);
        if (idx < 0 && (idx = freeSlotLocked()) >= 0) { bags[idx] = UserBag{true, false, uid, 0, {}}; memcpy(bags[idx].uuid, uuid, 16); }
        if (idx >= 0) hOut = static_cast<uint32_t>(idx + 1);
        IOLockUnlock(lock);
        return idx >= 0 ? kIOReturnSuccess : kAksError;
    }
    IOReturn mutate(uint64_t raw, uint32_t callerUid, int op) { // op: -1 release, 0 lock, 1 unlock
        int32_t h = 0; uint32_t uid = 0;
        if (!lock || !normHandle(raw, h)) return kAksError;
        if (op >= 0 && sessionUid(h, callerUid, uid)) {
            uint8_t uuid[16]; if (!defaultUserUuid(uid, uuid)) return kAksError;
            IOLockLock(lock);
            int idx = findLocked(uid, uuid);
            if (idx < 0 && (idx = freeSlotLocked()) >= 0) { bags[idx] = UserBag{true, op != 0, uid, 0, {}}; memcpy(bags[idx].uuid, uuid, 16); }
            else if (idx >= 0) bags[idx].unlocked = (op != 0);
            IOLockUnlock(lock);
            return idx >= 0 ? kIOReturnSuccess : kAksError;
        }
        if (h < 1 || static_cast<size_t>(h) > kMaxUserBags) return kAksError;
        IOLockLock(lock);
        const bool ok = bags[h - 1].active && (callerUid == 0 || bags[h - 1].uid == callerUid);
        if (ok) { if (op < 0) wipe(&bags[h - 1], sizeof(UserBag)); else bags[h - 1].unlocked = (op != 0); }
        IOLockUnlock(lock);
        return ok ? kIOReturnSuccess : kAksError;
    }
};

void wrapTag(const uint8_t key[SHA256_DIGEST_LENGTH], const uint8_t *plain, size_t n, uint8_t tag[kTagBytes])
{
    uint8_t digest[SHA256_DIGEST_LENGTH];
    const uint8_t label = 'T';
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, key, SHA256_DIGEST_LENGTH);
    SHA256_Update(&ctx, &label, 1);
    SHA256_Update(&ctx, plain, n);
    SHA256_Final(digest, &ctx);
    memcpy(tag, digest, kTagBytes);
    wipe(digest, sizeof(digest));
}

void wrapStream(const uint8_t key[SHA256_DIGEST_LENGTH], const uint8_t tag[kTagBytes],
                const uint8_t *in, uint8_t *out, size_t n)
{
    const uint8_t label = 'S';
    uint8_t digest[SHA256_DIGEST_LENGTH];
    for (size_t at = 0; at < n; at += SHA256_DIGEST_LENGTH) {
        uint8_t counter[4] = {
            static_cast<uint8_t>(at >> 5), static_cast<uint8_t>(at >> 13),
            static_cast<uint8_t>(at >> 21), static_cast<uint8_t>(at >> 29),
        };
        SHA256_CTX ctx;
        SHA256_Init(&ctx);
        SHA256_Update(&ctx, key, SHA256_DIGEST_LENGTH);
        SHA256_Update(&ctx, &label, 1);
        SHA256_Update(&ctx, tag, kTagBytes);
        SHA256_Update(&ctx, counter, sizeof(counter));
        SHA256_Final(digest, &ctx);
        for (size_t i = 0; i < SHA256_DIGEST_LENGTH && at + i < n; ++i)
            out[at + i] = in[at + i] ^ digest[i];
    }
    wipe(digest, sizeof(digest));
}

IOReturn writeOutput(IOExternalMethodArguments *args, const uint8_t *data, size_t n)
{
    if (args->structureOutputDescriptor) {
        if (n > args->structureOutputDescriptor->getLength())
            return kIOReturnNoSpace;
        IOReturn rc = args->structureOutputDescriptor->prepare();
        if (rc != kIOReturnSuccess)
            return rc;
        IOByteCount written = args->structureOutputDescriptor->writeBytes(0, data, n);
        args->structureOutputDescriptor->complete();
        if (written != n)
            return kIOReturnVMError;
        args->structureOutputDescriptorSize = static_cast<uint32_t>(n);
        return kIOReturnSuccess;
    }
    if (!args->structureOutput || n > args->structureOutputSize)
        return kIOReturnNoSpace;
    memcpy(args->structureOutput, data, n);
    args->structureOutputSize = static_cast<uint32_t>(n);
    return kIOReturnSuccess;
}

bool resolveCryptoKey(UserBagStore *store, uint32_t uid, uint64_t handle, uint64_t keyclass,
                      uint8_t key[SHA256_DIGEST_LENGTH])
{
    if (isSystemBag(handle))
        return deviceKey(key);
    UserBag bag;
    uint64_t ch = 0;
    return store && store->resolve(handle, uid, bag, ch) && bag.unlocked &&
           userClassKey(bag.uid, bag.uuid, static_cast<uint32_t>(keyclass), key);
}

IOReturn wrapKey(IOExternalMethodArguments *args, UserBagStore *store, uint32_t uid)
{
    size_t n = args->structureInputSize;
    if (args->scalarInputCount != 2 || !args->scalarInput || !args->scalarOutput || args->scalarOutputCount != 1 ||
        !args->structureInput || !n || n > kMaxKeyBytes)
        return kIOReturnBadArgument;
    uint8_t key[SHA256_DIGEST_LENGTH], blob[kTagBytes + kMaxKeyBytes];
    if (!resolveCryptoKey(store, uid, args->scalarInput[0], args->scalarInput[1], key))
        return kAksError;
    const uint8_t *plain = static_cast<const uint8_t *>(args->structureInput);
    wrapTag(key, plain, n, blob);
    wrapStream(key, blob, plain, blob + kTagBytes, n);
    wipe(key, sizeof(key));
    IOReturn rc = writeOutput(args, blob, kTagBytes + n);
    wipe(blob, sizeof(blob));
    if (rc == kIOReturnSuccess)
        args->scalarOutput[0] = args->scalarInput[1];
    return rc;
}

IOReturn unwrapKey(IOExternalMethodArguments *args, UserBagStore *store, uint32_t uid)
{
    size_t n = args->structureInputSize;
    if (args->scalarInputCount != 2 || !args->scalarInput || args->scalarOutputCount != 0 ||
        !args->structureInput || n <= kTagBytes || n > kTagBytes + kMaxKeyBytes)
        return kIOReturnBadArgument;
    uint8_t key[SHA256_DIGEST_LENGTH], plain[kMaxKeyBytes], tag[kTagBytes];
    if (!resolveCryptoKey(store, uid, args->scalarInput[0], args->scalarInput[1], key))
        return kAksError;
    const uint8_t *blob = static_cast<const uint8_t *>(args->structureInput);
    n -= kTagBytes;
    wrapStream(key, blob, blob + kTagBytes, plain, n);
    wrapTag(key, plain, n, tag);
    uint8_t diff = 0;
    for (size_t i = 0; i < kTagBytes; ++i)
        diff |= static_cast<uint8_t>(tag[i] ^ blob[i]);
    IOReturn rc = diff ? kAksError : writeOutput(args, plain, n);
    wipe(key, sizeof(key));
    wipe(plain, sizeof(plain));
    return rc;
}

IOReturn bagUuid(IOExternalMethodArguments *args, UserBagStore *store, bool canAccessKeys, uint32_t uid)
{
    if (args->scalarInputCount != 1 || !args->scalarInput)
        return kIOReturnBadArgument;
    if (!isSystemBag(args->scalarInput[0])) {
        UserBag bag; uint64_t ch = 0;
        if (!canAccessKeys || !store || !store->resolve(args->scalarInput[0], uid, bag, ch))
            return kAksError;
        args->scalarOutputCount = 0;
        return writeOutput(args, bag.uuid, sizeof(bag.uuid));
    }
    uint8_t key[SHA256_DIGEST_LENGTH], digest[SHA256_DIGEST_LENGTH];
    if (!deviceKey(key))
        return kAksError;
    const uint8_t label = 'U';
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, key, SHA256_DIGEST_LENGTH);
    SHA256_Update(&ctx, &label, 1);
    SHA256_Final(digest, &ctx);
    wipe(key, sizeof(key));
    args->scalarOutputCount = 0;
    IOReturn rc = writeOutput(args, digest, 16);
    wipe(digest, sizeof(digest));
    return rc;
}

struct DerWriter {
    uint8_t *p;
    size_t cap, n = 0;
    bool ok = true;
    void put(uint8_t b) { if (n < cap) p[n++] = b; else ok = false; }
    void len(size_t l) { if (l < 0x80) put(static_cast<uint8_t>(l)); else { put(0x81); put(static_cast<uint8_t>(l)); } }
};

size_t derIntegerContent(uint64_t v, uint8_t out[9])
{
    uint8_t raw[8];
    for (int i = 0; i < 8; ++i)
        raw[i] = static_cast<uint8_t>(v >> (56 - 8 * i));
    size_t start = 0;
    while (start < 7 && raw[start] == 0)
        ++start;
    size_t n = 0;
    if (raw[start] & 0x80)
        out[n++] = 0;
    while (start < 8)
        out[n++] = raw[start++];
    return n;
}

size_t encodeDeviceState(uint8_t *out, size_t capacity, uint64_t sls = kUnlockedState, uint64_t bh = 0)
{
    struct Entry { const char *key; uint64_t value; };
    const Entry entries[] = {{"ss", kStateFlags}, {"sls", sls}, {"sb", 0}, {"sfa", 0}, {"sgs", 0},
                             {"sas", 0}, {"sgpe", 0}, {"srcd", 0}, {"sms", 0}, {"bh", bh}};
    size_t total = 0;
    for (const Entry &e : entries) {
        uint8_t c[9];
        total += 2 + (2 + strlen(e.key)) + (2 + derIntegerContent(e.value, c));
    }
    DerWriter w{out, capacity};
    w.put(0x31);
    w.len(total);
    for (const Entry &e : entries) {
        uint8_t c[9];
        size_t kl = strlen(e.key), il = derIntegerContent(e.value, c);
        w.put(0x30);
        w.len((2 + kl) + (2 + il));
        w.put(0x0c);
        w.put(static_cast<uint8_t>(kl));
        for (size_t i = 0; i < kl; ++i)
            w.put(static_cast<uint8_t>(e.key[i]));
        w.put(0x02);
        w.put(static_cast<uint8_t>(il));
        for (size_t i = 0; i < il; ++i)
            w.put(c[i]);
    }
    return w.ok ? w.n : 0;
}

bool hasEntitlement(task_t task, const char *name)
{
    if (!task)
        return false;
    OSObject *value = IOUserClient::copyClientEntitlement(task, name);
    const bool ok = value == kOSBooleanTrue;
    if (value)
        value->release();
    return ok;
}
}  // namespace erhai_aks
using namespace erhai_aks;

class AppleKeyStoreUserClient final : public IOUserClient {
    OSDeclareDefaultStructors(AppleKeyStoreUserClient)
    UserBagStore *fStore = nullptr;
    bool fCanAccessKeys = false;
    bool fCanReadSessionState = false;
    uint32_t fUid = 0;
    bool resolveUser(uint64_t raw, UserBag &bag, uint64_t &ch) const
    {
        return fCanAccessKeys && fStore && fStore->resolve(raw, fUid, bag, ch);
    }
    bool resolveUserState(uint64_t raw, UserBag &bag, uint64_t &ch) const
    {
        return resolveUser(raw, bag, ch) ||
               (fCanReadSessionState && fStore && fStore->resolveSession(raw, fUid, bag, ch));
    }
public:
    void configure(UserBagStore *store, bool canAccessKeys, bool canReadSessionState, uint32_t uid)
    {
        fStore = store; fCanAccessKeys = canAccessKeys; fCanReadSessionState = canReadSessionState; fUid = uid;
    }
    IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                            OSObject *, void *) override
    {
        if (!args)
            return kAksError;
        UserBag bag; uint64_t ch = 0;
        switch (selector) {
        case 0: case 5: case 9: case 26: case 27: case 55: case 101: case 102:
            args->scalarOutputCount = 0;
            return kIOReturnSuccess;
        case kSelCreateBag: {
            if (!fCanAccessKeys) return kIOReturnNotPermitted;
            if (!fStore || !args->scalarOutput || args->scalarOutputCount < 1) return kIOReturnBadArgument;
            uint32_t h = 0; IOReturn rc = fStore->create(fUid, h, bag);
            if (rc != kIOReturnSuccess) return rc;
            if (args->structureOutput || args->structureOutputDescriptor) {
                uint8_t blob[kUserBlobBytes];
                rc = encodeUserBlob(bag, blob) ? writeOutput(args, blob, sizeof(blob)) : kAksError;
                wipe(blob, sizeof(blob));
                if (rc != kIOReturnSuccess) { fStore->mutate(h, fUid, -1); return rc; }
            }
            args->scalarOutput[0] = h; args->scalarOutputCount = 1; return kIOReturnSuccess;
        }
        case kSelCopyBagData: {
            if (!fCanAccessKeys) return kIOReturnNotPermitted;
            if (!fStore || args->scalarInputCount != 1 || !args->scalarInput) return kIOReturnBadArgument;
            uint8_t blob[kUserBlobBytes];
            if (isSystemBag(args->scalarInput[0]) || !resolveUser(args->scalarInput[0], bag, ch) || !encodeUserBlob(bag, blob))
                return kAksError;
            args->scalarOutputCount = 0; IOReturn rc = writeOutput(args, blob, sizeof(blob));
            wipe(blob, sizeof(blob)); return rc;
        }
        case kSelReleaseBag: case kSelUnlockBag: case kSelLockBag:
            if (args->scalarInputCount == 0 || (args->scalarInput && isSystemBag(args->scalarInput[0]))) {
                args->scalarOutputCount = 0; return kIOReturnSuccess;
            }
            if (!fCanAccessKeys) return kIOReturnNotPermitted;
            if (!fStore || !args->scalarInput) return kIOReturnBadArgument;
            args->scalarOutputCount = 0;
            return fStore->mutate(args->scalarInput[0], fUid, selector == kSelReleaseBag ? -1 : (selector == kSelUnlockBag ? 1 : 0));
        case kSelLoadBag: {
            if (!fCanAccessKeys) return kIOReturnNotPermitted;
            if (!fStore || !args->scalarOutput || args->scalarOutputCount < 1 || !args->structureInput) return kIOReturnBadArgument;
            uint32_t h = 0; IOReturn rc = fStore->load(fUid, static_cast<const uint8_t *>(args->structureInput), args->structureInputSize, h);
            if (rc == kIOReturnSuccess) { args->scalarOutput[0] = h; args->scalarOutputCount = 1; }
            return rc;
        }
        case kSelCacheFlow:
            if (args->scalarInputCount > 0 && (!args->scalarInput || (!isSystemBag(args->scalarInput[0]) && !resolveUserState(args->scalarInput[0], bag, ch))))
                return kAksError;
            args->scalarOutputCount = 0;
            return kIOReturnSuccess;
        case kSelGetSystem:
            if (args->scalarOutputCount < 1 || !args->scalarOutput)
                return kIOReturnBadArgument;
            if (args->scalarInputCount > 0 && (!args->scalarInput || !isSystemBag(args->scalarInput[0])))
                return kAksError;
            args->scalarOutput[0] = kSystemHandle;
            args->scalarOutputCount = 1;
            return kIOReturnSuccess;
        case kSelLockState:
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 1 || !args->scalarOutput)
                return kIOReturnBadArgument;
            if (isSystemBag(args->scalarInput[0])) { args->scalarOutput[0] = kUnlockedSinceBoot; return kIOReturnSuccess; }
            if (!resolveUserState(args->scalarInput[0], bag, ch)) return kAksError;
            args->scalarOutput[0] = bag.unlocked ? kUnlockedSinceBoot : kLockedState;
            return kIOReturnSuccess;
        case kSelDeviceState:
        case kSelExtendedDeviceState: {
            if (args->scalarInputCount > 1 || args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            uint64_t sls = kUnlockedState;
            if (args->scalarInputCount == 1 && (!args->scalarInput || (!isSystemBag(args->scalarInput[0]) && !resolveUserState(args->scalarInput[0], bag, ch))))
                return kAksError;
            if (args->scalarInputCount == 1 && !isSystemBag(args->scalarInput[0])) sls = bag.unlocked ? kUnlockedState : kLockedState;
            uint8_t der[160];
            size_t n = encodeDeviceState(der, sizeof(der), sls, ch);
            return n ? writeOutput(args, der, n) : kIOReturnNoSpace;
        }
        case kSelWrapKey:
            return fCanAccessKeys ? wrapKey(args, fStore, fUid) : kIOReturnNotPermitted;
        case kSelUnwrapKey:
            return fCanAccessKeys ? unwrapKey(args, fStore, fUid) : kIOReturnNotPermitted;
        case kSelBagUuid:
            return bagUuid(args, fStore, fCanAccessKeys, fUid);
        case kSelGeneration:
            if (args->scalarInputCount != 2 || !args->scalarInput || !args->scalarOutput || args->scalarOutputCount != 1)
                return kIOReturnBadArgument;
            if (!isSystemBag(args->scalarInput[0]) && !resolveUserState(args->scalarInput[0], bag, ch)) return kAksError;
            args->scalarOutput[0] = isSystemBag(args->scalarInput[0]) ? 0 : bag.generation;
            return kIOReturnSuccess;
        default:
            return kAksError;
        }
    }
};
OSDefineMetaClassAndStructors(AppleKeyStoreUserClient, IOUserClient)

class AppleKeyStore final : public IOService {
    OSDeclareDefaultStructors(AppleKeyStore)
    UserBagStore fStore;
    IOReturn open(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out)
    {
        if (out)
            *out = nullptr;
        if (!out || !task || !fStore.lock)
            return kIOReturnNotReady;
        if (hasEntitlement(task, "com.apple.keystore.console") ||
            hasEntitlement(task, "com.apple.keystore.filevault") ||
            hasEntitlement(task, "com.apple.keystore.stash.access") ||
            hasEntitlement(task, "com.apple.keystore.domain.select"))
            return kIOReturnNotReady;
        const bool isAdmin =
            IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
        const bool canAccessKeys = hasEntitlement(task, "com.apple.keystore.access-keychain-keys");
        const bool canReadSessionState = !isAdmin;
        const bool canReadSystemState = canReadSessionState || hasEntitlement(task, "com.apple.BluetoothServices");
        if (!canAccessKeys && !canReadSystemState)
            return kIOReturnNotReady;
        AppleKeyStoreUserClient *client = new AppleKeyStoreUserClient;
        if (!client)
            return kIOReturnNoMemory;
        client->configure(&fStore, canAccessKeys, canReadSessionState, static_cast<uint32_t>(kauth_getuid()));
        if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
            client->release();
            return kIOReturnError;
        }
        if (!client->start(this)) {
            client->detach(this);
            client->release();
            return kIOReturnError;
        }
        *out = client;
        return kIOReturnSuccess;
    }
public:
    bool start(IOService *provider) override
    {
        if (!IOService::start(provider) || !fStore.init())
            return false;
        setName("Native keystore state service");
        if (!setProperty("NativeKeyStoreEvents", true) || !setProperty("KeyOperationsAvailable", true)) {
            fStore.destroy();
            IOService::stop(provider);
            return false;
        }
        registerService();
        return true;
    }
    void stop(IOService *provider) override { fStore.destroy(); IOService::stop(provider); }
    void free() override { fStore.destroy(); IOService::free(); }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
    {
        return open(t, s, type, p, out);
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override
    {
        return open(t, s, type, nullptr, out);
    }
};
OSDefineMetaClassAndStructors(AppleKeyStore, IOService)
