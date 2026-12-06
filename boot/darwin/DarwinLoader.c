// SPDX-License-Identifier: BSD-2-Clause-Patent
// The DarwinBoot fileset loader behind UNIXNU_LOADER_PROTOCOL, linked into the
// boot manager application (UniXNU.efi) as a NULL library: its constructor
// installs the protocol and its destructor removes it when the application
// returns, so a boot manager started after it never finds a stale interface.
//
// The bundle comes from the SEC handoff when the boot image embeds one, or
// else from the entry's volume: EFI/DARWIN/BOOT.BIN by default, falling back
// to EFI/DARWIN/BOOT.PREV.BIN when BOOT.BIN failed twice in a row (tracked in
// the retained-memory mailbox) or cannot be read/validated. The firmware's
// UFS driver stops the controller at ExitBootServices.
#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/UniXNULoader.h>

#include "BootArgs.h"
#include "WindowSize.h"
#include "ErhaiMemory.h"
#include "DarwinReaders.inc"
#include "MemoryHandoff.inc"
#include "Handoff.h"

#include "DarwinBundle.h"
#include "../BootManager/ErhaiBootBoard.h"
#include "../../../../package/UniXNUPkg/Library/UniXNULib/BootHandoff.h"

extern EFI_GUID gSiliciumEntryArgHobGuid;
VOID EFIAPI DarwinEnter(UINT64, UINT64, UINT64, UINT64, UINT64, UINT64);

STATIC EFI_HANDLE       mLoaderImage;
STATIC EFI_HANDLE       mLoaderHandle;
STATIC struct handoff  *mHandoff;

static void post_exit_failure(struct mailbox *box, const char *message)
{
    checkpoint(box, message);
    system_reset();
}

static void set_range(UINT8 *tree, UINTN offset, UINT64 base, UINT64 size)
{
    WriteUnaligned64((UINT64 *)(tree + offset), base);
    WriteUnaligned64((UINT64 *)(tree + offset + 8), size);
}

// Replace a /chosen value of the same length in place; the tree's layout does not change. The checkpoint names the
// property, not the value: these identify the tablet.
static void set_chosen(struct mailbox *box, UINT8 *tree, CONST CHAR8 *name, CONST UINT8 *value, UINTN size)
{
    UINTN pos = 0, bytes = 0;
    UINT8 *data = chosen_property(tree, &pos, 0, name, &bytes);
    checkpoint(box, "DarwinBoot ");
    checkpoint(box, name);
    if (!data || bytes != size) {
        checkpoint(box, data ? " kept: length differs\n" : " kept: not in /chosen\n");
        return;
    }
    CopyMem(data, value, size);
    checkpoint(box, " from ESP identity\n");
}

// FEAT_RNG (ID_AA64ISAR0_EL1.RNDR, bits 63:60). RNDR (S3_3_C2_C4_0) clears NZCV when it returns a number and sets Z
// when it has none.
static BOOLEAN hardware_random(UINT64 *value)
{
    UINT64 features, valid;
    __asm__ volatile("mrs %0, id_aa64isar0_el1" : "=r"(features));
    if (!(features >> 60)) return FALSE;
    __asm__ volatile("mrs %0, s3_3_c2_c4_0\n\tcset %1, ne" : "=r"(*value), "=r"(valid) :: "cc");
    return valid != 0;
}

static void refresh_seed(struct mailbox *box, UINT8 *tree)
{
    UINTN pos = 0, bytes = 0, fresh = 0;
    UINT8 *seed = chosen_property(tree, &pos, 0, "random-seed", &bytes);
    if (!seed) {
        checkpoint(box, "DarwinBoot random-seed missing\n");
        return;
    }
    for (UINTN at = 0; at + 8 <= bytes; at += 8) {
        UINT64 mix = counter(), random;
        if (hardware_random(&random)) {
            mix ^= random;
            ++fresh;
        }
        WriteUnaligned64((UINT64 *)(seed + at), ReadUnaligned64((UINT64 *)(seed + at)) ^ mix);
    }
    checkpoint(box, fresh && fresh == bytes / 8 ? "DarwinBoot random-seed from RNDR\n" :
                    fresh ? "DarwinBoot random-seed partly from RNDR\n" : "DarwinBoot random-seed without RNDR\n");
}

static void append_boot_args(CHAR8 *dst, UINTN cap, CONST CHAR16 *extra)
{
    if (!extra || !extra[0]) return;
    UINTN cur = AsciiStrLen(dst);
    UINTN add = StrLen(extra);
    if (cur + 1 + add >= cap) return;
    if (cur > 0) {
        dst[cur++] = ' ';
    }
    for (UINTN i = 0; i < add; ++i) {
        CHAR16 c = extra[i];
        dst[cur++] = (c >= 0x20 && c <= 0x7E) ? (CHAR8)c : ' ';
    }
    dst[cur] = '\0';
}

