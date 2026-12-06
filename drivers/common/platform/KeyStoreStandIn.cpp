// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, NativeKeyStoreEvents contributors. All rights reserved.
//
// Software AppleKeyStore service adapted from UniXNU/AppleKeyStoreState (pins/keystore.lock.toml).
// Provides the device/system keybag (handles 0 and -3) for bluetoothd link keys and one deterministic
// software keybag per user UID (UID >= 500, handles -uid and session alias -2) for secd's Data Protection
// Keychain and applekeystored's user.kb load/unlock lifecycle. All wrapping uses a software 8-byte truncated
// SHA-256 MAC and SHA-256 counter-mode XOR stream keyed from /chosen/unique-chip-id (with UID and class
// domain separation for user bags) — not hardware SEP protection and not RFC 3394 AES Key Wrap.
//
// Access is governed by a capability whitelist table (kClientPolicy). Unlisted callers (loginwindow,
// keybagd, opendirectoryd, APFS, LocalAuthenticationRemoteService, authd, SecurityAgent) receive
// kIOReturnNotReady on open(), and unauthorized -uid device-state queries return kIOReturnNotFound
// (matching upstream AppleKeyStoreState) so LocalAuthentication stays on OpenDirectory / acm_fastsim=1.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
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
constexpr uint32_t kSelCreateBag = 2, kSelSaveBag = 3, kSelUnloadBag = 4, kSelSetSystem = 5, kSelLoadBag = 6;
constexpr uint32_t kSelLockState = 7, kSelWrapKey = 10, kSelUnwrapKey = 11, kSelUnlockBag = 12, kSelLockBag = 13;
constexpr uint32_t kSelGetSystem = 14, kSelDeviceState = 17, kSelBagUuid = 23, kSelExtendedDeviceState = 35;
constexpr uint32_t kSelGeneration = 40, kSelCacheFlow = 160;

constexpr size_t kMinChipIdBytes = 8, kTagBytes = 8, kMaxKeyBytes = 256, kUserBlobBytes = 24;
constexpr uint64_t kSystemHandle = 0, kLockedState = 1, kUnlockedSinceBoot = 4;
constexpr uint32_t kStateFlags = 4, kUnlockedState = 0, kMinUserUid = 500;
constexpr int32_t kStagingHandle = 1, kSessionHandle = -2;
constexpr IOReturn kAksError = static_cast<IOReturn>(0xe00002bc);
constexpr IOReturn kAksNotFound = static_cast<IOReturn>(0xe00002f0);  // kIOReturnNotFound -> MobileKeyBag -8

// Capabilities granted by kClientPolicy on open().
constexpr uint32_t kCapState = 1u << 0;  // read-only system keybag state
constexpr uint32_t kCapKeys  = 1u << 1;  // wrap/unwrap keys and own session/user keybag crypto
constexpr uint32_t kCapBags  = 1u << 2;  // create/save/load/set_system/unlock/lock/unload user keybags

struct ClientRule {
    const char *entitlement;
    const char *requiredAlso;
    bool requireAdmin;
    uint32_t caps;
};

// Entitlement-to-capability policy table (evaluated additively in open(); add rows here without changing structure).
// Verified against macOS 27.3 (26C5035r) OS volume:
//   - access-keychain-keys: secd (UID 501 / root), securityd_system, coreauthd
//   - domain.select + config.set.user_uuid (root): matches only /usr/libexec/applekeystored
//     (excludes keybagd which lacks domain.select, and opendirectoryd/loginwindow/storagekitd which lack config.set.user_uuid)
//   - BluetoothServices (root): bluetoothd
constexpr ClientRule kClientPolicy[] = {
    {"com.apple.keystore.access-keychain-keys", nullptr, false, kCapState | kCapKeys},
    {"com.apple.keystore.domain.select", "com.apple.keystore.config.set.user_uuid", true, kCapState | kCapBags},
    {"com.apple.BluetoothServices", nullptr, true, kCapState},
};

void wipe(void *buf, size_t n)
{
    volatile uint8_t *p = static_cast<volatile uint8_t *>(buf);
    for (size_t i = 0; i < n; ++i)
        p[i] = 0;
}

