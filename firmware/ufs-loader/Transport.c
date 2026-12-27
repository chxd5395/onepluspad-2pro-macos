// SPDX-License-Identifier: BSD-2-Clause-Patent
// Queue and link takeover follow the board's NativeUfs RootQueue.h.
// The wire-format constructors come from Project-SunUEFI (UfsDmaLayout.c).
#include "Transport.h"
#include "BoardRegisters.h"
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

extern const CHAR8 *UfsAttachStream(UINT64 *Tables, UINT64 Dma, unsigned Pages);
static UINT8 *mTrl, *mCommand, *mData;
static UINT32 mBlockBytes;
extern const CHAR8 *UfsReleaseContext(VOID);
static BOOLEAN mClaimed;
static const CHAR8 *mStage = "start";

const CHAR8 *UfsStage(VOID) { return mStage; }
static VOID Stage(struct mailbox *Box, const CHAR8 *Name)
{
    mStage = Name;
    checkpoint(Box, Name);
    checkpoint(Box, "\n");
}
#define COMMAND_IOVA (UFS_IOVA_BASE + EFI_PAGE_SIZE)
#define DATA_IOVA (COMMAND_IOVA + EFI_PAGE_SIZE)
#define FATAL_STATUS (BIT7 | BIT11 | BIT12 | BIT16 | BIT17 | BIT18)

static UINT32 ReadReg(UINTN Reg) { return MmioRead32(UFS_HC_BASE + Reg); }
static VOID WriteReg(UINTN Reg, UINT32 Value) { MmioWrite32(UFS_HC_BASE + Reg, Value); }
static BOOLEAN WaitReg(UINTN Reg, UINT32 Mask, UINT32 Expected, UINTN Ms)
{
    UINT64 start = counter(), limit = (frequency() / 1000) * Ms;
    do {
        if ((ReadReg(Reg) & Mask) == Expected) return TRUE;
    } while (counter() - start < limit);
    return FALSE;
}
static EFI_STATUS LinkCommand(UINT32 Op, UINT32 Argument, UINT32 *Result)
{
    UINT32 transition = Op == 0x18 ? BIT5 : 0;
    if (!WaitReg(0x30, BIT3, BIT3, 100)) return EFI_TIMEOUT;
    WriteReg(0x20, BIT10 | transition);
    WriteReg(0x94, Argument);
    WriteReg(0x98, 0);
    WriteReg(0x9c, 0);
    WriteReg(0x90, Op);
    if (!WaitReg(0x20, BIT10, BIT10, 100)) return EFI_TIMEOUT;
    *Result = ReadReg(0x98) & 0xff;
    if (transition && (*Result || !WaitReg(0x20, transition, transition, 500))) return EFI_DEVICE_ERROR;
    if (ReadReg(0x20) & FATAL_STATUS) return EFI_DEVICE_ERROR;
    WriteReg(0x20, BIT10 | transition);
    return EFI_SUCCESS;
}
static EFI_STATUS StartLink(VOID)
{
    UINT32 result;
    EFI_STATUS status;
    WriteReg(0x18, 0);
    status = LinkCommand(3, 0x15710000, &result);
    if (EFI_ERROR(status) || !result) return status;
    status = LinkCommand(0x18, 0, &result);
    if (EFI_ERROR(status)) return status;
    status = LinkCommand(3, 0x15710000, &result);
    return EFI_ERROR(status) ? status : (result ? EFI_DEVICE_ERROR : EFI_SUCCESS);
}

static EFI_STATUS Submit(UINTN Bytes)
{
    if (ReadReg(0x58) || ReadReg(0x78)) return EFI_NOT_READY;
    if (Bytes) WriteBackInvalidateDataCacheRange(mData, Bytes);
    WriteBackInvalidateDataCacheRange(mCommand, UFS_UCD_BYTES);
    WriteBackInvalidateDataCacheRange(mTrl, 32);
    WriteReg(0x58, 1);
    if (!WaitReg(0x58, 1, 0, 1000)) return EFI_TIMEOUT;
    InvalidateDataCacheRange(mTrl, 32);
    InvalidateDataCacheRange(mCommand, UFS_UCD_BYTES);
    if (Bytes) InvalidateDataCacheRange(mData, Bytes);
    if ((ReadReg(0x20) & FATAL_STATUS) || mTrl[8]) return EFI_DEVICE_ERROR;
    return EFI_SUCCESS;
}

