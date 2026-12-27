// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Uefi.h>
#include "Checkpoint.h"
#include "UfsDmaLayout.h"

const CHAR8 *UfsStage(VOID);
EFI_STATUS UfsStart(struct mailbox *Box, UINT64 *Last, UINT32 *BlockBytes);
EFI_STATUS UfsRead(UINT32 Lba, UINT16 Blocks, VOID *Buffer);
// WRITE(10) with forced unit access; only the macos_nvram window calls it (EspVolume.c).
EFI_STATUS UfsWrite(UINT32 Lba, UINT16 Blocks, CONST VOID *Buffer);
EFI_STATUS UfsStop(struct mailbox *box);
// The largest command: 1 MiB, also Linux's limit (ufshcd.c ufshcd_driver_template max_sectors).
#define UFS_DATA_BYTES UFS_MAX_TRANSFER_BYTES
#define UFS_IOVA_BASE 0x40000000U
