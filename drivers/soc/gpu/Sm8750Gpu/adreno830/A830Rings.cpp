/* SPDX-License-Identifier: MIT */
#include "A830Rings.h"
#include "A830Regs.h"
#include "AdrenoPM4.h"
#include <string.h>
#ifndef GPU_HOST_TEST
#include "FrameTrace.h"
extern "C" ErhaiTraceRing erhai_trace_gpu;
#define RING_TRACE(...) ERHAI_TRACE(&erhai_trace_gpu,__VA_ARGS__)
#else
#define RING_TRACE(...) ((void)0)
#endif

/* struct a6xx_preempt_record (a6xx_gpu.h), gen8_cp_preemption_record (adreno_gen8.h): the head of a record; the rest is the CP's. */
struct A830Rings::Record {
    uint32_t magic,info,error,data,cntl,rptr,wptr,reserved;
    uint64_t rptr_addr,rbase,counter,bv_rptr_addr;
};

IOReturn A830Rings::attach(const NativeAdrenoRingIo &io,const NativeAdrenoGpuBuffer *buffers,uint64_t ttbr0)
{
    if(!lock_.init() || !(alarm_=GpuCallAllocate([](void *self,void *) {
        A830Rings *const rings=static_cast<A830Rings *>(self);
        {GpuHeld held(rings->lock_);rings->alarm_at_=0;}
        rings->look();
    },this)))return kIOReturnNoMemory;
    least_=GpuNsToAbs(AheadNs);
    const auto cpu=[&](unsigned buffer) {return const_cast<void *>(buffers[buffer].cpu);};
    io_=io;
    io_.more_cookie=this;
    io_.more=[](void *self) {
        static_cast<A830Rings *>(self)->look();
        return static_cast<A830Rings *>(self)->failed()?kIOReturnTimeout:kIOReturnSuccess;
    };
    /* struct a7xx_cp_smmu_info. Every program has the same tables, so a switch writes the address the context bank has already, with
     * its ASID as CP_SMMU_TABLE_UPDATE would (a6xx_set_pagetable). */
    const struct {uint32_t magic,reserved;uint64_t ttbr0;uint32_t asid,context_idr,context_bank;} smmu=
        {A830_PREEMPT_SMMU_INFO_MAGIC,0,ttbr0,A830_PREEMPT_SMMU_INFO_ASID,0,0};
    memcpy(cpu(GpuBufferSmmuInfo),&smmu,sizeof smmu);
    smmu_iova_=buffers[GpuBufferSmmuInfo].iova;
    /* gen8_preemption_prepare_postamble(): clears the performance counters. Linux has the A6XX registers here on this GPU, too. */
    uint32_t postamble[11]={0,1,0,1,0,3,A8XX_RBBM_PERFCTR_SRAM_INIT_STATUS,0,1,1,0};   /* 3: until equal */
    if(AdrenoPM4Type4(A8XX_RBBM_PERFCTR_SRAM_INIT_CMD,1,&postamble[0])!=AdrenoPM4Success ||
       AdrenoPM4Type4(A8XX_RBBM_SLICE_PERFCTR_SRAM_INIT_CMD,1,&postamble[2])!=AdrenoPM4Success ||
       AdrenoPM4Type7(A8XX_PM4_CP_WAIT_REG_MEM,6,&postamble[4])!=AdrenoPM4Success)return kIOReturnIOError;
    memcpy(cpu(GpuBufferPostamble),postamble,sizeof postamble);
    for(unsigned r=0;r<Count;++r) {
        const NativeAdrenoGpuBuffer &ring=buffers[GpuBufferRing+r],&memptrs=buffers[GpuBufferMemptrs+r];
        record_[r]=static_cast<Record *>(cpu(GpuBufferRecord+r));
        record_iova_[r]=buffers[GpuBufferRecord+r].iova;
        /* A part of the numbers each: whoever sees one knows the ring. */
        const IOReturn status=ring_[r].attach(&io_,cpu(GpuBufferRing+r),size_t(ring.bytes),ring.iova,cpu(GpuBufferMemptrs+r),
            size_t(memptrs.bytes),memptrs.iova,{record_iova_[r],buffers[GpuBufferPostamble].iova,11,r!=Desktop,r<<30});
        if(status)return status;
    }
    return kIOReturnSuccess;
}

