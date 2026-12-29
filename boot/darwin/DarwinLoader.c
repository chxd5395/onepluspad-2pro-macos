// SPDX-License-Identifier: BSD-2-Clause-Patent
// The DarwinBoot fileset loader behind UNIXNU_LOADER_PROTOCOL, linked into the
// boot manager application (UniXNU.efi) as a NULL library: its constructor
// installs the protocol and its destructor removes it when the application
// returns, so a boot manager started after it never finds a stale interface.
//
// The bundle comes from the SEC handoff when the boot image embeds one, or
// else from the entry's volume: EFI/DARWIN/BOOT.BIN by default, falling back
// to EFI/DARWIN/BOOT.PREV.BIN when BOOT.BIN failed twice in a row (the boot
// guard counters in macos_nvram) or cannot be read/validated. The firmware's
// UFS driver stops the controller at ExitBootServices.
#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/HobLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/MemoryMapLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/UniXNULoader.h>

#include "BootArgs.h"
#include "WindowSize.h"
#include "ErhaiMemoryFdt.h"
#include "ErhaiBoardReserved.h"

STATIC UINT64 mExpectedWindowSize;

#include "DarwinReaders.inc"
#include "MemoryHandoff.inc"
#include "Handoff.h"

#include "DarwinBundle.h"
#include "../BootManager/ErhaiBootBoard.h"
#include "../../../../package/UniXNUPkg/Library/UniXNULib/BootHandoff.h"
#include "../BootManager/ErhaiSdam.h"
#include "../BootManager/ErhaiGuardStore.h"

extern EFI_GUID gSiliciumEntryArgHobGuid;
extern UINT32 ErhaiGetInstalledOs(VOID);
VOID EFIAPI DarwinEnter(UINT64, UINT64, UINT64, UINT64);

STATIC EFI_HANDLE       mLoaderImage;
STATIC EFI_HANDLE       mLoaderHandle;
STATIC struct handoff  *mHandoff;