static EFI_STATUS Scsi(UFS_READ_COMMAND Command, BOOLEAN Write, UINT32 Lba, UINT16 Blocks, UINT32 Bytes)
{
    UINT32 transferred;
    EFI_STATUS status;
    for (UINTN attempt = 0; attempt < 3; ++attempt) {
        status = Write ?
            UfsBuildWrite10(mTrl, 32, mCommand, UFS_UCD_BYTES, COMMAND_IOVA, DATA_IOVA, Bytes, 0, 0, Lba, Blocks) :
            UfsBuildReadCommand(mTrl, 32, mCommand, UFS_UCD_BYTES,
                COMMAND_IOVA, DATA_IOVA, Bytes, 0, 0, Command, Lba, Blocks);
        if (EFI_ERROR(status)) return status;
        status = Submit(Bytes);
        if (EFI_ERROR(status)) return status;
        status = UfsCheckReadResponse(mTrl, mCommand, 0, Bytes, &transferred);
        if (!EFI_ERROR(status)) return transferred == Bytes ? EFI_SUCCESS : EFI_BAD_BUFFER_SIZE;
        if (!UfsReadRetryable(mTrl, mCommand, 0, 0, Bytes)) break;
        UINT64 readyAt = counter() + frequency() / 100;
        while (counter() < readyAt) {}
    }
    return status;
}

static EFI_STATUS WakeDevice(VOID)
{
    EFI_STATUS status = UfsBuildNop(mTrl, 32, mCommand, UFS_UCD_BYTES, COMMAND_IOVA, 0);
    if (!EFI_ERROR(status)) status = Submit(0);
    if (!EFI_ERROR(status)) status = UfsCheckNop(mTrl, mCommand, 0);
    if (EFI_ERROR(status)) return status;
    status = UfsBuildReadPowerMode(mTrl, 32, mCommand, UFS_UCD_BYTES, COMMAND_IOVA, 0);
    if (!EFI_ERROR(status)) status = Submit(0);
    if (EFI_ERROR(status)) return status;
    UINT8 *reply = mCommand + UFS_RESPONSE_OFFSET;
    if ((reply[0] & 0x3f) != 0x36 || reply[3] || reply[6] || reply[12] != 3 || reply[13] != 2)
        return EFI_DEVICE_ERROR;
    if (reply[23] == 0x11 || !reply[23]) return EFI_SUCCESS;
    if (reply[23] != 0x22 && reply[23] != 0x33) return EFI_NOT_READY;
    for (UINTN attempt = 0; attempt < 3; ++attempt) {
        UINT32 transferred;
        status = UfsBuildResumeActive(mTrl, 32, mCommand, UFS_UCD_BYTES, COMMAND_IOVA, 0);
        if (!EFI_ERROR(status)) status = Submit(0);
        if (EFI_ERROR(status)) return status;
        status = UfsCheckReadResponse(mTrl, mCommand, 0, 0, &transferred);
        if (!EFI_ERROR(status) || !UfsReadRetryable(mTrl,mCommand,0,0xd0,0)) break;
    }
    return status;
}