void putLe32(uint8_t out[4], uint32_t v)
{
    out[0] = static_cast<uint8_t>(v);
    out[1] = static_cast<uint8_t>(v >> 8);
    out[2] = static_cast<uint8_t>(v >> 16);
    out[3] = static_cast<uint8_t>(v >> 24);
}

uint32_t getLe32(const uint8_t in[4])
{
    return static_cast<uint32_t>(in[0]) | (static_cast<uint32_t>(in[1]) << 8) |
           (static_cast<uint32_t>(in[2]) << 16) | (static_cast<uint32_t>(in[3]) << 24);
}

bool normHandle(uint64_t raw, int32_t &out)
{
    uint64_t hi = raw >> 32;
    if (hi != 0 && hi != 0xffffffffULL)
        return false;
    out = static_cast<int32_t>(static_cast<uint32_t>(raw));
    return !(hi == 0xffffffffULL && out >= 0);
}

bool isSystemBag(uint64_t raw)
{
    int32_t h = 0;
    return normHandle(raw, h) && (h == 0 || h == -3);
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

bool userBagUuid(uint32_t uid, uint8_t uuid[16])
{
    uint8_t dev[SHA256_DIGEST_LENGTH], digest[SHA256_DIGEST_LENGTH], ule[4];
    if (!deviceKey(dev))
        return false;
    const uint8_t label = 'V';
    putLe32(ule, uid);
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, dev, sizeof(dev));
    SHA256_Update(&ctx, &label, 1);
    SHA256_Update(&ctx, ule, sizeof(ule));
    SHA256_Final(digest, &ctx);
    memcpy(uuid, digest, 16);
    wipe(dev, sizeof(dev));
    wipe(digest, sizeof(digest));
    return true;
}

bool userClassKey(uint32_t uid, uint32_t keyclass, uint8_t key[SHA256_DIGEST_LENGTH])
{
    uint8_t dev[SHA256_DIGEST_LENGTH], uuid[16], ule[4], cle[4];
    if (!deviceKey(dev) || !userBagUuid(uid, uuid)) {
        wipe(dev, sizeof(dev));
        return false;
    }
    const uint8_t label = 'K';
    putLe32(ule, uid);
    putLe32(cle, keyclass);
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, dev, sizeof(dev));
    SHA256_Update(&ctx, &label, 1);
    SHA256_Update(&ctx, ule, sizeof(ule));
    SHA256_Update(&ctx, uuid, sizeof(uuid));
    SHA256_Update(&ctx, cle, sizeof(cle));
    SHA256_Final(key, &ctx);
    wipe(dev, sizeof(dev));
    wipe(uuid, sizeof(uuid));
    return true;
}

bool encodeUserBlob(uint32_t uid, uint8_t blob[kUserBlobBytes])
{
    uint8_t dev[SHA256_DIGEST_LENGTH], digest[SHA256_DIGEST_LENGTH];
    if (!deviceKey(dev))
        return false;
    memcpy(blob, "UKB2", 4);
    putLe32(blob + 4, 1);
    putLe32(blob + 8, uid);
    putLe32(blob + 12, 0);
    const uint8_t label = 'B';
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, dev, sizeof(dev));
    SHA256_Update(&ctx, &label, 1);
    SHA256_Update(&ctx, blob, 16);
    SHA256_Final(digest, &ctx);
    memcpy(blob + 16, digest, kTagBytes);
    wipe(dev, sizeof(dev));
    wipe(digest, sizeof(digest));
    return true;
}

bool decodeUserBlob(const uint8_t *blob, size_t len, uint32_t &uidOut)
{
    if (!blob || len != kUserBlobBytes || memcmp(blob, "UKB2", 4) != 0 ||
        getLe32(blob + 4) != 1 || getLe32(blob + 12) != 0)
        return false;
    uint32_t uid = getLe32(blob + 8);
    if (uid != 0 && uid < kMinUserUid)
        return false;
    uint8_t expected[kUserBlobBytes];
    if (!encodeUserBlob(uid, expected))
        return false;
    uint8_t diff = 0;
    for (size_t i = 16; i < kUserBlobBytes; ++i)
        diff |= static_cast<uint8_t>(expected[i] ^ blob[i]);
    wipe(expected, sizeof(expected));
    if (diff)
        return false;
    uidOut = uid;
    return true;
}