STATIC
EFI_STATUS
EFIAPI
DarwinLoaderBoot(
    IN UNIXNU_LOADER_PROTOCOL          *This,
    IN CONST UNIXNU_LOADER_BOOT_REQUEST *Request)
{
    (VOID)This;
    if (!mHandoff || !Request) return EFI_INVALID_PARAMETER;

    struct mailbox *box = &mHandoff->console;
    checkpoint(box, "DarwinBoot enter\n");
    panel_reset_checkpoint(mHandoff);

    const struct boot_bundle *input = NULL;
    const struct boot_bundle *allocated = NULL;
    UINTN allocatedPages = 0;
    DEVICE_IDENTITY identity;
    EFI_STATUS status = EFI_SUCCESS;
    BOOLEAN embedded = mHandoff->bundle != NULL &&
        (Request->Volume == NULL || (Request->KernelPath != NULL && StrCmp(Request->KernelPath, L"\\ram:bundle") == 0));
    BOOLEAN usedPrev = FALSE;
    if (!embedded && ERHAI_MAILBOX_BASE != 0) {
        struct stage0_record guard;
        (VOID)stage0_guard_read((const volatile void *)(UINTN)ERHAI_MAILBOX_BASE, &guard);
        usedPrev = boot_darwin_select_bundle(guard.attempts[STAGE0_ATTEMPT_BOOT_BIN]) == BOOT_DARWIN_USE_PREV;
        if (usedPrev) {
            checkpoint(box, "DarwinBoot BOOT.BIN failed twice; loading BOOT.PREV.BIN\n");
        }
    }

TryBundle:
    identity.Present = FALSE;
    if (embedded) {
        input = mHandoff->bundle;
        DarwinReadIdentity(box, Request->Volume, &identity);
    } else {
        EFI_STATUS loadStatus = DarwinReadBundle(
            box,
            Request->Volume,
            usedPrev ? DARWIN_PREV_BUNDLE_PATH : Request->KernelPath,
            &allocated,
            &allocatedPages,
            &identity);
        if (EFI_ERROR(loadStatus)) {
            checkpoint(box, "ESP bundle unavailable\n");
            status = loadStatus;
            goto FailBeforeExit;
        }
        input = allocated;
    }

    KERNEL kernel;
    status = ParseKernel(input->data, input->kernel_bytes, &kernel);
    if (EFI_ERROR(status)) {
        checkpoint(box, "KC parse failed\n");
        goto FailBeforeExit;
    }

    EFI_MEMORY_REGION_DESCRIPTOR ram, display;
    if (EFI_ERROR(LocateMemoryRegionByName("XNU_RAM", &ram)) ||
        EFI_ERROR(LocateMemoryRegionByName("Display_Reserved", &display))) {
        checkpoint(box, "board map missing\n");
        status = EFI_NOT_FOUND;
        goto FailBeforeExit;
    }

    UINT64 slide_in_block = kernel.Base & (SIZE_2MB - 1);
    UINT64 address = ram.Address + slide_in_block;
    UINT64 kernel_span = kernel.End - kernel.Base;
    UINT64 args_pa = ALIGN_VALUE(address + kernel_span, SIZE_16KB);
    UINT8 *tree = (UINT8 *)(UINTN)(args_pa + EFI_PAGE_SIZE);
    UINTN tree_bytes = input->tree_bytes;
    UINTN tree_cap = tree_bytes + DARWIN_ADT_EXTRA_BYTES;
    UINT64 seed_pa = ALIGN_VALUE((UINTN)tree + tree_cap, EFI_PAGE_SIZE);
    UINT64 trust_pa = ALIGN_VALUE(seed_pa + input->seed_bytes, EFI_PAGE_SIZE);
    UINT64 top = ALIGN_VALUE(trust_pa + input->trust_bytes, SIZE_16KB);
    if (ram.Address != MAIN_BASE || tree_cap < tree_bytes || top < address || top + MAIN_SPAN / 64 < top ||
        top + MAIN_SPAN / 64 > ram.Address + ram.Length) {
        checkpoint(box, "KC window full\n");
        status = EFI_OUT_OF_RESOURCES;
        goto FailBeforeExit;
    }

    ZeroMem((VOID *)(UINTN)address, top - address);
    for (UINTN i = 0; i < kernel.Count; ++i) {
        SEGMENT *seg = &kernel.Segments[i];
        CopyMem((VOID *)(UINTN)(address + seg->Address - kernel.Base),
                input->data + seg->FileOffset, seg->FileSize);
    }
    checkpoint(box, "DarwinBoot KC loaded\n");

    const UINT8 *adt = input->data + input->kernel_bytes;
    CopyMem(tree, adt, input->tree_bytes);
    UINTN pos = 0, seed = MAX_UINTN, trust = MAX_UINTN, addon = MAX_UINTN, policy = MAX_UINTN;
    UINT64 owned = 0;
    BOOLEAN packed = FALSE;
    if (!AdtNode(tree, tree_bytes, &pos, 0, 3, &seed, &trust, &addon,
                 &policy, &owned, &packed) || pos != tree_bytes) {
        checkpoint(box, "ADT parse failed\n");
        status = EFI_COMPROMISED_DATA;
        goto FailBeforeExit;
    }
    if (identity.Present) {
        set_chosen(box, tree, "unique-chip-id", identity.Ecid, sizeof(identity.Ecid));
        set_chosen(box, tree, "mac-address-wifi0", identity.WifiMac, sizeof(identity.WifiMac));
    } else {
        UINTN ep = 0, el = 0, mp = 0, ml = 0;
        UINT8 *ecid = chosen_property(tree, &ep, 0, "unique-chip-id", &el),
              *mac = chosen_property(tree, &mp, 0, "mac-address-wifi0", &ml);
        if (ecid && mac && el == sizeof(identity.Ecid) && ml == sizeof(identity.WifiMac) &&
            darwin_identity_from_adt(ecid, mac, &identity))
            checkpoint(box, "DarwinBoot identity derived from ADT ECID\n");
    }
    if (identity.Present) {
        UINTN npos = 0, nlen = 0;
        UINT8 *nvram = chosen_property(tree, &npos, 0, "nvram-proxy-data", &nlen);
        checkpoint(box, nvram && darwin_nvram_set_identity(nvram, nlen, &identity)
                        ? "DarwinBoot NVRAM MLB/ROM applied\n" : "DarwinBoot NVRAM MLB/ROM skipped\n");
        if (darwin_adt_set_root_property(tree, &tree_bytes, tree_cap, "serial-number", (const UINT8 *)identity.Serial, DARWIN_SERIAL_LEN + 1U))
            checkpoint(box, "DarwinBoot serial-number applied\n");
        if (darwin_adt_set_root_property(tree, &tree_bytes, tree_cap, "mlb-serial-number", (const UINT8 *)identity.Mlb, DARWIN_MLB_LEN + 1U))
            checkpoint(box, "DarwinBoot mlb-serial-number applied\n");
        if (tree_bytes != input->tree_bytes) {
            pos = 0; seed = trust = addon = policy = MAX_UINTN; owned = 0; packed = FALSE;
            if (!AdtNode(tree, tree_bytes, &pos, 0, 3, &seed, &trust, &addon, &policy, &owned, &packed) || pos != tree_bytes) {
                checkpoint(box, "ADT identity update failed\n"); status = EFI_COMPROMISED_DATA; goto FailBeforeExit;
            }
        }
    }
    UINT8 *outside = match_chosen(tree, "darwinboot-memory-outside", OutsideInput, sizeof(OutsideInput),
                                  128 * sizeof(struct memory_run));
    if (owned != MAIN_SPAN || !outside ||
        !match_chosen(tree, "darwinboot-dram-banks", DdrBanks, sizeof(DdrBanks), sizeof(DdrBanks)) ||
        !match_chosen(tree, "darwinboot-memory-excluded", MainHoles, sizeof(MainHoles), sizeof(MainHoles))) {
        checkpoint(box, "FD and ADT memory maps differ\n");
        status = EFI_COMPROMISED_DATA;
        goto FailBeforeExit;
    }
    refresh_seed(box, tree);
    const UINT8 *seed_data = adt + input->tree_bytes;
    if (input->seed_bytes) {
        if (!packed || seed == MAX_UINTN) {
            checkpoint(box, "ADT missing PackedRAMDisk\n");
            status = EFI_COMPROMISED_DATA;
            goto FailBeforeExit;
        }
        CopyMem((VOID *)(UINTN)seed_pa, seed_data, input->seed_bytes);
        set_range(tree, seed, seed_pa, input->seed_bytes);
    }
    if (input->trust_bytes) {
        if (trust == MAX_UINTN) {
            checkpoint(box, "ADT missing TrustCache\n");
            status = EFI_COMPROMISED_DATA;
            goto FailBeforeExit;
        }
        CopyMem((VOID *)(UINTN)trust_pa, seed_data + input->seed_bytes, input->trust_bytes);
        set_range(tree, trust, trust_pa, input->trust_bytes);
    }

    DARWIN_BOOT_ARGS *args = (VOID *)(UINTN)args_pa;
    args->Revision = 2;
    args->Version = 2;
    args->PhysicalBase = ram.Address;
    args->VirtualBase = kernel.Base - slide_in_block;
    args->MemorySize = MAIN_SPAN;
    args->MemorySizeActual = MAIN_USABLE;
    args->TopOfKernelData = top;
    args->DeviceTree = args->VirtualBase + (UINTN)tree - ram.Address;
    args->DeviceTreeLength = (UINT32)tree_bytes;
    CopyMem(args->CommandLine, input->command_line, sizeof(args->CommandLine));
    append_boot_args(args->CommandLine, sizeof(args->CommandLine), Request->BootArgs);
    args->Video[0] = display.Address;
    args->Video[1] = 1;
    args->Video[3] = FixedPcdGet32(PcdFrameBufferWidth);
    args->Video[4] = FixedPcdGet32(PcdFrameBufferHeight);
    args->Video[5] = FixedPcdGet32(PcdFrameBufferColorDepth);
    args->Video[2] = args->Video[3] * args->Video[5] / 8;
    checkpoint(box, "DarwinBoot ADT ready\n");

    if (allocated != NULL) {
        FreePages((VOID *)allocated, allocatedPages);
        allocated = NULL;
    }

    if (ERHAI_MAILBOX_BASE != 0) {
        if (embedded) {
            (VOID)stage0_guard_clear_launcher((volatile void *)(UINTN)ERHAI_MAILBOX_BASE);
        } else {
            (VOID)boot_darwin_record_attempt((volatile void *)(UINTN)ERHAI_MAILBOX_BASE, usedPrev ? 1 : 0);
        }
    }

    // XNU takes the watchdog over; the copies above took time since the last feed.
    checkpoint(box, EFI_ERROR(DarwinPingWatchdog()) ? "DarwinBoot final ping failed\n" : "DarwinBoot final ping\n");

    EFI_MEMORY_DESCRIPTOR *map = NULL;
    UINTN capacity = 0, size, key, stride;
    checkpoint(box, "DarwinBoot before ExitBootServices\n");
    panel_reset_checkpoint(mHandoff);
    do {
        status = GetMap(&map, &capacity, &size, &key, &stride);
        if (EFI_ERROR(status)) post_exit_failure(box, "memory map failed\n");
        status = gBS->ExitBootServices(mLoaderImage, key);
    } while (status == EFI_INVALID_PARAMETER);
    if (EFI_ERROR(status)) post_exit_failure(box, "ExitBootServices failed\n");
    if (!finalize_outside(outside, map, size, stride)) post_exit_failure(box, "outside memory map full or invalid\n");
    checkpoint(box, "DarwinBoot XNU entry\n");
    DarwinEnter(args_pa, address + kernel.Entry - kernel.Base, address, top - address,
                args->Video[0], args->Video[2] * args->Video[4]);
    system_reset();

FailBeforeExit:
    if (allocated != NULL) {
        FreePages((VOID *)allocated, allocatedPages);
        allocated = NULL;
    }
    if (!embedded && !usedPrev) {
        checkpoint(box, "DarwinBoot primary bundle failed; trying BOOT.PREV.BIN\n");
        usedPrev = TRUE;
        goto TryBundle;
    }
    return status;
}

