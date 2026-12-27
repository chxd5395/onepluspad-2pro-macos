/* SPDX-License-Identifier: MIT */
#ifndef NATIVE_ADRENO_SMMU_CONTEXT_H
#define NATIVE_ADRENO_SMMU_CONTEXT_H
#include <IOKit/IOTypes.h>
#include "ArmSmmu4KProgram.h"
#include "GpuSpace.h"

/* The board's SMMU register programmer, injected into a context (ARCHITECTURE 2.2): the context keeps the qualified table pool
 * preparation of the kit (ArmSmmu4KLivePrepare through NativeAdrenoPrepareSmmuMemory) and the kit's image encoder, and asks the
 * programmer to put that image into a context bank and to route streams to it under the board's own rules. On the 13T this is
 * A830Smmu (ARCHITECTURE 4.5.4-4.5.7): FAULT-first stream claims, the tolerance rules of a hypervisor-emulated global space, a
 * TTBR1 guard table, record-only fault status. It never calls ArmSmmu4KProgramDisabledContext or ArmSmmu4KAttachStreams, whose
 * exact-value preconditions (S2CR 0x00020000, sGFSR 0, exact ACTLR) the hardware does not meet.
 * Every callback returns kIOReturnSuccess or the step's error; a failed callback leaves its resources retained. */
struct NativeAdrenoSmmuProgramReport {
    ArmSmmu4KContextImage want;      /* what the programmer wrote (the kit's image with the board's TTBR1/TCR changes) */
    ArmSmmu4KContextImage got;       /* the readback after the enable (ARCHITECTURE 4.5.4 step 14) */
    uint32_t actlr;                  /* written, and as read back (record only) */
    uint32_t actlr_read;
    uint32_t fsr;                    /* FSR after the enable (record only, step 16) */
    uint32_t mismatch;               /* fields beyond the tolerance rules: bit 0 CBAR, 1 CBA2R, 2 TCR, 3 TCR2, 4 MAIR0, 5 MAIR1,
                                        6 TTBR0, 7 TTBR1, 8 SCTLR */
    uint32_t step;                   /* last step started (ARCHITECTURE 8.3 numbering of the programmer) */
    uint32_t writes;                 /* register writes issued */
    uint64_t context_offset;         /* the bank's byte offset in the SMMU window */
};
struct NativeAdrenoSmmuProgrammer {
    void *cookie;
    /* The I/O the context's address space gives the kit's TLB transactions: only TLB maintenance of this bank goes through it after the
     * space's attach (TLBIVA* as one 64-bit store, TLBIASID/TLBIALL/TLBSYNC as 32-bit stores, TLBSTATUS polled under the board's
     * time budget). */
    const ArmSmmu4KIo *io;
    uint32_t id0,id1,id2;            /* the SMMU's IDR0/IDR1/IDR2 as read by the programmer, for the kit's encoder */
    /* ARCHITECTURE 4.5.4 steps 1-2: the stream's S2CR to FAULT, then its exact SMR. */
    IOReturn (*claim)(void *cookie,unsigned bank,const ArmSmmu4KStream *stream);
    /* Steps 3-14: program and enable bank from image (TTBR1 replaced by ttbr1: 0, or ASID<<48 | a zeroed guard table, which
     * also sets the TTBR1 walk fields with EPD1 kept set). report is filled on every outcome. */
    IOReturn (*program)(void *cookie,unsigned bank,const ArmSmmu4KContextImage *image,uint64_t ttbr1,
                        NativeAdrenoSmmuProgramReport *report);
    /* Steps 15-16: the claimed stream's S2CR to translate to bank. */
    IOReturn (*route)(void *cookie,unsigned bank,const ArmSmmu4KStream *stream);
    /* Read-only: every stream routes to bank, the bank is enabled with this programmer's image (tolerance rules applied). */
    IOReturn (*verify)(void *cookie,unsigned bank,const ArmSmmu4KStream *streams,size_t count);
    /* The streams' S2CR back to FAULT, their SMRs kept valid so the SIDs stay blocked (ARCHITECTURE 4.5.7). */
    IOReturn (*fault)(void *cookie,unsigned bank,const ArmSmmu4KStream *streams,size_t count);
    /* SCTLR = 0, TLBIALL and TLBSYNC; only after fault. Tables may be freed only when this succeeded. */
    IOReturn (*disable)(void *cookie,unsigned bank);
    /* As GpuWalker's. */
    IOReturn (*discard)(void *cookie,unsigned bank,uint64_t physical);
};
/* The registers answer only while the GPU is awake. */
struct NativeAdrenoSmmuPower {
    void *context;
    bool (*begin)(void *);                             /* false: they do not answer */
    void (*end)(void *);
    bool (*still)(void *);                             /* as GpuWalker's */
};

