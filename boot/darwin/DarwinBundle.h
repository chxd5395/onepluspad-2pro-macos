// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#ifndef DARWIN_IDENTITY_HOST_TEST
#include <Uefi.h>
#endif

struct mailbox;
struct boot_bundle;

enum {
    DARWIN_IDENTITY_V2_BYTES = 64,
    DARWIN_SERIAL_LEN = 10,
    DARWIN_MLB_LEN = 17,
    DARWIN_ROM_LEN = 6,
    DARWIN_ADT_EXTRA_BYTES = 8192,
    // XNU pexpert/pexpert/arm64/boot.h kBootVideoDepth*; pexpert/pexpert/pexpert.h knows no scale above kPEScaleFactor2x.
    DARWIN_VIDEO_DEPTH_MASK = 0xFFU,
    DARWIN_VIDEO_SCALE_SHIFT = 16U,
    DARWIN_VIDEO_SCALE_MAX = 2U,
};

// Packs framebuffer bit depth and UI scale into Boot_Video.v_depth (scale stored as display_scale - 1).
UINT64 darwin_boot_video_depth(UINT32 depth_bits, UINT32 display_scale);

// This tablet's identity from EFI/DARWIN/IDENTITY.BIN (v2 layout in DarwinBundle.c). Present is FALSE when the file is
// missing or invalid; the device tree then keeps the build's placeholders.
typedef struct {
    BOOLEAN Present;
    UINT8 Ecid[8];      // /chosen/unique-chip-id
    UINT8 WifiMac[6];   // /chosen/mac-address-wifi0 and NVRAM ROM
    CHAR8 Serial[11];   // ADT root /serial-number (NUL-terminated)
    CHAR8 Mlb[18];      // ADT root /mlb-serial-number and NVRAM MLB (NUL-terminated)
} DEVICE_IDENTITY;

// Validates a 64-byte v2 IDENTITY.BIN record into out; returns NULL on success or a short reason string.
const CHAR8 *darwin_identity_parse(const UINT8 *data, UINTN bytes, DEVICE_IDENTITY *out);

// Parses an Apple Silicon V3 NVRAM image (/chosen/nvram-proxy-data), routes the key by GUID and
// IONVRAMSystemVariableList, replaces an existing variable or appends a new one with IEEE CRC-32, and fills the free
// tail with 0xFF. Leaves nv untouched on failure.
BOOLEAN darwin_nvram_set_var(UINT8 *nv, UINTN sz, const CHAR8 *name, const UINT8 *val, UINTN vlen);

// Inserts or replaces a property on ADT root (/). Leaves the tree untouched on failure.
BOOLEAN darwin_adt_set_root_property(UINT8 *tree, UINTN *tlen, UINTN cap,
                                     const CHAR8 *key, const UINT8 *val, UINTN vlen);

// Inserts or replaces a property on ADT /chosen. Leaves the tree untouched on failure.
BOOLEAN darwin_adt_set_chosen_property(UINT8 *tree, UINTN *tlen, UINTN cap,
                                       const CHAR8 *key, const UINT8 *val, UINTN vlen);

#ifndef DARWIN_IDENTITY_HOST_TEST
// Feeds the Gunyah watchdog: EFI_SUCCESS when the hypervisor accepted it.
EFI_STATUS DarwinPingWatchdog(VOID);

#define DARWIN_PREV_BUNDLE_PATH L"\\EFI\\DARWIN\\BOOT.PREV.BIN"

// Reads only EFI/DARWIN/IDENTITY.BIN from a FAT volume (used when booting an embedded RAM bundle with an ESP).
VOID DarwinReadIdentity(struct mailbox *Box, EFI_HANDLE VolumeHandle, DEVICE_IDENTITY *Identity);

// Reads BundlePath (EFI/DARWIN/BOOT.BIN when NULL or empty) and the identity from the volume into allocated pages.
EFI_STATUS DarwinReadBundle(
    struct mailbox *Box,
    EFI_HANDLE VolumeHandle,
    CONST CHAR16 *BundlePath,
    const struct boot_bundle **Out,
    UINTN *OutPages,
    DEVICE_IDENTITY *Identity);
#endif
