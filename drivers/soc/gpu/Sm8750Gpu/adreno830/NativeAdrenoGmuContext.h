/* SPDX-License-Identifier: MIT */
#ifndef NATIVE_ADRENO_GMU_CONTEXT_H
#define NATIVE_ADRENO_GMU_CONTEXT_H
#include "GpuSpace.h"
#include "NativeAdrenoSmmuContext.h"

/* The GMU's own SMMU context (ARCHITECTURE 4.5.4 first half, 4.7.2): its 0..2 GiB space, one context bank programmed and routed through
 * the board's programmer (CB2, ASID 3, slot 1, SID 5), then the GMU memory mapped by its owner (NativeAdrenoGmuMemory, from the firmware's
 * PREALLOC metadata) through the map hook. Bank, ASID, slot and SID are board inputs. There is no teardown. The caller keeps CX powered,
 * the SMMU clocks running and the GMU halted: the GMU fetches its code from DDR through this bank, so it is built before the firmware
 * is loaded (4.7.1). */
enum : uint64_t {GmuContextApertureBytes=0x80000000};
struct NativeAdrenoGmuContextReport {
    uint32_t step;                  /* last step started, NativeAdrenoGmuContext::Step (NativeAdrenoGpuContext::Step) */
    IOReturn status;                /* of that step */
    uint32_t output_bits;           /* the allocation ceiling used: the programmer's IDR2.OAS, capped at 40 */
    uint32_t streams;               /* streams routed */
    NativeAdrenoSmmuProgramReport program;   /* the programmer's report of the program step */
};
struct NativeAdrenoGmuContextConfig {
    const NativeAdrenoSmmuProgrammer *programmer;
    unsigned bank,asid,slot;        /* CB2, 3, 1 (board cb_gmu, cb_gmu + 1, the surveyed GMU slot) */
    uint16_t sid;                   /* 5 */
    /* Maps the GMU memory (privileged, R/W, the CACHE ranges also executable). */
    IOReturn (*map)(GpuSpace *);
};
class NativeAdrenoGmuContext final {
    NativeAdrenoSmmuContext smmu_;
    GpuSpace space_;
    bool used_=false;
public:
    enum Step : uint32_t {Allocate=1,Prepare,Program,Attach,VmAttach,Map,Ready};
    /* One attempt per object. */
    IOReturn bringUp(const NativeAdrenoGmuContextConfig &config,NativeAdrenoGmuContextReport *report);
};
/* The output size of an SMMU context from IDR2.OAS ({32,36,40,42,44,48}), capped at the driver's 40-bit allocation ceiling;
 * 0 for an encoding the kit cannot use. */
unsigned NativeAdrenoSmmuOutputBits(uint32_t idr2);
#endif