void A830Rings::restart()
{
    for(unsigned r=0;r<Count;++r) {
        (void)ring_[r].recover();
        const uint64_t memptrs=ring_[r].memptrsIova();
        *record_[r]={A830_PREEMPT_RECORD_MAGIC,0,0,0,A830_CP_RB_CNTL_VALUE,0,0,0,memptrs+A830_MEMPTRS_RPTR,ring_[r].ringIova(),0,
            memptrs+A830_MEMPTRS_BV_RPTR};
    }
    (void)io_.write32(io_.cookie,A8XX_GMUCX_PWR_COL_PREEMPTION_KEEPALIVE,0);   /* of a switch that never ended */
    GpuHeld held(lock_);
    __atomic_store_n(&current_,uint32_t(Desktop),__ATOMIC_RELEASE);
    __atomic_store_n(&switching_,0u,__ATOMIC_RELEASE);
    __atomic_store_n(&failed_,false,__ATOMIC_RELEASE);
    stopped_=working_=false;waiting_=0;
}

void A830Rings::wipe()
{
    for(Record *record:record_)memset(static_cast<void *>(record),0,A830_PREEMPT_RECORD_BYTES);
}

IOReturn A830Rings::submit(unsigned on,uint32_t context,const GpuIb *ibs,unsigned count,uint32_t *seq)
{
    NativeAdrenoRing &ring=ring_[on];
    size_t words=0;
    const auto packet=[&](unsigned opcode,unsigned payload) {AdrenoPM4Type7(opcode,payload,&words_[words++]);};
    for(unsigned i=0;i<count;++i) {
        if(i && ibs[i].flags&GpuIbBegins)words+=ring.between(words_+words);
        packet(A8XX_PM4_CP_INDIRECT_BUFFER,3);
        words_[words++]=uint32_t(ibs[i].iova);words_[words++]=uint32_t(ibs[i].iova>>32);words_[words++]=ibs[i].dwords;
    }
    if(count)ring.useContext(context);
    else {packet(A8XX_PM4_CP_NOP,1);words_[words++]=0;}
    const IOReturn status=ring.submitFramed(words_,words,seq);
    if(!status)RING_TRACE(kErhaiTraceGpuSubmit,*seq,context,on);
    return status;
}

void A830Rings::enter(unsigned ring,uint64_t used)
{
    GpuHeld held(lock_);
    if(ring==current_)working_=false;
    const uint64_t start=least_-GpuNsToAbs(AheadNs);
    __atomic_store_n(&used_[ring],used>start?used:start,__ATOMIC_RELAXED);
}

void A830Rings::look()
{
    GpuHeld held(lock_);
    for(unsigned r=0;r<Count;++r)if(const uint32_t fence=completed(r);fence!=traced_[r]) {
        RING_TRACE(kErhaiTraceGpuRetire,fence,traced_[r],0);
        traced_[r]=fence;
    }
    if(stopped_ || (switching_ && !arrived()))return;
    uint64_t again=0;
    IOReturn status=ring_[current_].catchUp();
    if(!status)if(const unsigned to=turn(&again);to!=current_)status=leave(to);
    if(status) {
        stopped_=true;
        __atomic_store_n(&failed_,true,__ATOMIC_RELEASE);
    } else if(again && (!alarm_at_ || again<alarm_at_)) {
        alarm_at_=again;
        GpuCallEnterDelayed(alarm_,again);
    }
}

void A830Rings::charge(uint64_t now)
{
    if(working_)__atomic_store_n(&used_[current_],used_[current_]+(now-charged_),__ATOMIC_RELAXED);
    charged_=now;
}