/* One SMMU context bank translating through a GpuSpace's tables (TTBR0): claim the streams, program the bank through the programmer,
 * then route the streams. The steps run in this order; a failure leaves the earlier state retained and this object unusable. The bank
 * number, ASID and stream slots are the board's. No power, clock, reset or global SMMU setup is performed here. */
class NativeAdrenoSmmuContext final {
    ArmSmmu4KConfig tables_{};
    ArmSmmu4KResult root_{};
    ArmSmmu4KContextConfig config_{};
    NativeAdrenoSmmuProgrammer programmer_{};
    NativeAdrenoSmmuProgramReport report_{};
    ArmSmmu4KStream streams_[8]{};
    size_t stream_count_=0,routed_=0;
    uint64_t upper_guard_=0;
    NativeAdrenoSmmuPower power_{};
    unsigned bank_=0;
    bool prepared_=false,programmed_=false,attached_=false,poisoned_=false;
    IOReturn flush(uint64_t iova,uint64_t bytes);
    template<class F> IOReturn awake(F f)
    {
        if(!power_.begin)return f();
        if(!power_.begin(power_.context))return kIOReturnNotReady;
        const IOReturn done=f();
        power_.end(power_.context);
        return done;
    }
public:
    enum : size_t {MaxStreams=8};
    NativeAdrenoSmmuContext()=default;
    NativeAdrenoSmmuContext(const NativeAdrenoSmmuContext &)=delete;
    NativeAdrenoSmmuContext &operator=(const NativeAdrenoSmmuContext &)=delete;
    /* root: the address of the space's one zeroed, published root page (GpuSpace::prepare). */
    IOReturn prepare(uint64_t root,unsigned bank,unsigned asid,unsigned output_bits,unsigned input_bits);
    /* The TTBR1 guard of a lower context (CB0, ARCHITECTURE 4.5.4 step 9): the physical address of one zeroed, published,
     * 4 KiB-aligned table page below 2^output_bits. Only after prepare and before program; 0 keeps TTBR1 = 0 (CB2). */
    IOReturn setUpperGuard(uint64_t physical);
    /* Claims each stream (steps 1-2), then programs and enables the bank (steps 3-14) through programmer. */
    IOReturn program(const NativeAdrenoSmmuProgrammer *programmer,const ArmSmmu4KStream *streams,size_t count);
    /* Routes the claimed streams to the enabled bank (steps 15-16). */
    IOReturn attach();
    /* One more stream on the enabled, attached bank: claim then route (the LPAC stream, ARCHITECTURE 4.5.5). */
    IOReturn addStream(const ArmSmmu4KStream &stream);
    /* Only after attach: the bank walks the space's tables from here on. */
    IOReturn walk(GpuSpace &space);
    void setPower(const NativeAdrenoSmmuPower &power) {power_=power;}
    /* The programmer's report of the program step (zero before it ran). */
    const NativeAdrenoSmmuProgramReport *programReport() const {return &report_;}
    size_t streamCount() const {return attached_?stream_count_:0;}
};
#endif
