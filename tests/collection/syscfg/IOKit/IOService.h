// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host fixture for the registry operations used by DiagnosticDataReadOnly.
#pragma once
#include <cassert>
#include <cstring>

#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, base)
#define OSDynamicCast(type, value) dynamic_cast<type *>(value)
#define OSSafeReleaseNULL(value) do { if (value) value->release(); value = nullptr; } while (false)

struct OSObject {
    virtual ~OSObject() = default;
    unsigned references = 1;
    void release() { assert(references > 0); --references; }
};

struct IOService : OSObject {
    bool canStart = true;
    bool canPublish = true;
    bool registered = false;
    OSObject *source = nullptr;
    OSObject *published = nullptr;

    virtual bool start(IOService *) { return canStart; }
    OSObject *copyProperty(const char *key) {
        assert(std::strcmp(key, "syscfg-v2-data") == 0);
        if (source) ++source->references;
        return source;
    }
    bool setProperty(const char *key, OSObject *value) {
        assert(std::strcmp(key, "AppleDiagnosticDataSysCfg") == 0);
        if (canPublish) {
            published = value;
            ++published->references;
        }
        return canPublish;
    }
    void registerService() {
        assert(published && !registered);
        registered = true;
    }
    ~IOService() override { if (published) published->release(); }
};
