// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <openssl/evp.h>
#include <set>
#include <string>
#include <vector>

using UInt32 = uint32_t;
using IOByteCount = size_t;
using IOReturn = int32_t;
using uid_t = uint32_t;

constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnError = static_cast<IOReturn>(0xe00002bc);
constexpr IOReturn kIOReturnNoMemory = static_cast<IOReturn>(0xe00002bd);
constexpr IOReturn kIOReturnVMError = static_cast<IOReturn>(0xe00002c0);
constexpr IOReturn kIOReturnNotPrivileged = static_cast<IOReturn>(0xe00002c1);
constexpr IOReturn kIOReturnBadArgument = static_cast<IOReturn>(0xe00002c2);
constexpr IOReturn kIOReturnNoSpace = static_cast<IOReturn>(0xe00002d6);
constexpr IOReturn kIOReturnNotReady = static_cast<IOReturn>(0xe00002d8);
constexpr IOReturn kIOReturnNotPermitted = static_cast<IOReturn>(0xe00002e2);
constexpr IOReturn kIOReturnNotFound = static_cast<IOReturn>(0xe00002f0);
constexpr const char *kIOClientPrivilegeAdministrator = "root";

struct MockTask {
    bool admin = false;
    std::set<std::string> entitlements;
};
using task_t = MockTask *;

inline uid_t gCurrentUid = 0;
inline uid_t kauth_getuid() { return gCurrentUid; }

struct IOLock {
    std::mutex mu;
};
inline IOLock *IOLockAlloc() { return new IOLock; }
inline void IOLockFree(IOLock *l) { delete l; }
inline void IOLockLock(IOLock *l) { l->mu.lock(); }
inline void IOLockUnlock(IOLock *l) { l->mu.unlock(); }

inline void *IOMallocZero(size_t n) { return std::calloc(1, n); }
inline void IOFree(void *p, size_t) { std::free(p); }

class OSObject {
public:
    int refs = 1;
    virtual ~OSObject() = default;
    void retain() { ++refs; }
    virtual void release() { if (--refs == 0) delete this; }
};

class OSBoolean final : public OSObject {
public:
    void release() override {}
};
inline OSBoolean gTrueBoolean;
constexpr OSObject *kOSBooleanTrue = &gTrueBoolean;

class OSData final : public OSObject {
public:
    std::vector<uint8_t> data;
    size_t getLength() const { return data.size(); }
    const void *getBytesNoCopy() const { return data.empty() ? nullptr : data.data(); }
};

#define OSDynamicCast(type, obj) dynamic_cast<type *>(obj)

struct IORegistryPlane {};
inline const IORegistryPlane gDTPlane{};
inline const IORegistryPlane *gIODTPlane = &gDTPlane;

inline OSData gChosenChipId;
inline bool gHasChosen = true;

class IORegistryEntry : public OSObject {
public:
    static IORegistryEntry *fromPath(const char *path, const IORegistryPlane *)
    {
        if (!gHasChosen || std::strcmp(path, "/chosen") != 0)
            return nullptr;
        return new IORegistryEntry;
    }
    OSObject *getProperty(const char *key)
    {
        if (std::strcmp(key, "unique-chip-id") == 0 && !gChosenChipId.data.empty())
            return &gChosenChipId;
        return nullptr;
    }
};

class OSDictionary : public OSObject {};

class IOMemoryDescriptor : public OSObject {
public:
    uint8_t bytes[512]{};
    size_t length = sizeof(bytes);
    unsigned prepared = 0, completed = 0;
    IOReturn prepareResult = kIOReturnSuccess;
    size_t getLength() const { return length; }
    IOReturn prepare() { ++prepared; return prepareResult; }
    IOReturn complete() { ++completed; return kIOReturnSuccess; }
    IOByteCount readBytes(size_t offset, void *dst, size_t n) const
    {
        std::memcpy(dst, bytes + offset, n);
        return n;
    }
    IOByteCount writeBytes(size_t offset, const void *src, size_t n)
    {
        std::memcpy(bytes + offset, src, n);
        return n;
    }
};

struct IOExternalMethodArguments {
    const uint64_t *scalarInput = nullptr;
    uint32_t scalarInputCount = 0;
    uint64_t *scalarOutput = nullptr;
    uint32_t scalarOutputCount = 0;
    void *structureOutput = nullptr;
    uint32_t structureOutputSize = 0;
    IOMemoryDescriptor *structureOutputDescriptor = nullptr;
    uint32_t structureOutputDescriptorSize = 0;
    const void *structureInput = nullptr;
    uint32_t structureInputSize = 0;
    IOMemoryDescriptor *structureInputDescriptor = nullptr;
    uint32_t structureInputDescriptorSize = 0;
};

struct IOExternalMethodDispatch {};
class IOService;

class IOUserClient : public OSObject {
public:
    bool started = false, terminated = false;
    static IOReturn clientHasPrivilege(void *security, const char *privilege)
    {
        auto *task = static_cast<MockTask *>(security);
        if (task && task->admin && std::strcmp(privilege, kIOClientPrivilegeAdministrator) == 0)
            return kIOReturnSuccess;
        return kIOReturnNotPrivileged;
    }
    static OSObject *copyClientEntitlement(task_t task, const char *name)
    {
        if (task && task->entitlements.count(name))
            return kOSBooleanTrue;
        return nullptr;
    }
    virtual bool initWithTask(task_t, void *, UInt32, OSDictionary *) { return true; }
    bool attach(IOService *) { return true; }
    void detach(IOService *) {}
    virtual bool start(IOService *) { started = true; return true; }
    void terminate() { terminated = true; }
    virtual IOReturn clientClose() { return kIOReturnSuccess; }
    virtual IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch * = nullptr,
                                    OSObject * = nullptr, void * = nullptr) = 0;
};

#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, base)

class IOService : public OSObject {
public:
    unsigned publications = 0, stops = 0;
    virtual bool start(IOService *) { return true; }
    virtual void stop(IOService *) { ++stops; }
    virtual void free() {}
    void setName(const char *) {}
    bool setProperty(const char *, bool) { return true; }
    void registerService() { ++publications; }
    virtual IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) = 0;
    virtual IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **) = 0;
};

constexpr size_t SHA256_DIGEST_LENGTH = 32;
struct SHA256_CTX {
    EVP_MD_CTX *md = nullptr;
};
inline void SHA256_Init(SHA256_CTX *ctx)
{
    ctx->md = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx->md, EVP_sha256(), nullptr);
}
inline void SHA256_Update(SHA256_CTX *ctx, const void *data, size_t len)
{
    EVP_DigestUpdate(ctx->md, data, len);
}
inline void SHA256_Final(void *digest, SHA256_CTX *ctx)
{
    unsigned int outLen = 0;
    EVP_DigestFinal_ex(ctx->md, static_cast<unsigned char *>(digest), &outLen);
    EVP_MD_CTX_free(ctx->md);
    ctx->md = nullptr;
}
