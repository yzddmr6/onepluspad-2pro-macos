// SPDX-License-Identifier: BSD-2-Clause-Patent
// ErhaiBootMailbox: PMIC SDAM2 boot mailbox service for macOS at EL1.
//
// Reads board parameters from /chosen/erhai-boot in gIODTPlane:
//   - sdam-ppid (u64, required, 0x001..0xFFF)
//   - sdam-offset (u64, required, 0x40..0x78)
//
// Actions via IORegistryEntrySetCFProperties:
//   - "request-next" = "macos" | "linux" | "android" | "menu"
//     (kIOClientPrivilegeAdministrator): writes the Stage 0 one-shot request
//     to PMIC SDAM2 via serialized kernel SPMI helpers and clears the guard.
//   - "clear-attempts" = true (kIOClientPrivilegeAdministrator or "console"
//     for the LoginWindow/Aqua LaunchAgent, matching Nt36536.cpp): clears the
//     SDAM2 attempt counters once macOS reaches the login window or desktop.

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>

#include "../../../boot/stage0/handoff.h"

extern "C" {
int piano_sdam_read8(uint16_t ppid, uint8_t reg, uint8_t *val);
int piano_sdam_write8(uint16_t ppid, uint8_t reg, uint8_t val);
}

namespace {

unsigned parseTargetName(const char *s)
{
    if (!s) return STAGE0_ID_NONE;
    if (strcasecmp(s, "android") == 0) return STAGE0_ID_ANDROID;
    if (strcasecmp(s, "macos") == 0) return STAGE0_ID_MACOS;
    if (strcasecmp(s, "linux") == 0 || strcasecmp(s, "ubuntu") == 0) return STAGE0_ID_LINUX;
    if (strcasecmp(s, "menu") == 0) return STAGE0_ID_MENU;
    return STAGE0_ID_NONE;
}

bool readDtU64(IORegistryEntry *node, const char *name, uint64_t &out)
{
    auto *data = OSDynamicCast(OSData, node->getProperty(name));
    if (!data || data->getLength() != 8) return false;
    const auto *b = static_cast<const uint8_t *>(data->getBytesNoCopy());
    out = 0;
    for (unsigned i = 0; i < 8; ++i) {
        out |= static_cast<uint64_t>(b[i]) << (i * 8);
    }
    return true;
}

}  // namespace

class ErhaiBootMailbox : public IOService {
    OSDeclareDefaultStructors(ErhaiBootMailbox)

private:
    IOLock   *fLock;
    uint16_t  fSdamPpid;
    uint8_t   fSdamOffset;

    static int sdamRead8(void *ctx, stage0_u8 reg, stage0_u8 *val);
    static int sdamWrite8(void *ctx, stage0_u8 reg, stage0_u8 val);
    struct stage0_sdam_io sdamIo();

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void free() override;
    IOReturn setProperties(OSObject *properties) override;
};

OSDefineMetaClassAndStructors(ErhaiBootMailbox, IOService)

int ErhaiBootMailbox::sdamRead8(void *ctx, stage0_u8 reg, stage0_u8 *val)
{
    auto *self = static_cast<ErhaiBootMailbox *>(ctx);
    uint8_t v = 0;
    if (piano_sdam_read8(self->fSdamPpid, reg, &v) != 0) return -1;
    *val = v;
    return 0;
}

int ErhaiBootMailbox::sdamWrite8(void *ctx, stage0_u8 reg, stage0_u8 val)
{
    auto *self = static_cast<ErhaiBootMailbox *>(ctx);
    return piano_sdam_write8(self->fSdamPpid, reg, val) == 0 ? 0 : -1;
}

struct stage0_sdam_io ErhaiBootMailbox::sdamIo()
{
    struct stage0_sdam_io io = { sdamRead8, sdamWrite8, this, fSdamOffset };
    return io;
}

IOService *ErhaiBootMailbox::probe(IOService *provider, SInt32 *score)
{
    if (!OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
    IORegistryEntry *node = IORegistryEntry::fromPath("/chosen/erhai-boot", gIODTPlane);
    if (!node) return nullptr;
    node->release();
    return IOService::probe(provider, score);
}

bool ErhaiBootMailbox::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;

    IORegistryEntry *node = IORegistryEntry::fromPath("/chosen/erhai-boot", gIODTPlane);
    if (!node) return false;

    uint64_t ppid = 0;
    uint64_t offset = 0;
    const bool hasPpid = readDtU64(node, "sdam-ppid", ppid);
    const bool hasOffset = readDtU64(node, "sdam-offset", offset);
    node->release();

    if (!hasPpid || !hasOffset || ppid == 0 || ppid > 0xFFFULL ||
        offset < STAGE0_SDAM_MIN_OFFSET || offset + STAGE0_SDAM_BYTES > STAGE0_SDAM_MAX_END) {
        IOLog("ErhaiBootMailbox: invalid /chosen/erhai-boot SDAM2 parameters\n");
        return false;
    }

    fLock = IOLockAlloc();
    if (!fLock) return false;

    fSdamPpid = static_cast<uint16_t>(ppid);
    fSdamOffset = static_cast<uint8_t>(offset);
    registerService();
    return true;
}

void ErhaiBootMailbox::free()
{
    fSdamPpid = 0;
    fSdamOffset = 0;
    if (fLock) {
        IOLockFree(fLock);
        fLock = nullptr;
    }
    IOService::free();
}

IOReturn ErhaiBootMailbox::setProperties(OSObject *properties)
{
    OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
    if (!dict || dict->getCount() != 1) return kIOReturnBadArgument;
    if (!fLock || fSdamPpid == 0 || fSdamOffset == 0) return kIOReturnNotReady;

    const bool isAdmin =
        IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) == kIOReturnSuccess;

    if (OSObject *reqObj = dict->getObject("request-next")) {
        if (!isAdmin) return kIOReturnNotPrivileged;
        auto *str = OSDynamicCast(OSString, reqObj);
        const unsigned target = str ? parseTargetName(str->getCStringNoCopy()) : STAGE0_ID_NONE;
        if (!stage0_id_is_request_target(target)) return kIOReturnBadArgument;

        IOLockLock(fLock);
        const struct stage0_sdam_io io = sdamIo();
        const int wrote = stage0_sdam_request_write(&io, target);
        if (wrote == 0) (void)stage0_sdam_guard_clear(&io);
        IOLockUnlock(fLock);
        return wrote == 0 ? kIOReturnSuccess : kIOReturnIOError;
    }

    if (OSObject *clearObj = dict->getObject("clear-attempts")) {
        if (!isAdmin && IOUserClient::clientHasPrivilege(current_task(), "console") != kIOReturnSuccess) {
            return kIOReturnNotPrivileged;
        }
        auto *b = OSDynamicCast(OSBoolean, clearObj);
        if (!b || !b->isTrue()) return kIOReturnBadArgument;

        IOLockLock(fLock);
        const struct stage0_sdam_io io = sdamIo();
        const int rc = stage0_sdam_guard_clear(&io);
        IOLockUnlock(fLock);
        if (rc == 0) {
            IOLog("ErhaiBootMailbox: clear-attempts ok\n");
            return kIOReturnSuccess;
        }
        return kIOReturnIOError;
    }

    return kIOReturnUnsupported;
}