// Per-UID software keybag table: one node per UID (no fixed bag cap, no dynamic handle pool), plus one fixed
// staging slot (handle 1) for applekeystored's two-step create/load -> set_system -> unload handshake.
class UserBagStore {
    struct Node {
        uint32_t uid;
        bool registered;
        bool unlocked;
        Node *next;
    };
    struct Staging {
        bool active;
        bool unlocked;
        uint32_t uid;
    };
    IOLock *fLock = nullptr;
    Node *fHead = nullptr;
    Staging fStaging{false, false, 0};

    Node *findLocked(uint32_t uid) const
    {
        for (Node *n = fHead; n; n = n->next) {
            if (n->uid == uid)
                return n;
        }
        return nullptr;
    }

    Node *ensureLocked(uint32_t uid, bool defaultUnlocked)
    {
        if (Node *n = findLocked(uid))
            return n;
        Node *n = static_cast<Node *>(IOMallocZero(sizeof(Node)));
        if (!n)
            return nullptr;
        n->uid = uid;
        n->registered = false;
        n->unlocked = defaultUnlocked;
        n->next = fHead;
        fHead = n;
        return n;
    }

public:
    bool init()
    {
        fLock = IOLockAlloc();
        return fLock != nullptr;
    }

    void destroy()
    {
        if (!fLock)
            return;
        IOLockLock(fLock);
        Node *n = fHead;
        fHead = nullptr;
        fStaging = Staging{false, false, 0};
        IOLockUnlock(fLock);
        while (n) {
            Node *next = n->next;
            IOFree(n, sizeof(Node));
            n = next;
        }
        IOLockFree(fLock);
        fLock = nullptr;
    }

    bool ready() const { return fLock != nullptr; }

    IOReturn createBag(int32_t &handleOut)
    {
        if (!fLock)
            return kAksError;
        uint8_t dev[SHA256_DIGEST_LENGTH];
        if (!deviceKey(dev))
            return kAksError;
        wipe(dev, sizeof(dev));
        IOLockLock(fLock);
        fStaging = Staging{true, true, 0};
        IOLockUnlock(fLock);
        handleOut = kStagingHandle;
        return kIOReturnSuccess;
    }

    IOReturn loadBag(const uint8_t *blob, size_t len, int32_t &handleOut)
    {
        if (!fLock)
            return kAksError;
        uint32_t uid = 0;
        if (!decodeUserBlob(blob, len, uid))
            return kAksError;
        IOLockLock(fLock);
        fStaging = Staging{true, false, uid};
        IOLockUnlock(fLock);
        handleOut = kStagingHandle;
        return kIOReturnSuccess;
    }

    IOReturn saveBag(uint64_t rawHandle, uint8_t blob[kUserBlobBytes])
    {
        int32_t h = 0;
        if (!fLock || !normHandle(rawHandle, h))
            return kAksError;
        uint32_t uid = 0;
        bool ok = false;
        IOLockLock(fLock);
        if (h == kStagingHandle) {
            ok = fStaging.active;
            uid = fStaging.uid;
        } else if (h < -3) {
            int64_t neg = -static_cast<int64_t>(h);
            if (neg >= kMinUserUid && neg <= 0x7fffffffLL) {
                Node *n = findLocked(static_cast<uint32_t>(neg));
                if (n && n->registered) {
                    ok = true;
                    uid = n->uid;
                }
            }
        }
        IOLockUnlock(fLock);
        if (!ok)
            return kAksError;
        return encodeUserBlob(uid, blob) ? kIOReturnSuccess : kAksError;
    }