static BOOLEAN ClockOn(UINT32 Offset)
{
    UINT32 value = MmioRead32(GCC_BASE + Offset);
    return (value & 3) && (!(value & BIT31) || (value & BIT1));
}
EFI_STATUS UfsStart(struct mailbox *Box, UINT64 *Last, UINT32 *BlockBytes)
{
    UINTN pages = 2 + EFI_SIZE_TO_PAGES(UFS_DATA_BYTES);
    Stage(Box, "UFS clocks");
    if (!(MmioRead32(GCC_BASE + GCC_UFS_PHY_GDSCR) & BIT31) ||
        !ClockOn(GCC_UFS_PHY_AXI_ENABLE) || !ClockOn(GCC_UFS_PHY_AHB_ENABLE) ||
        !ClockOn(GCC_AGGRE_UFS_PHY_AXI_ENABLE)) return EFI_NOT_READY;
    Stage(Box, "UFS HCI");
    if (!(ReadReg(0x34) & 1) || (ReadReg(0x30) & 15) != 15 || ReadReg(0x58) || ReadReg(0x78) ||
        ((ReadReg(0) & BIT30) && (ReadReg(0x300) & 1)) || (ReadReg(0x20) & FATAL_STATUS))
        return EFI_NOT_READY;
    mClaimed = TRUE;
    WriteReg(0x24, 0);
    WriteReg(0x60, 0);
    if (!WaitReg(0x60, 1, 0, 100)) return EFI_TIMEOUT;
    // HCI and the SMMU may retain these addresses past ExitBootServices.
    UINT64 *tables = AllocateReservedPages(4);
    mTrl = AllocateReservedPages(pages);
    if (!tables || !mTrl) return EFI_OUT_OF_RESOURCES;
    ZeroMem(tables, 4 * EFI_PAGE_SIZE);
    ZeroMem(mTrl, pages * EFI_PAGE_SIZE);
    mCommand = mTrl + EFI_PAGE_SIZE;
    mData = mCommand + EFI_PAGE_SIZE;
    Stage(Box, "UFS SMMU");
    const CHAR8 *error = UfsAttachStream(tables, (UINTN)mTrl, (unsigned)pages);
    if (error) { Stage(Box, error); return EFI_DEVICE_ERROR; }
    Stage(Box, "UFS link");
    EFI_STATUS status = StartLink();
    if (EFI_ERROR(status)) return status;
    WriteReg(0x4c, 0);
    WriteReg(0x50, UFS_IOVA_BASE);
    WriteReg(0x54, 0);
    WriteReg(0x20, ReadReg(0x20));
    WriteReg(0x60, 1);
    if (!WaitReg(0x60, 1, 1, 100) || !WaitReg(0x30, 3, 3, 100)) return EFI_NOT_READY;
    Stage(Box, "UFS power");
    status = WakeDevice();
    if (EFI_ERROR(status)) return status;
    Stage(Box, "UFS LUN0 capacity");
    status = Scsi(UfsReadCapacity16, FALSE, 0, 0, 32);
    if (!EFI_ERROR(status)) status = UfsParseCapacity(mData, 32, Last, BlockBytes);
    if (!EFI_ERROR(status)) mBlockBytes = *BlockBytes;
    return status;
}
EFI_STATUS UfsRead(UINT32 Lba, UINT16 Blocks, VOID *Buffer)
{
    UINT32 bytes = Blocks * mBlockBytes;
    if (!Blocks || !Buffer || !mBlockBytes || bytes > UFS_DATA_BYTES) return EFI_BAD_BUFFER_SIZE;
    EFI_STATUS status = Scsi(UfsReadLba10, FALSE, Lba, Blocks, bytes);
    if (!EFI_ERROR(status)) CopyMem(Buffer, mData, bytes);
    return status;
}
EFI_STATUS UfsWrite(UINT32 Lba, UINT16 Blocks, CONST VOID *Buffer)
{
    UINT32 bytes = Blocks * mBlockBytes;
    if (!Blocks || !Buffer || !mBlockBytes || bytes > UFS_DATA_BYTES) return EFI_BAD_BUFFER_SIZE;
    CopyMem(mData, Buffer, bytes);
    return Scsi(UfsReadLba10, TRUE, Lba, Blocks, bytes);
}
EFI_STATUS UfsStop(struct mailbox *box)
{
    if (!mClaimed) return EFI_SUCCESS;
    if (ReadReg(0x58) || ReadReg(0x78)) return EFI_NOT_READY;
    checkpoint(box, "UFS queue stopping\n");
    WriteReg(0x60, 0);
    if (!WaitReg(0x60, 1, 0, 100)) return EFI_TIMEOUT;
    checkpoint(box, "UFS queue stopped\n");
    if (ReadReg(0x58) || ReadReg(0x78)) return EFI_NOT_READY;
    checkpoint(box, "UFS SMMU context disabling\n");
    if (UfsReleaseContext()) return EFI_DEVICE_ERROR;
    checkpoint(box, "UFS SMMU context disabled\n");
    if (!(ReadReg(0x34) & 1) || (ReadReg(0x30) & 15) != 15 ||
        ReadReg(0x58) || ReadReg(0x78) || (ReadReg(0x20) & FATAL_STATUS))
        return EFI_NOT_READY;
    mClaimed = FALSE;
    return EFI_SUCCESS;
}