STATIC UNIXNU_LOADER_PROTOCOL mLoaderProtocol = {
    UNIXNU_LOADER_REVISION_1,
    DarwinLoaderBoot
};

EFI_STATUS EFIAPI DarwinLoaderConstructor(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    (VOID)st;
    // Without the SEC handoff there is no console and no memory layout to boot with: offer no loader, so the menu
    // reports the macOS entry as unbootable instead of failing here.
    VOID *hob = GetFirstGuidHob(&gSiliciumEntryArgHobGuid);
    if (!hob || GET_GUID_HOB_DATA_SIZE(hob) < sizeof(UINT64)) {
        return EFI_SUCCESS;
    }
    struct handoff *cand = (VOID *)(UINTN)*(UINT64 *)GET_GUID_HOB_DATA(hob);
    if (!HANDOFF_HAS(cand, panel_gpio)) {
        return EFI_SUCCESS;
    }
    mLoaderImage = image;
    mHandoff     = cand;
    if (EFI_ERROR(gBS->InstallMultipleProtocolInterfaces(&mLoaderHandle, &gUniXNULoaderProtocolGuid, &mLoaderProtocol,
                                                         NULL))) {
        mLoaderHandle = NULL;
    }
    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI DarwinLoaderDestructor(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    (VOID)image;
    (VOID)st;
    if (mLoaderHandle != NULL) {
        gBS->UninstallMultipleProtocolInterfaces(mLoaderHandle, &gUniXNULoaderProtocolGuid, &mLoaderProtocol, NULL);
        mLoaderHandle = NULL;
    }
    return EFI_SUCCESS;
}