/* The ring the CP is to be on; again: when to ask next, for time alone changes the answer. */
unsigned A830Rings::turn(uint64_t *again)
{
    const uint64_t now=GpuNow(),ahead=GpuNsToAbs(AheadNs);
    charge(now);
    const bool desktop=busy(Desktop),here=busy(current_);
    working_=current_!=Desktop && here;
    unsigned other=current_;                           /* of the applications' other rings */
    for(unsigned r=1;r<Count;++r)if(r!=current_ && busy(r) && (other==current_ || used_[r]<used_[other]))other=r;
    if(other!=current_ || working_) {
        const uint64_t least=working_ && used_[current_]<used_[other]?used_[current_]:used_[other];
        if(least>least_)least_=least;
    }
    if(current_==Desktop) {
        if(!here || other==current_) {waiting_=0;return other;}
        if(!waiting_)waiting_=now;
        *again=waiting_+GpuNsToAbs(PatienceNs);
        return now>=*again?other:current_;
    }
    if(!here)return desktop?unsigned(Desktop):other;
    if(desktop) {
        *again=until_;
        return now>=until_?unsigned(Desktop):current_;
    }
    if(other==current_)return other;
    if(used_[current_]>=used_[other]+ahead)return other;
    *again=now+(used_[other]+ahead-used_[current_]);
    return current_;
}

/* a8xx_preempt_trigger(). The GMU must not take the power between these writes. */
IOReturn A830Rings::leave(unsigned to)
{
    NativeAdrenoRing &ring=ring_[current_];
    next_=to;
    if(working_ && to!=Desktop)__atomic_store_n(&used_[to],used_[to]+GpuNsToAbs(InterruptNs),__ATOMIC_RELAXED);
    record_[to]->wptr=ring_[to].give();
    if(io_.barrier(io_.cookie) || io_.write32(io_.cookie,A8XX_GMUCX_PWR_COL_PREEMPTION_KEEPALIVE,1))return kIOReturnIOError;
    IOReturn status=ring.writeFenced(A8XX_CP_CONTEXT_SWITCH_SMMU_INFO,smmu_iova_,2,A830_AHB_FENCE_STATUS_WRITEDROPPED1);
    if(!status)status=ring.writeFenced(A8XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR,record_iova_[to],2,
        A830_AHB_FENCE_STATUS_WRITEDROPPED1);
    asked_=GpuNow();
    __atomic_store_n(&switching_,1u,__ATOMIC_RELEASE);
    if(!status)status=ring.writeFenced(A8XX_CP_CONTEXT_SWITCH_CNTL,A830_CP_CONTEXT_SWITCH_CNTL_VALUE,1,
        A830_AHB_FENCE_STATUS_WRITEDROPPED1);
    return status;
}

/* a8xx_preempt_irq(). A look can come at any time, not only with the interrupt at the end: the CP clears STOP as it begins to save, and BUSY
 * when it has restored the next ring, with the write pointer of the record. */
bool A830Rings::arrived()
{
    uint32_t cntl;
    if(io_.read32(io_.cookie,A8XX_CP_CONTEXT_SWITCH_CNTL,&cntl) ||
       cntl&(A8XX_CP_CONTEXT_SWITCH_CNTL_STOP|A8XX_CP_CONTEXT_SWITCH_CNTL_BUSY))return false;
    (void)io_.write32(io_.cookie,A8XX_GMUCX_PWR_COL_PREEMPTION_KEEPALIVE,0);
    const uint64_t now=GpuNow();
    charge(now);
    working_=false;
    __atomic_store_n(&current_,next_,__ATOMIC_RELEASE);
    __atomic_store_n(&switching_,0u,__ATOMIC_RELEASE);
    until_=waiting_?now+GpuNsToAbs(TurnNs):0;
    waiting_=0;
    const uint32_t us=uint32_t(GpuAbsToNs(now-asked_)/1000);
    if(times_.add(us))times_.longest=us;
    return true;
}