    IOReturn setSystem(uint64_t rawHandle, uint64_t rawTarget, uint32_t callerUid)
    {
        int32_t h = 0, t = 0;
        if (!fLock || !normHandle(rawHandle, h) || !normHandle(rawTarget, t) || h != kStagingHandle)
            return kAksError;
        uint32_t uid = 0;
        if (t == 0)
            uid = 0;
        else if (t == -3)
            uid = callerUid;
        else if (t >= static_cast<int32_t>(kMinUserUid))
            uid = static_cast<uint32_t>(t);
        else
            return kAksError;
        IOLockLock(fLock);
        if (!fStaging.active || (uid != 0 && fStaging.uid != 0 && fStaging.uid != uid)) {
            IOLockUnlock(fLock);
            return kAksError;
        }
        IOReturn rc = kIOReturnSuccess;
        if (uid >= kMinUserUid) {
            Node *n = ensureLocked(uid, fStaging.unlocked);
            if (!n) {
                rc = kIOReturnNoMemory;
            } else {
                n->registered = true;
                n->unlocked = fStaging.unlocked;
                fStaging.uid = uid;
            }
        }
        IOLockUnlock(fLock);
        return rc;
    }

    IOReturn unloadBag(uint64_t rawHandle)
    {
        int32_t h = 0;
        if (!fLock || !normHandle(rawHandle, h))
            return kAksError;
        bool ok = false;
        IOLockLock(fLock);
        if (h == kStagingHandle) {
            ok = fStaging.active;
            fStaging = Staging{false, false, 0};
        } else if (h < -3) {
            int64_t neg = -static_cast<int64_t>(h);
            if (neg >= kMinUserUid && neg <= 0x7fffffffLL) {
                if (Node *n = findLocked(static_cast<uint32_t>(neg)); n && n->registered) {
                    n->registered = false;
                    n->unlocked = false;
                    ok = true;
                }
            }
        }
        IOLockUnlock(fLock);
        return ok ? kIOReturnSuccess : kAksError;
    }

    IOReturn setUnlocked(uint64_t rawHandle, bool unlocked)
    {
        int32_t h = 0;
        if (!fLock || !normHandle(rawHandle, h))
            return kAksError;
        IOReturn rc = kAksError;
        IOLockLock(fLock);
        if (h == kStagingHandle) {
            if (fStaging.active) {
                fStaging.unlocked = unlocked;
                if (fStaging.uid >= kMinUserUid) {
                    if (Node *n = ensureLocked(fStaging.uid, unlocked))
                        n->unlocked = unlocked;
                }
                rc = kIOReturnSuccess;
            }
        } else if (h < -3) {
            int64_t neg = -static_cast<int64_t>(h);
            if (neg >= kMinUserUid && neg <= 0x7fffffffLL) {
                Node *n = ensureLocked(static_cast<uint32_t>(neg), unlocked);
                if (!n) {
                    rc = kIOReturnNoMemory;
                } else {
                    n->unlocked = unlocked;
                    rc = kIOReturnSuccess;
                }
            }
        }
        IOLockUnlock(fLock);
        return rc;
    }

    bool queryStaging(uint32_t &uidOut, bool &unlockedOut) const
    {
        if (!fLock)
            return false;
        IOLockLock(fLock);
        const bool ok = fStaging.active;
        if (ok) {
            uidOut = fStaging.uid;
            unlockedOut = fStaging.unlocked;
        }
        IOLockUnlock(fLock);
        return ok;
    }

    bool queryUser(uint32_t uid, bool requireRegistered, bool &unlockedOut) const
    {
        if (!fLock || uid < kMinUserUid)
            return false;
        IOLockLock(fLock);
        const Node *n = findLocked(uid);
        bool ok = false;
        if (requireRegistered) {
            if (n && n->registered) {
                unlockedOut = n->unlocked;
                ok = true;
            }
        } else {
            unlockedOut = n ? n->unlocked : true;
            ok = true;
        }
        IOLockUnlock(fLock);
        return ok;
    }
};

// Software key wrapping: 8-byte truncated SHA-256 MAC + SHA-256 counter-mode XOR stream.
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