static VOID prepare_boot_screen(VOID)
{
    if (gST->ConOut) (VOID)gST->ConOut->EnableCursor(gST->ConOut, FALSE);
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
    if (EFI_ERROR(gBS->LocateProtocol(&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&gop)) ||
        !gop || !gop->Mode || !gop->Mode->Info) {
        return;
    }
    UINT32 w = gop->Mode->Info->HorizontalResolution;
    UINT32 h = gop->Mode->Info->VerticalResolution;
    if (!w || !h) return;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL black = {0, 0, 0, 0};
    (VOID)gop->Blt(gop, &black, EfiBltVideoFill, 0, 0, 0, 0, w, h, 0);
}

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
    prepare_boot_screen();

    const struct boot_bundle *input = NULL;
    const struct boot_bundle *allocated = NULL;
    UINTN allocatedPages = 0;
    DEVICE_IDENTITY identity;
    EFI_STATUS status = EFI_SUCCESS;
    // A boot image that embeds a bundle boots it for every macOS entry: a development RAM image started from the
    // installed menu reads only the tablet's identity from the entry's volume.
    BOOLEAN embedded = mHandoff->bundle != NULL;
    BOOLEAN usedPrev = FALSE;
    struct stage0_sdam_io sdam;
    UINT16 sdamApid = 0;
    BOOLEAN haveSdam = !EFI_ERROR(ErhaiSdamInit(&sdam, &sdamApid));
    if (haveSdam) {
        (VOID)stage0_sdam_stage_write(&sdam, (stage0_u8)ERHAI_SDAM_STAGE_OFFSET, STAGE0_BOOT_STAGE_DARWINBOOT);
    }
    struct boot_guard_io guardIo;
    BOOLEAN haveGuard = !EFI_ERROR(ErhaiGuardInit(&guardIo));
    if (!embedded && haveGuard) {
        struct boot_guard guard;
        boot_guard_read(&guardIo, &guard);
        usedPrev = boot_darwin_select_bundle(guard.boot_bin) == BOOT_DARWIN_USE_PREV;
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

    if (!HANDOFF_HAS(mHandoff, fdt) || mHandoff->fdt == NULL) {
        checkpoint(box, "handoff FDT missing\n");
        status = EFI_NOT_FOUND;
        goto FailBeforeExit;
    }

    struct em_memory_layout memLayout;
    if (!em_parse_fdt(mHandoff->fdt, EM_MAX_FDT_SIZE, kErhaiBoardReserved, ERHAI_BOARD_RESERVED_COUNT, &memLayout)) {
        checkpoint(box, "live FDT memory map invalid\n");
        status = EFI_COMPROMISED_DATA;
        goto FailBeforeExit;
    }

    EFI_MEMORY_REGION_DESCRIPTOR *baseDesc = NULL;
    UINT8 baseCount = 0;
    GetMemoryMap(&baseDesc, &baseCount);
    if (baseCount > MAX_ARM_MEMORY_REGION_DESCRIPTOR_COUNT) {
        checkpoint(box, "base memory table exceeds descriptor limit\n");
        status = EFI_BUFFER_TOO_SMALL;
        goto FailBeforeExit;
    }
    struct em_base_region baseRegs[MAX_ARM_MEMORY_REGION_DESCRIPTOR_COUNT];
    for (UINT8 i = 0; i < baseCount; ++i) {
        baseRegs[i].start = baseDesc[i].Address;
        baseRegs[i].end = baseDesc[i].Address + baseDesc[i].Length;
        baseRegs[i].base_index = i;
        if (AsciiStrCmp(baseDesc[i].Name, "DXE_Heap") == 0) {
            baseRegs[i].kind = EM_BASE_DXE_HEAP;
        } else if (AsciiStrCmp(baseDesc[i].Name, "Kernel") == 0 ||
                   AsciiStrCmp(baseDesc[i].Name, "PIL_Reserved") == 0) {
            baseRegs[i].kind = EM_BASE_SPLIT_BOOT;
        } else if (baseDesc[i].HobOption == NoHob || baseDesc[i].HobOption == AddDev ||
                   baseDesc[i].MemoryType == Reserv || baseDesc[i].MemoryType == RtData ||
                   baseDesc[i].MemoryType == RtCode || baseDesc[i].MemoryType == MmIO) {
            baseRegs[i].kind = EM_BASE_OTHER_FIXED;
        } else {
            baseRegs[i].kind = EM_BASE_OTHER_USABLE;
        }
    }
    struct em_fd_plan fdPlan;
    if (!em_build_fd_plan(&memLayout, baseRegs, baseCount,
                          ERHAI_RAMOOPS_BASE, ERHAI_RAMOOPS_BASE + ERHAI_RAMOOPS_SIZE, &fdPlan)) {
        checkpoint(box, "dynamic memory plan failed\n");
        status = EFI_COMPROMISED_DATA;
        goto FailBeforeExit;
    }

    EFI_MEMORY_REGION_DESCRIPTOR display;
    if (EFI_ERROR(LocateMemoryRegionByName("Display_Reserved", &display))) {
        checkpoint(box, "board map missing\n");
        status = EFI_NOT_FOUND;
        goto FailBeforeExit;
    }

    UINT64 ram_base = memLayout.main[0].start;
    UINT64 ram_len  = memLayout.main[0].end - memLayout.main[0].start;
    UINT64 slide_in_block = kernel.Base & (SIZE_2MB - 1);
    UINT64 address = ram_base + slide_in_block;
    UINT64 kernel_span = kernel.End - kernel.Base;
    UINT64 args_pa = ALIGN_VALUE(address + kernel_span, SIZE_16KB);
    UINT8 *tree = (UINT8 *)(UINTN)(args_pa + EFI_PAGE_SIZE);
    UINTN tree_bytes = input->tree_bytes;
    UINTN tree_cap = tree_bytes + DARWIN_ADT_EXTRA_BYTES;
    UINT64 seed_pa = ALIGN_VALUE((UINTN)tree + tree_cap, EFI_PAGE_SIZE);
    UINT64 trust_pa = ALIGN_VALUE(seed_pa + input->seed_bytes, EFI_PAGE_SIZE);
    UINT64 top = ALIGN_VALUE(trust_pa + input->trust_bytes, SIZE_16KB);
    if (ram_base != memLayout.main_base || tree_cap < tree_bytes || top < address ||
        top + memLayout.main_span / 64 < top || top + memLayout.main_span / 64 > ram_base + ram_len) {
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

    // Populate /chosen memory properties from the live ABL FDT so one BOOT.BIN boots any RAM SKU.
    struct em_run banks_runs[EM_MAX_BANKS];
    struct em_run excl_runs[EM_MAX_EXCLUDED];
    struct em_run outside_runs[EM_MAX_OUTSIDE];
    ZeroMem(outside_runs, sizeof(outside_runs));
    for (UINTN i = 0; i < memLayout.bank_count; ++i) {
        banks_runs[i].base = memLayout.banks[i].start;
        banks_runs[i].size = memLayout.banks[i].end - memLayout.banks[i].start;
    }
    for (UINTN i = 0; i < memLayout.excluded_count; ++i) {
        excl_runs[i].base = memLayout.excluded[i].start;
        excl_runs[i].size = memLayout.excluded[i].end - memLayout.excluded[i].start;
    }
    for (UINTN i = 0; i < memLayout.outside_count; ++i) {
        outside_runs[i].base = memLayout.outside[i].start;
        outside_runs[i].size = memLayout.outside[i].end - memLayout.outside[i].start;
    }
    // The fuel gauge the AP reads itself where OPLUS's overlay describes one (its EU boards); ErhaiPower reads it.
    em_u32 gauge = 0;
    const BOOLEAN hasGauge = em_find_i2c_device(mHandoff->fdt, EM_MAX_FDT_SIZE, "oplus,bq27z561-battery", &gauge);
    if (!darwin_adt_set_chosen_property(tree, &tree_bytes, tree_cap, "dram-base",
                                        (const UINT8 *)&memLayout.dram_base, sizeof(memLayout.dram_base)) ||
        !darwin_adt_set_chosen_property(tree, &tree_bytes, tree_cap, "dram-size",
                                        (const UINT8 *)&memLayout.dram_size, sizeof(memLayout.dram_size)) ||
        !darwin_adt_set_chosen_property(tree, &tree_bytes, tree_cap, "darwinboot-dram-banks",
                                        (const UINT8 *)banks_runs, memLayout.bank_count * sizeof(struct em_run)) ||
        !darwin_adt_set_chosen_property(tree, &tree_bytes, tree_cap, "darwinboot-memory-size",
                                        (const UINT8 *)&memLayout.main_span, sizeof(memLayout.main_span)) ||
        !darwin_adt_set_chosen_property(tree, &tree_bytes, tree_cap, "darwinboot-memory-excluded",
                                        (const UINT8 *)excl_runs, memLayout.excluded_count * sizeof(struct em_run)) ||
        !darwin_adt_set_chosen_property(tree, &tree_bytes, tree_cap, "darwinboot-memory-outside",
                                        (const UINT8 *)outside_runs, sizeof(outside_runs)) ||
        (hasGauge && !darwin_adt_set_chosen_property(tree, &tree_bytes, tree_cap, "erhai-battery-gauge",
                                                     (const UINT8 *)&gauge, sizeof(gauge)))) {
        checkpoint(box, "ADT /chosen update failed\n");
        status = EFI_COMPROMISED_DATA;
        goto FailBeforeExit;
    }
    if (hasGauge) checkpoint(box, "DarwinBoot battery gauge on I2C\n");

    mExpectedWindowSize = memLayout.main_span;
    UINTN pos = 0, seed = MAX_UINTN, trust = MAX_UINTN, policy = MAX_UINTN;
    UINT64 owned = 0;
    BOOLEAN packed = FALSE;
    if (!AdtNode(tree, tree_bytes, &pos, 0, 3, &seed, &trust,
                 &policy, &owned, &packed) || pos != tree_bytes) {
        checkpoint(box, "ADT parse failed\n");
        status = EFI_COMPROMISED_DATA;
        goto FailBeforeExit;
    }
    if (identity.Present) {
        set_chosen(box, tree, "unique-chip-id", identity.Ecid, sizeof(identity.Ecid));
        set_chosen(box, tree, "mac-address-wifi0", identity.WifiMac, sizeof(identity.WifiMac));
        UINTN npos = 0, nlen = 0;
        UINT8 *nvram = chosen_property(tree, &npos, 0, "nvram-proxy-data", &nlen);
        BOOLEAN nv_ok = nvram &&
            darwin_nvram_set_var(nvram, nlen, "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB",
                                 (const UINT8 *)identity.Mlb, DARWIN_MLB_LEN) &&
            darwin_nvram_set_var(nvram, nlen, "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:ROM",
                                 identity.WifiMac, DARWIN_ROM_LEN);
        checkpoint(box, nv_ok ? "DarwinBoot NVRAM MLB/ROM applied\n" : "DarwinBoot NVRAM MLB/ROM skipped\n");
        UINTN before_root = tree_bytes;
        if (darwin_adt_set_root_property(tree, &tree_bytes, tree_cap, "serial-number",
                                         (const UINT8 *)identity.Serial, DARWIN_SERIAL_LEN + 1U))
            checkpoint(box, "DarwinBoot serial-number applied\n");
        if (darwin_adt_set_root_property(tree, &tree_bytes, tree_cap, "mlb-serial-number",
                                         (const UINT8 *)identity.Mlb, DARWIN_MLB_LEN + 1U))
            checkpoint(box, "DarwinBoot mlb-serial-number applied\n");
        if (tree_bytes != before_root) {
            pos = 0;
            seed = trust = policy = MAX_UINTN;
            owned = 0;
            packed = FALSE;
            if (!AdtNode(tree, tree_bytes, &pos, 0, 3, &seed, &trust,
                         &policy, &owned, &packed) || pos != tree_bytes) {
                checkpoint(box, "ADT identity update failed\n");
                status = EFI_COMPROMISED_DATA;
                goto FailBeforeExit;
            }
        }
    }
    UINTN opos = 0, olen = 0;
    UINT8 *outside = chosen_property(tree, &opos, 0, "darwinboot-memory-outside", &olen);
    if (owned != memLayout.main_span || !outside || olen != sizeof(outside_runs)) {
        checkpoint(box, "ADT dynamic memory verify failed\n");
        status = EFI_COMPROMISED_DATA;
        goto FailBeforeExit;
    }

    refresh_seed(box, tree);
    {
        UINT32 installed = ErhaiGetInstalledOs();
        UINTN ipos = 0, ibytes = 0;
        UINT8 *slot = chosen_child_property(tree, &ipos, 0, FALSE, "erhai-boot", "installed-os", &ibytes);
        if (slot && ibytes == sizeof(installed)) {
            WriteUnaligned32((UINT32 *)slot, installed);
            checkpoint(box, "DarwinBoot installed-os applied\n");
        } else {
            checkpoint(box, slot ? "DarwinBoot installed-os kept: length differs\n"
                                 : "DarwinBoot installed-os kept: missing\n");
        }
    }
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
    args->PhysicalBase = ram_base;
    args->VirtualBase = kernel.Base - slide_in_block;
    args->MemorySize = memLayout.main_span;
    args->MemorySizeActual = memLayout.main_usable;
    args->TopOfKernelData = top;
    args->DeviceTree = args->VirtualBase + (UINTN)tree - ram_base;
    args->DeviceTreeLength = (UINT32)tree_bytes;
    CopyMem(args->CommandLine, input->command_line, sizeof(args->CommandLine));
    append_boot_args(args->CommandLine, sizeof(args->CommandLine), Request->BootArgs);
    UINT32 depth_bits = FixedPcdGet32(PcdFrameBufferColorDepth);
    args->Video[0] = display.Address;
    args->Video[1] = 1;
    args->Video[2] = (UINT64)FixedPcdGet32(PcdFrameBufferWidth) * depth_bits / 8;
    args->Video[3] = FixedPcdGet32(PcdFrameBufferWidth);
    args->Video[4] = FixedPcdGet32(PcdFrameBufferHeight);
    args->Video[5] = darwin_boot_video_depth(depth_bits, ERHAI_DISPLAY_SCALE);
    checkpoint(box, "DarwinBoot ADT ready\n");

    if (allocated != NULL) {
        FreePages((VOID *)allocated, allocatedPages);
        allocated = NULL;
    }

    if (haveGuard) {
        if (embedded) {
            (VOID)boot_guard_clear_launcher(&guardIo);
        } else {
            (VOID)boot_darwin_record_attempt(&guardIo, usedPrev ? 1 : 0);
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
    if (!finalize_outside(outside, fdPlan.outside_eligible, fdPlan.eligible_count, map, size, stride))
        post_exit_failure(box, "outside memory map full or invalid\n");
    checkpoint(box, "DarwinBoot XNU entry\n");
    DarwinEnter(args_pa, address + kernel.Entry - kernel.Base, address, top - address);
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
