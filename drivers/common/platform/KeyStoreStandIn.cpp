// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, NativeKeyStoreEvents contributors. All rights reserved.
//
// System-keybag-only AppleKeyStore service adapted from UniXNU/AppleKeyStoreState (pins/keystore.lock.toml).
// Provides only the device/system keybag (handles 0 and -3) using a key derived from /chosen/unique-chip-id so
// system and session secd can wrap/unwrap system-bag keys (bluetoothd link keys, AirDrop/Rapport identity metadata),
// while bluetoothd and non-root session services/UI (sharingd, rapportd, ShareSheetUI) can query read-only
// system-bag FirstUnlock state. User keybags and loginwindow, opendirectoryd, keybagd, and APFS still receive
// kIOReturnNotReady on open or kAksError (0xe00002bc) on selectors.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/crypto/sha2.h>
#include <string.h>

namespace {
constexpr uint32_t kSelLockState = 7, kSelWrapKey = 10, kSelUnwrapKey = 11, kSelGetSystem = 14;
constexpr uint32_t kSelDeviceState = 17, kSelBagUuid = 23, kSelExtendedDeviceState = 35;
constexpr uint32_t kSelGeneration = 40, kSelCacheFlow = 160;
constexpr size_t kMinChipIdBytes = 8, kTagBytes = 8, kMaxKeyBytes = 256;
constexpr uint64_t kSystemHandle = 0, kUnlockedSinceBoot = 4;
constexpr uint32_t kStateFlags = 4, kUnlockedState = 0;
constexpr IOReturn kAksError = static_cast<IOReturn>(0xe00002bc);

void wipe(void *buf, size_t n)
{
    volatile uint8_t *p = static_cast<volatile uint8_t *>(buf);
    for (size_t i = 0; i < n; ++i)
        p[i] = 0;
}

bool isSystemBag(uint64_t raw)
{
    return raw == kSystemHandle || raw == static_cast<uint32_t>(-3) || raw == static_cast<uint64_t>(static_cast<int64_t>(-3));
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

IOReturn wrapKey(IOExternalMethodArguments *args)
{
    size_t n = args->structureInputSize;
    if (args->scalarInputCount != 2 || !args->scalarInput || !args->scalarOutput || args->scalarOutputCount != 1 ||
        !args->structureInput || !n || n > kMaxKeyBytes)
        return kIOReturnBadArgument;
    if (!isSystemBag(args->scalarInput[0]))
        return kAksError;
    uint8_t key[SHA256_DIGEST_LENGTH], blob[kTagBytes + kMaxKeyBytes];
    if (!deviceKey(key))
        return kAksError;
    const uint8_t *plain = static_cast<const uint8_t *>(args->structureInput);
    wrapTag(key, plain, n, blob);
    wrapStream(key, blob, plain, blob + kTagBytes, n);
    wipe(key, sizeof(key));
    IOReturn rc = writeOutput(args, blob, kTagBytes + n);
    if (rc == kIOReturnSuccess)
        args->scalarOutput[0] = args->scalarInput[1];
    return rc;
}

IOReturn unwrapKey(IOExternalMethodArguments *args)
{
    size_t n = args->structureInputSize;
    if (args->scalarInputCount != 2 || !args->scalarInput || args->scalarOutputCount != 0 ||
        !args->structureInput || n <= kTagBytes || n > kTagBytes + kMaxKeyBytes)
        return kIOReturnBadArgument;
    if (!isSystemBag(args->scalarInput[0]))
        return kAksError;
    uint8_t key[SHA256_DIGEST_LENGTH], plain[kMaxKeyBytes], tag[kTagBytes];
    if (!deviceKey(key))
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

IOReturn bagUuid(IOExternalMethodArguments *args)
{
    if (args->scalarInputCount != 1 || !args->scalarInput)
        return kIOReturnBadArgument;
    if (!isSystemBag(args->scalarInput[0]))
        return kAksError;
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

size_t encodeDeviceState(uint8_t *out, size_t capacity)
{
    struct Entry { const char *key; uint64_t value; };
    const Entry entries[] = {{"ss", kStateFlags}, {"sls", kUnlockedState}, {"sb", 0}, {"sfa", 0}, {"sgs", 0},
                             {"sas", 0}, {"sgpe", 0}, {"srcd", 0}, {"sms", 0}, {"bh", 0}};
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
}  // namespace

class AppleKeyStoreUserClient final : public IOUserClient {
    OSDeclareDefaultStructors(AppleKeyStoreUserClient)
    bool fCanAccessKeys = false;
public:
    void setCanAccessKeys(bool allowed) { fCanAccessKeys = allowed; }
    IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                            OSObject *, void *) override
    {
        if (!args)
            return kAksError;
        switch (selector) {
        case 0: case 4: case 5: case 9: case 12: case 13: case 26: case 27: case 55: case 101: case 102:
            args->scalarOutputCount = 0;
            return kIOReturnSuccess;
        case kSelCacheFlow:
            if (args->scalarInputCount > 0 && (!args->scalarInput || !isSystemBag(args->scalarInput[0])))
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
            if (!isSystemBag(args->scalarInput[0]))
                return kAksError;
            args->scalarOutput[0] = kUnlockedSinceBoot;
            return kIOReturnSuccess;
        case kSelDeviceState:
        case kSelExtendedDeviceState: {
            if (args->scalarInputCount > 1 || args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            if (args->scalarInputCount == 1 && (!args->scalarInput || !isSystemBag(args->scalarInput[0])))
                return kAksError;
            uint8_t der[160];
            size_t n = encodeDeviceState(der, sizeof(der));
            return n ? writeOutput(args, der, n) : kIOReturnNoSpace;
        }
        case kSelWrapKey:
            return fCanAccessKeys ? wrapKey(args) : kIOReturnNotPermitted;
        case kSelUnwrapKey:
            return fCanAccessKeys ? unwrapKey(args) : kIOReturnNotPermitted;
        case kSelBagUuid:
            return bagUuid(args);
        case kSelGeneration:
            if (args->scalarInputCount != 2 || !args->scalarInput || !args->scalarOutput || args->scalarOutputCount != 1)
                return kIOReturnBadArgument;
            if (!isSystemBag(args->scalarInput[0]))
                return kAksError;
            args->scalarOutput[0] = 0;
            return kIOReturnSuccess;
        default:
            return kAksError;
        }
    }
};
OSDefineMetaClassAndStructors(AppleKeyStoreUserClient, IOUserClient)

class AppleKeyStore final : public IOService {
    OSDeclareDefaultStructors(AppleKeyStore)
    IOReturn open(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out)
    {
        if (out)
            *out = nullptr;
        if (!out || !task)
            return kIOReturnNotReady;
        if (hasEntitlement(task, "com.apple.keystore.console") ||
            hasEntitlement(task, "com.apple.keystore.filevault") ||
            hasEntitlement(task, "com.apple.keystore.stash.access") ||
            hasEntitlement(task, "com.apple.keystore.domain.select"))
            return kIOReturnNotReady;
        const bool isAdmin =
            IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
        const bool canAccessKeys = hasEntitlement(task, "com.apple.keystore.access-keychain-keys");
        const bool canReadState =
            !isAdmin || hasEntitlement(task, "com.apple.BluetoothServices");
        if (!canAccessKeys && !canReadState)
            return kIOReturnNotReady;
        AppleKeyStoreUserClient *client = new AppleKeyStoreUserClient;
        if (!client)
            return kIOReturnNoMemory;
        client->setCanAccessKeys(canAccessKeys);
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
        if (!IOService::start(provider))
            return false;
        setName("Native keystore state service");
        if (!setProperty("NativeKeyStoreEvents", true) || !setProperty("KeyOperationsAvailable", true)) {
            IOService::stop(provider);
            return false;
        }
        registerService();
        return true;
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