IOReturn readInput(IOExternalMethodArguments *args, uint8_t *buf, size_t cap, size_t &outLen)
{
    if (args->structureInputDescriptor) {
        size_t n = args->structureInputDescriptor->getLength();
        if (!n || n > cap)
            return kIOReturnBadArgument;
        IOReturn rc = args->structureInputDescriptor->prepare();
        if (rc != kIOReturnSuccess)
            return rc;
        IOByteCount got = args->structureInputDescriptor->readBytes(0, buf, n);
        args->structureInputDescriptor->complete();
        if (got != n)
            return kIOReturnVMError;
        outLen = n;
        return kIOReturnSuccess;
    }
    size_t n = args->structureInputSize;
    if (!args->structureInput || !n || n > cap)
        return kIOReturnBadArgument;
    memcpy(buf, args->structureInput, n);
    outLen = n;
    return kIOReturnSuccess;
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

struct DerWriter {
    uint8_t *p;
    size_t cap, n = 0;
    bool ok = true;
    void put(uint8_t b) { if (n < cap) p[n++] = b; else ok = false; }
    void len(size_t l) { if (l < 0x80) put(static_cast<uint8_t>(l)); else { put(0x81); put(static_cast<uint8_t>(l)); } }
};

// Minimal big-endian two's-complement ASN.1 DER INTEGER content for signed 64-bit values (including negative -uid handles).
size_t derIntegerContent(int64_t v, uint8_t out[9])
{
    uint64_t u = static_cast<uint64_t>(v);
    uint8_t raw[8];
    for (int i = 0; i < 8; ++i)
        raw[i] = static_cast<uint8_t>(u >> (56 - 8 * i));
    size_t start = 0;
    if (v >= 0) {
        while (start < 7 && raw[start] == 0)
            ++start;
        size_t n = 0;
        if (raw[start] & 0x80)
            out[n++] = 0;
        while (start < 8)
            out[n++] = raw[start++];
        return n;
    }
    while (start < 7 && raw[start] == 0xff && (raw[start + 1] & 0x80))
        ++start;
    size_t n = 0;
    while (start < 8)
        out[n++] = raw[start++];
    return n;
}

size_t encodeDeviceState(uint8_t *out, size_t capacity, int64_t sls, int64_t bh)
{
    struct Entry { const char *key; int64_t value; };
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
    uint32_t fCaps = 0;
    uint32_t fUid = 0;

    bool hasCap(uint32_t cap) const { return (fCaps & cap) != 0; }

    // Resolves a non-system user-bag handle into (uid, canonical handle, unlocked state).
    // Returns kIOReturnSuccess, kAksNotFound (unregistered or unauthorized -uid), or kAksError.
    IOReturn resolveUser(uint64_t raw, bool forCrypto, uint32_t &uidOut, int32_t &canonOut, bool &unlockedOut) const
    {
        int32_t h = 0;
        if (!fStore || !normHandle(raw, h))
            return kAksError;
        if (h == kStagingHandle) {
            if (!hasCap(kCapBags) || forCrypto)
                return kAksError;
            uint32_t uid = 0;
            bool unlocked = false;
            if (!fStore->queryStaging(uid, unlocked))
                return kAksError;
            uidOut = uid;
            canonOut = kStagingHandle;
            unlockedOut = unlocked;
            return kIOReturnSuccess;
        }
        if (h == kSessionHandle) {
            if (!hasCap(kCapKeys) || fUid < kMinUserUid)
                return kAksError;
            bool unlocked = false;
            if (!fStore->queryUser(fUid, false, unlocked))
                return kAksError;
            uidOut = fUid;
            canonOut = -static_cast<int32_t>(fUid);
            unlockedOut = unlocked;
            return kIOReturnSuccess;
        }
        if (h < -3) {
            int64_t neg = -static_cast<int64_t>(h);
            if (neg < kMinUserUid || neg > 0x7fffffffLL)
                return kAksNotFound;
            uint32_t uid = static_cast<uint32_t>(neg);
            if (hasCap(kCapBags) && !forCrypto) {
                bool unlocked = false;
                if (!fStore->queryUser(uid, true, unlocked))
                    return kAksNotFound;
                uidOut = uid;
                canonOut = h;
                unlockedOut = unlocked;
                return kIOReturnSuccess;
            }
            if (hasCap(kCapKeys) && fUid >= kMinUserUid && uid == fUid) {
                bool unlocked = false;
                if (!fStore->queryUser(uid, false, unlocked))
                    return kAksError;
                uidOut = uid;
                canonOut = h;
                unlockedOut = unlocked;
                return kIOReturnSuccess;
            }
            return kAksNotFound;
        }
        return kAksError;
    }

    bool resolveCryptoKey(uint64_t handle, uint64_t keyclass, uint8_t key[SHA256_DIGEST_LENGTH]) const
    {
        if (isSystemBag(handle))
            return deviceKey(key);
        uint32_t uid = 0;
        int32_t canon = 0;
        bool unlocked = false;
        return resolveUser(handle, true, uid, canon, unlocked) == kIOReturnSuccess && unlocked &&
               userClassKey(uid, static_cast<uint32_t>(keyclass), key);
    }

    IOReturn wrapKey(IOExternalMethodArguments *args) const
    {
        if (args->scalarInputCount != 2 || !args->scalarInput || !args->scalarOutput || args->scalarOutputCount != 1)
            return kIOReturnBadArgument;
        uint8_t plain[kMaxKeyBytes], key[SHA256_DIGEST_LENGTH], blob[kTagBytes + kMaxKeyBytes];
        size_t n = 0;
        IOReturn rc = readInput(args, plain, sizeof(plain), n);
        if (rc != kIOReturnSuccess)
            return rc;
        if (!resolveCryptoKey(args->scalarInput[0], args->scalarInput[1], key)) {
            wipe(plain, sizeof(plain));
            return kAksError;
        }
        wrapTag(key, plain, n, blob);
        wrapStream(key, blob, plain, blob + kTagBytes, n);
        wipe(key, sizeof(key));
        wipe(plain, sizeof(plain));
        rc = writeOutput(args, blob, kTagBytes + n);
        wipe(blob, sizeof(blob));
        if (rc == kIOReturnSuccess)
            args->scalarOutput[0] = args->scalarInput[1];
        return rc;
    }

    IOReturn unwrapKey(IOExternalMethodArguments *args) const
    {
        if (args->scalarInputCount != 2 || !args->scalarInput || args->scalarOutputCount != 0)
            return kIOReturnBadArgument;
        uint8_t blob[kTagBytes + kMaxKeyBytes], plain[kMaxKeyBytes], key[SHA256_DIGEST_LENGTH], tag[kTagBytes];
        size_t n = 0;
        IOReturn rc = readInput(args, blob, sizeof(blob), n);
        if (rc != kIOReturnSuccess)
            return rc;
        if (n <= kTagBytes) {
            wipe(blob, sizeof(blob));
            return kIOReturnBadArgument;
        }
        if (!resolveCryptoKey(args->scalarInput[0], args->scalarInput[1], key)) {
            wipe(blob, sizeof(blob));
            return kAksError;
        }
        n -= kTagBytes;
        wrapStream(key, blob, blob + kTagBytes, plain, n);
        wrapTag(key, plain, n, tag);
        uint8_t diff = 0;
        for (size_t i = 0; i < kTagBytes; ++i)
            diff |= static_cast<uint8_t>(tag[i] ^ blob[i]);
        rc = diff ? kAksError : writeOutput(args, plain, n);
        wipe(key, sizeof(key));
        wipe(plain, sizeof(plain));
        wipe(blob, sizeof(blob));
        return rc;
    }

    IOReturn bagUuid(IOExternalMethodArguments *args) const
    {
        if (args->scalarInputCount != 1 || !args->scalarInput)
            return kIOReturnBadArgument;
        if (!isSystemBag(args->scalarInput[0])) {
            uint32_t uid = 0;
            int32_t canon = 0;
            bool unlocked = false;
            if (resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess)
                return kAksError;
            uint8_t uuid[16];
            if (!userBagUuid(uid, uuid))
                return kAksError;
            args->scalarOutputCount = 0;
            IOReturn rc = writeOutput(args, uuid, sizeof(uuid));
            wipe(uuid, sizeof(uuid));
            return rc;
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

public:
    void configure(UserBagStore *store, uint32_t caps, uint32_t uid)
    {
        fStore = store;
        fCaps = caps;
        fUid = uid;
    }

    IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                            OSObject *, void *) override
    {
        if (!args)
            return kAksError;
        switch (selector) {
        case 0: case 9: case 26: case 27: case 55: case 101: case 102:
            args->scalarOutputCount = 0;
            return kIOReturnSuccess;
        case kSelCreateBag: {
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount > 7 || !args->scalarOutput || args->scalarOutputCount != 1)
                return kIOReturnBadArgument;
            int32_t handle = 0;
            IOReturn rc = fStore ? fStore->createBag(handle) : kAksError;
            if (rc == kIOReturnSuccess)
                args->scalarOutput[0] = static_cast<uint64_t>(static_cast<int64_t>(handle));
            return rc;
        }
        case kSelSaveBag: {
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            uint8_t blob[kUserBlobBytes];
            IOReturn rc = fStore ? fStore->saveBag(args->scalarInput[0], blob) : kAksError;
            if (rc == kIOReturnSuccess)
                rc = writeOutput(args, blob, sizeof(blob));
            wipe(blob, sizeof(blob));
            return rc;
        }
        case kSelUnloadBag:
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            return fStore ? fStore->unloadBag(args->scalarInput[0]) : kAksError;
        case kSelSetSystem:
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount < 2 || args->scalarInputCount > 5 || !args->scalarInput ||
                args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            return fStore ? fStore->setSystem(args->scalarInput[0], args->scalarInput[1], fUid) : kAksError;
        case kSelLoadBag: {
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount != 0 || !args->scalarOutput || args->scalarOutputCount != 1)
                return kIOReturnBadArgument;
            uint8_t blob[kUserBlobBytes];
            size_t n = 0;
            IOReturn rc = readInput(args, blob, sizeof(blob), n);
            if (rc != kIOReturnSuccess)
                return rc;
            int32_t handle = 0;
            rc = fStore ? fStore->loadBag(blob, n, handle) : kAksError;
            wipe(blob, sizeof(blob));
            if (rc == kIOReturnSuccess)
                args->scalarOutput[0] = static_cast<uint64_t>(static_cast<int64_t>(handle));
            return rc;
        }
        case kSelUnlockBag:
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount < 1 || args->scalarInputCount > 5 || !args->scalarInput ||
                args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            return fStore ? fStore->setUnlocked(args->scalarInput[0], true) : kAksError;
        case kSelLockBag:
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            return fStore ? fStore->setUnlocked(args->scalarInput[0], false) : kAksError;
        case kSelCacheFlow: {
            if (args->scalarInputCount > 0) {
                if (!args->scalarInput)
                    return kAksError;
                uint32_t uid = 0;
                int32_t canon = 0;
                bool unlocked = false;
                if (!isSystemBag(args->scalarInput[0]) &&
                    resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess)
                    return kAksError;
            }
            args->scalarOutputCount = 0;
            return kIOReturnSuccess;
        }
        case kSelGetSystem: {
            if (args->scalarOutputCount < 1 || !args->scalarOutput)
                return kIOReturnBadArgument;
            if (args->scalarInputCount == 0) {
                args->scalarOutput[0] = kSystemHandle;
                args->scalarOutputCount = 1;
                return kIOReturnSuccess;
            }
            if (args->scalarInputCount != 1 || !args->scalarInput)
                return kIOReturnBadArgument;
            int32_t req = 0;
            if (!normHandle(args->scalarInput[0], req))
                return kAksError;
            if (req == 0 || (req == -3 && fUid == 0)) {
                args->scalarOutput[0] = kSystemHandle;
                args->scalarOutputCount = 1;
                return kIOReturnSuccess;
            }
            uint32_t targetUid = 0;
            if (req == -3 && fUid >= kMinUserUid)
                targetUid = fUid;
            else if (req >= static_cast<int32_t>(kMinUserUid))
                targetUid = static_cast<uint32_t>(req);
            else
                return kAksError;
            bool unlocked = false;
            bool ok = false;
            if (hasCap(kCapBags))
                ok = fStore && fStore->queryUser(targetUid, true, unlocked);
            else if (hasCap(kCapKeys) && fUid >= kMinUserUid && targetUid == fUid)
                ok = fStore && fStore->queryUser(targetUid, false, unlocked);
            if (!ok)
                return kAksNotFound;
            args->scalarOutput[0] = static_cast<uint64_t>(static_cast<int64_t>(-static_cast<int32_t>(targetUid)));
            args->scalarOutputCount = 1;
            return kIOReturnSuccess;
        }
        case kSelLockState: {
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 1 || !args->scalarOutput)
                return kIOReturnBadArgument;
            if (isSystemBag(args->scalarInput[0])) {
                args->scalarOutput[0] = kUnlockedSinceBoot;
                return kIOReturnSuccess;
            }
            uint32_t uid = 0;
            int32_t canon = 0;
            bool unlocked = false;
            if (resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess)
                return kAksError;
            args->scalarOutput[0] = unlocked ? kUnlockedSinceBoot : kLockedState;
            return kIOReturnSuccess;
        }
        case kSelDeviceState:
        case kSelExtendedDeviceState: {
            if (args->scalarInputCount > 1 || args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            int64_t sls = kUnlockedState, bh = 0;
            if (args->scalarInputCount == 1) {
                if (!args->scalarInput)
                    return kAksError;
                if (!isSystemBag(args->scalarInput[0])) {
                    uint32_t uid = 0;
                    int32_t canon = 0;
                    bool unlocked = false;
                    IOReturn rc = resolveUser(args->scalarInput[0], false, uid, canon, unlocked);
                    if (rc != kIOReturnSuccess)
                        return rc;
                    sls = unlocked ? kUnlockedState : kLockedState;
                    bh = canon;
                }
            }
            uint8_t der[160];
            size_t n = encodeDeviceState(der, sizeof(der), sls, bh);
            return n ? writeOutput(args, der, n) : kIOReturnNoSpace;
        }
        case kSelWrapKey:
            return hasCap(kCapKeys) ? wrapKey(args) : kIOReturnNotPermitted;
        case kSelUnwrapKey:
            return hasCap(kCapKeys) ? unwrapKey(args) : kIOReturnNotPermitted;
        case kSelBagUuid:
            return bagUuid(args);
        case kSelGeneration: {
            if (args->scalarInputCount != 2 || !args->scalarInput || !args->scalarOutput || args->scalarOutputCount != 1)
                return kIOReturnBadArgument;
            if (!isSystemBag(args->scalarInput[0])) {
                uint32_t uid = 0;
                int32_t canon = 0;
                bool unlocked = false;
                if (resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess)
                    return kAksError;
            }
            args->scalarOutput[0] = 0;
            return kIOReturnSuccess;
        }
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
        if (!out || !task || !fStore.ready())
            return kIOReturnNotReady;
        const bool isAdmin =
            IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
        uint32_t caps = 0;
        for (const ClientRule &rule : kClientPolicy) {
            if (rule.requireAdmin && !isAdmin)
                continue;
            if (!hasEntitlement(task, rule.entitlement))
                continue;
            if (rule.requiredAlso && !hasEntitlement(task, rule.requiredAlso))
                continue;
            caps |= rule.caps;
        }
        if (!caps)
            return kIOReturnNotReady;
        AppleKeyStoreUserClient *client = new AppleKeyStoreUserClient;
        if (!client)
            return kIOReturnNoMemory;
        client->configure(&fStore, caps, static_cast<uint32_t>(kauth_getuid()));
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

    void stop(IOService *provider) override
    {
        fStore.destroy();
        IOService::stop(provider);
    }

    void free() override
    {
        fStore.destroy();
        IOService::free();
    }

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
