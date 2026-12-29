/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoRing.h"
#include "A830Regs.h"
#include "AdrenoPM4.h"
#include <IOKit/IOLib.h>

/* Gen8 register numbers are A830Regs.h's (Mesa A8XX names). Packet opcodes and events are adreno_pm4.xml's: CP_EVENT_WRITE7
 * (0x46; event 0x31 CACHE_CLEAN, WRITE_ENABLED bit 27, IRQ bit 31), CP_THREAD_CONTROL (0x17; BR 1, BV 2, BOTH 3, SYNC_THREADS
 * bit 31), CP_SET_MARKER (0x65; 0x101 IFPC disable, 0x100 enable), CP_WAIT_TIMESTAMP (0x14), CP_RESET_CONTEXT_STATE (0x1f),
 * CP_WAIT_REG_MEM (0x3c, WRITE_EQ 3), CP_WAIT_FOR_IDLE (0x26), CCU_INVALIDATE_DEPTH 0x18 / COLOR 0x19, LRZ flush 0x26,
 * CACHE_FLUSH7 0x32 and CACHE_INVALIDATE7 0x33. The framing follows Linux a7xx_submit() and the A8XX branch of
 * a6xx_set_pagetable() (ARCHITECTURE 4.10). */
const NativeAdrenoRingRegs NativeAdrenoRingGen8Regs={
    A8XX_CP_RB_BASE,A8XX_CP_RB_CNTL,A8XX_CP_RB_RPTR_ADDR,A8XX_CP_RB_RPTR_ADDR_BV,
    A8XX_CP_RB_WPTR,A8XX_CP_SCRATCH_GLOBAL(2),
    A8XX_RBBM_PERFCTR_SRAM_INIT_CMD,A8XX_RBBM_SLICE_PERFCTR_SRAM_INIT_CMD,A8XX_RBBM_PERFCTR_SRAM_INIT_STATUS};

namespace {
enum : uint32_t {
    RingFenceOpcode = A8XX_PM4_CP_EVENT_WRITE7,
    RingFenceEvent = A8XX_EVENT_CACHE_CLEAN,
    RingFenceEnable = A8XX_CP_EVENT_WRITE7_WRITE_ENABLED,
    RingFenceIrq = A8XX_CP_EVENT_WRITE7_IRQ,
    RingBlockBytes = A830_RING_BLOCK_BYTES,
    RingThreadControl = A8XX_PM4_CP_THREAD_CONTROL,
    RingThreadBr = A8XX_CP_THREAD_BR,
    RingThreadBv = A8XX_CP_THREAD_BV,
    RingThreadBoth = A8XX_CP_THREAD_BOTH,
    RingSyncThreads = A8XX_CP_THREAD_SYNC,
    RingSetMarker = A8XX_PM4_CP_SET_MARKER,
    RingWaitTimestamp = A8XX_PM4_CP_WAIT_TIMESTAMP,
    RingCcuInvalidateDepth = A8XX_EVENT_CCU_INVALIDATE_DEPTH,
    RingCcuInvalidateColor = A8XX_EVENT_CCU_INVALIDATE_COLOR,
    /* Every prologue's BR-only part ends with the GPU cache flush and invalidate the SQE's CP_SMMU_TABLE_UPDATE handler would
     * do (this ring never sends that packet): CACHE_FLUSH7, CACHE_INVALIDATE7 and a wait for idle. */
    RingCacheFlush7 = A8XX_EVENT_CACHE_FLUSH7,
    RingCacheInvalidate7 = A8XX_EVENT_CACHE_INVALIDATE7,
    RingWaitForIdle = A8XX_PM4_CP_WAIT_FOR_IDLE,
    RingResetContextState = A8XX_PM4_CP_RESET_CONTEXT_STATE,
    RingResetAll = 0xf,              /* CLEAR_ON_CHIP_TS | CLEAR_RESOURCE_TABLE | CLEAR_BV_BR_COUNTER | RESET_GLOBAL_LOCAL_TS */
    RingLrzFlushInvalidate = A8XX_EVENT_LRZ_CACHE_FLUSH,
    RingCacheInvalidate = 0x31,      /* the event a6xx_set_pagetable() emits after the SRAM init */
    RingWaitRegMem = A8XX_PM4_CP_WAIT_REG_MEM,
    RingWaitWriteEq = 3,
    RingFenceKernel = 0,
    RingFenceFramed = 1,
    RingFenceNone = 2
};
/* Packs one TYPE7 packet into words; returns the next free index or 0 when the header cannot be built. */
size_t packet(uint32_t *words,size_t at,uint32_t opcode,const uint32_t *payload,uint32_t count)
{
    if(AdrenoPM4Type7(opcode,count,&words[at])!=AdrenoPM4Success)return 0;
    for(uint32_t i=0;i<count;++i)words[at+1+i]=payload[i];
    return at+1+count;
}
/* No address to write to and no interrupt of its own; the 1 is the value that address would get (a6xx_flush_yield). */
size_t yield(uint32_t *words,size_t at)
{
    static const uint32_t none[4]={0,0,1,0};
    return packet(words,at,A8XX_PM4_CP_CONTEXT_SWITCH_YIELD,none,4);
}
size_t type4(uint32_t *words,size_t at,uint32_t reg,uint32_t value)
{
    if(!at || AdrenoPM4Type4(reg,1,&words[at])!=AdrenoPM4Success)return 0;
    words[at+1]=value;return at+2;
}
}

IOReturn NativeAdrenoRing::poison()
{
    __atomic_store_n(&poisoned_,true,__ATOMIC_RELEASE);return kIOReturnIOError;
}
/* KGSL gen8_fenced_write (ARCHITECTURE 4.13.2): a write that arrives while the GX domain is not ready is dropped and flagged. It is
 * then given again after 10 us, at most 200 times; more than 100 tries is recorded, the 200th failure is an error and poisons the
 * ring (the device goes to recovery). The status is not cleared between tries, as in KGSL and Linux. */
IOReturn NativeAdrenoRing::writeFenced(uint32_t reg,uint64_t value,unsigned words,uint32_t dropped)
{
    /* Each half on its own (gen8_fenced_write, a6xx_fenced_write): the first can wake GX and be lost, and the second arrive. */
    if(words>1)if(const IOReturn status=writeFenced(reg,uint32_t(value),1,dropped))return status;
    reg+=words-1;value>>=32*(words-1);
    ++wptr_.writes;
    for(uint32_t tries=0;;++tries) {
        if(io_.write32(io_.cookie,reg,uint32_t(value)))return poison();
        if(!io_.fence_status)return kIOReturnSuccess;
        uint32_t status=0;
        if(io_.barrier(io_.cookie) || io_.fence_status(io_.fence_cookie,0,&status))return poison();
        if(!(status&dropped)) {
            if(tries)++wptr_.dropped;
            if(tries>NativeAdrenoRingWptrSlowAfter)++wptr_.slow;
            return kIOReturnSuccess;
        }
        if(tries+1>=NativeAdrenoRingWptrRetries) {
            ++wptr_.dropped;++wptr_.failures;
            poison();
            return kIOReturnTimeout;
        }
        if(io_.delay_us)io_.delay_us(io_.cookie,NativeAdrenoRingWptrDelayUs);
        ++wptr_.retries;
    }
}
IOReturn NativeAdrenoRing::catchUp()
{
    const uint32_t to=writeIndex();
    if(to==given_)return kIOReturnSuccess;
    const IOReturn status=writeFenced(regs_.wptr,to,1,A830_AHB_FENCE_STATUS_WRITEDROPPED0);
    if(!status)given_=to;
    return status;
}
/* a6xx_emit_set_pseudo_reg(): with every submission, for CP_RESET_CONTEXT_STATE forgets the addresses. The record's SMMU, unprivileged and
 * counter parts are not used, as in Linux. */
size_t NativeAdrenoRing::switchWords(uint32_t *words,size_t at) const
{
    const uint32_t save[12]={A8XX_PSEUDO_REG_SMMU_INFO,0,0,
        A8XX_PSEUDO_REG_NON_SECURE_SAVE_ADDR,uint32_t(switch_.record),uint32_t(switch_.record>>32),
        A8XX_PSEUDO_REG_NON_PRIV_SAVE_ADDR,0,0,A8XX_PSEUDO_REG_COUNTER,0,0};
    const uint32_t amble[3]={uint32_t(switch_.postamble),uint32_t(switch_.postamble>>32),A8XX_CP_SET_AMBLE_KMD(switch_.postamble_words)};
    at=packet(words,at,A8XX_PM4_CP_SET_PSEUDO_REG,save,12);
    return at?packet(words,at,A8XX_PM4_CP_SET_AMBLE,amble,3):0;
}
/* The prologue of a framed submission, as a7xx_submit(): BR with synced threads, then (on a context change) the A8XX context
 * entry of a6xx_set_pagetable(): wait for the last fence, reset the BR/BV synchronization state between thread syncs, LRZ
 * flush, both performance counter SRAM inits (RBBM and slice), the cache event and the wait until RBBM_PERFCTR_SRAM_INIT_STATUS
 * bit 0; then the cache flush/invalidate with a wait for idle, both threads and IFPC off around the user words. The thread the
 * user words run on must be BOTH, as Linux selects it (on the Gen8 A840 a BR-only thread stopped Turnip's first submission:
 * tu_init_hw needs BV to see its buffer). */
IOReturn NativeAdrenoRing::emitPrologue(uint32_t at,bool reset,uint32_t waitFor,uint32_t *end)
{
    const uint32_t mask=(uint32_t)(ring_bytes_/4-1);
    uint32_t words[NativeAdrenoRingPrologueWords+NativeAdrenoRingResetWords+NativeAdrenoRingMarkerWords]={0};
    const uint32_t br=RingSyncThreads|RingThreadBr,syncBoth=RingSyncThreads|RingThreadBoth,both=RingThreadBoth,
        marker=A830_CP_SET_MARKER_IFPC_DISABLE,start=A830_CP_SET_MARKER_IB1LIST_START;
    const uint32_t count=NativeAdrenoRingPrologueWords+(reset?uint32_t(NativeAdrenoRingResetWords):0u)+
        (switch_.anywhere?uint32_t(NativeAdrenoRingMarkerWords):0u);
    size_t n=packet(words,0,RingThreadControl,&br,1);
    if(reset) {
        const uint64_t at4=fence_iova_+A830_MEMPTRS_FENCE;
        const uint32_t wait[4]={0,(uint32_t)at4,(uint32_t)(at4>>32),waitFor},all=RingResetAll,lrz=RingLrzFlushInvalidate,
            invalidate=RingCacheInvalidate;
        if(n)n=packet(words,n,RingWaitTimestamp,wait,4);
        if(n)n=packet(words,n,RingThreadControl,&syncBoth,1);
        if(n)n=packet(words,n,RingResetContextState,&all,1);
        if(n)n=packet(words,n,RingThreadControl,&syncBoth,1);
        if(n)n=packet(words,n,RingFenceOpcode,&lrz,1);
        if(n)n=packet(words,n,RingThreadControl,&br,1);
        n=type4(words,n,regs_.sram_init,1);
        if(regs_.slice_sram_init)n=type4(words,n,regs_.slice_sram_init,1);
        else if(n) {const uint32_t nop=0;n=packet(words,n,A8XX_PM4_CP_NOP,&nop,1);}   /* keeps the entry 28 words */
        if(n)n=packet(words,n,RingFenceOpcode,&invalidate,1);
        const uint32_t sram[6]={RingWaitWriteEq,regs_.sram_init_status,0,1,1,0};
        if(n)n=packet(words,n,RingWaitRegMem,sram,6);
    }
    const uint32_t flush=RingCacheFlush7,invalidate7=RingCacheInvalidate7;
    if(n)n=switchWords(words,n);
    if(n)n=packet(words,n,RingFenceOpcode,&flush,1);
    if(n)n=packet(words,n,RingFenceOpcode,&invalidate7,1);
    if(n)n=packet(words,n,RingWaitForIdle,nullptr,0);
    if(n)n=packet(words,n,RingThreadControl,&both,1);
    if(n)n=packet(words,n,RingSetMarker,&marker,1);
    if(n && switch_.anywhere)n=packet(words,n,RingSetMarker,&start,1);
    if(n!=count)return poison();
    for(uint32_t i=0;i<count;++i)ring_[(at+i)&mask]=words[i];
    *end=(at+count)&mask;return kIOReturnSuccess;
}
/* The timestamp fence of a kernel submission: the number into CP_SCRATCH_GLOBAL[2], then CACHE_CLEAN with the timestamp
 * write to memptrs+4 and the interrupt (RBBM_INT_0 bit 20 CP_CACHE_FLUSH_TS). */
IOReturn NativeAdrenoRing::emitFence(uint32_t at,uint32_t seqno,uint32_t *end)
{
    const uint32_t mask=(uint32_t)(ring_bytes_/4-1);
    uint32_t words[NativeAdrenoRingFenceWords]={0};
    const uint64_t at4=fence_iova_+A830_MEMPTRS_FENCE;
    const uint32_t event[4]={RingFenceEvent|RingFenceEnable|RingFenceIrq,(uint32_t)at4,(uint32_t)(at4>>32),seqno};
    if(AdrenoPM4Type4(regs_.scratch,1,&words[0])!=AdrenoPM4Success)return poison();
    words[1]=seqno;
    if(packet(words,2,RingFenceOpcode,event,4)!=NativeAdrenoRingFenceWords)return poison();
    for(uint32_t i=0;i<NativeAdrenoRingFenceWords;++i)ring_[(at+i)&mask]=words[i];
    *end=(at+NativeAdrenoRingFenceWords)&mask;return kIOReturnSuccess;
}
/* The fence of a framed submission (Linux a7xx_submit): CP_SCRATCH_GLOBAL[2]; BR invalidates the CCU depth and color caches;
 * BV writes its timestamp (CACHE_CLEAN) to memptrs+12; BR waits for it, so BR cannot report the submission while BV still
 * works on it; BR writes the ring timestamp with the interrupt to memptrs+4; both threads and IFPC back on, and the CP may go to the other
 * ring. CACHE_CLEAN
 * writes UCHE/CCU dirty data back before the timestamp, so a CPU that sees fence == seqno sees the GPU's writes. */
IOReturn NativeAdrenoRing::emitFramedFence(uint32_t at,uint32_t seqno,uint32_t *end)
{
    const uint32_t mask=(uint32_t)(ring_bytes_/4-1);
    uint32_t words[NativeAdrenoRingMarkerWords+NativeAdrenoRingFramedFenceWords]={0};
    const uint32_t stop=A830_CP_SET_MARKER_IB1LIST_END;
    size_t n=switch_.anywhere?packet(words,0,RingSetMarker,&stop,1):0;
    const uint32_t count=uint32_t(n)+NativeAdrenoRingFramedFenceWords;
    if(AdrenoPM4Type4(regs_.scratch,1,&words[n])!=AdrenoPM4Success)return poison();
    words[n+1]=seqno;
    const uint64_t at4=fence_iova_+A830_MEMPTRS_FENCE,bv=fence_iova_+NativeAdrenoRingFenceBvOffset;
    const uint32_t br=RingThreadBr,bvThread=RingThreadBv,both=RingThreadBoth,depth=RingCcuInvalidateDepth,
        color=RingCcuInvalidateColor,marker=A830_CP_SET_MARKER_IFPC_ENABLE;
    const uint32_t bvWrite[4]={RingFenceEvent|RingFenceEnable,(uint32_t)bv,(uint32_t)(bv>>32),seqno};
    const uint32_t bvWait[4]={0,(uint32_t)bv,(uint32_t)(bv>>32),seqno};
    const uint32_t fence[4]={RingFenceEvent|RingFenceEnable|RingFenceIrq,(uint32_t)at4,(uint32_t)(at4>>32),seqno};
    n=packet(words,n+2,RingThreadControl,&br,1);
    if(n)n=packet(words,n,RingFenceOpcode,&depth,1);
    if(n)n=packet(words,n,RingFenceOpcode,&color,1);
    if(n)n=packet(words,n,RingThreadControl,&bvThread,1);
    if(n)n=packet(words,n,RingFenceOpcode,bvWrite,4);
    if(n)n=packet(words,n,RingThreadControl,&br,1);
    if(n)n=packet(words,n,RingWaitTimestamp,bvWait,4);
    if(n)n=packet(words,n,RingFenceOpcode,fence,4);
    if(n)n=packet(words,n,RingThreadControl,&both,1);
    if(n)n=packet(words,n,RingSetMarker,&marker,1);
    if(n)n=yield(words,n);
    if(n!=count)return poison();
    for(uint32_t i=0;i<count;++i)ring_[(at+i)&mask]=words[i];
    *end=(at+count)&mask;return kIOReturnSuccess;
}
IOReturn NativeAdrenoRing::attach(const NativeAdrenoRingIo *io,void *ring,size_t ring_bytes,uint64_t ring_iova,void *fence,
    size_t fence_bytes,uint64_t fence_iova,const NativeAdrenoRingSwitch &switching)
{
    if(attached_)return kIOReturnBusy;
    if(!io || !io->write32 || !io->read32 || !io->barrier || !io->more || !ring || !fence ||
        ring_bytes<8192 || ring_bytes>(1u<<20) || (ring_bytes&(ring_bytes-1)) || (ring_iova&(ring_bytes-1)) ||
        fence_bytes<64 || (fence_iova&7) || fence_bytes>=(1u<<24))return kIOReturnBadArgument;
    io_=*io;regs_=NativeAdrenoRingGen8Regs;switch_=switching;issued_=switching.first;
    ring_=static_cast<volatile uint32_t *>(ring);ring_bytes_=ring_bytes;ring_iova_=ring_iova;
    fence_=static_cast<volatile uint32_t *>(fence);fence_bytes_=fence_bytes;fence_iova_=fence_iova;
    for(size_t i=0;i<fence_bytes_/4;++i)fence_[i]=0;
    attached_=true;
    return recover();
}
IOReturn NativeAdrenoRing::submit(const uint32_t *words,size_t word_count,uint32_t *fence)
{
    return submitWords(words,word_count,fence,RingFenceKernel);
}
IOReturn NativeAdrenoRing::submitFramed(const uint32_t *words,size_t word_count,uint32_t *fence)
{
    return submitWords(words,word_count,fence,RingFenceFramed);
}
IOReturn NativeAdrenoRing::submitRaw(const uint32_t *words,size_t word_count,uint32_t *wptr)
{
    return submitWords(words,word_count,wptr,RingFenceNone);
}
IOReturn NativeAdrenoRing::submitWords(const uint32_t *words,size_t word_count,uint32_t *fence,int kind)
{
    if(!fence || !words || !word_count)return kIOReturnBadArgument;
    *fence=0;
    if(!attached_ || poisoned())return kIOReturnNotReady;
    const uint32_t size_words=(uint32_t)(ring_bytes_/4),mask=size_words-1;
    const uint32_t seq=issued_==UINT32_MAX?1:issued_+1;    /* 0 names no submission */
    const bool framed=kind==RingFenceFramed,reset=framed && reset_pending_;
    const uint32_t extra=kind==RingFenceNone?0:!framed?uint32_t(NativeAdrenoRingFenceWords):
        NativeAdrenoRingPrologueWords+(reset?uint32_t(NativeAdrenoRingResetWords):0u)+NativeAdrenoRingFramedFenceWords+
        (switch_.anywhere?2*uint32_t(NativeAdrenoRingMarkerWords):0u);
    /* A stream that cannot fit an empty ring is refused for good; one that does not fit now waits for space. */
    if(word_count>size_words-NativeAdrenoRingGapWords-extra)return kIOReturnNoResources;
    /* The BR read pointer as the CP last wrote it to memptrs+0 (CP_RB_RPTR_ADDR, RBRPWB privileged): no GX register is read, so the
     * check works while GX is collapsed (IFPC). */
    const uint32_t rptr=__atomic_load_n(&fence_[A830_MEMPTRS_RPTR/4],__ATOMIC_ACQUIRE);
    if(rptr>=size_words)return poison();               /* an impossible read pointer: the CP or the memory is lost */
    const uint32_t used=(next_-rptr)&mask;
    if(word_count+extra+NativeAdrenoRingGapWords>size_words-used)return kIOReturnBusy;
    uint32_t at=next_;
    IOReturn status=framed?emitPrologue(at,reset,issued_,&at):kIOReturnSuccess;
    if(status)return status;
    for(size_t i=0;i<word_count;++i)ring_[(at+i)&mask]=words[i];
    uint32_t end=at=(at+(uint32_t)word_count)&mask;
    if(kind==RingFenceKernel)status=emitFence(at,seq,&end);
    else if(framed)status=emitFramedFence(at,seq,&end);
    if(status)return status;
    if(io_.barrier(io_.cookie))return poison();        /* dsb: every ring word lands before the CP sees WPTR */
    if(reset)reset_pending_=false;
    __atomic_store_n(&next_,end,__ATOMIC_RELEASE);     /* first: whoever sees the number finds its words */
    if(kind!=RingFenceNone)__atomic_store_n(&issued_,seq,__ATOMIC_RELEASE);
    *fence=kind==RingFenceNone?end:seq;
    return io_.more(io_.more_cookie);
}
/* A command buffer of Turnip's turns concurrent binning on and off again, and BR and BV meet each time. BV gets there while BR still works on
 * the command buffer before, and only while BV waits on the ring, not in an IB, does the SQE let BR leave (CP_THREAD_CONTROL in the BV half
 * of gen80000_sqe.fw). So they meet here first, outside the list of IBs, as between two submissions. */
size_t NativeAdrenoRing::between(uint32_t *words) const
{
    if(!switch_.anywhere)return 0;
    const uint32_t stop=A830_CP_SET_MARKER_IB1LIST_END,br=RingSyncThreads|RingThreadBr,both=RingThreadBoth,start=A830_CP_SET_MARKER_IB1LIST_START;
    size_t n=packet(words,0,RingSetMarker,&stop,1);
    if(n)n=packet(words,n,RingThreadControl,&br,1);
    if(n)n=packet(words,n,RingThreadControl,&both,1);
    return n?packet(words,n,RingSetMarker,&start,1):0;
}
IOReturn NativeAdrenoRing::begin()
{
    uint32_t words[2+NativeAdrenoRingSwitchWords+NativeAdrenoRingYieldWords],wptr;
    const uint32_t off=0;
    size_t n=packet(words,0,A8XX_PM4_CP_SET_PROTECTED_MODE,&off,1);
    if(n)n=switchWords(words,n);
    if(n)n=yield(words,n);
    return n?submitRaw(words,n,&wptr):poison();
}
IOReturn NativeAdrenoRing::rest()
{
    uint32_t words[2+NativeAdrenoRingYieldWords],wptr;
    const uint32_t both=RingThreadBoth;
    size_t n=packet(words,0,RingThreadControl,&both,1);
    if(n)n=yield(words,n);
    return n?submitRaw(words,n,&wptr):poison();
}
IOReturn NativeAdrenoRing::recover()
{
    if(!attached_)return kIOReturnNotReady;
    for(size_t i=0;i<ring_bytes_/4;++i)ring_[i]=0;
    if(io_.barrier(io_.cookie))return poison();
    __atomic_store_n(&fence_[A830_MEMPTRS_RPTR/4],0u,__ATOMIC_RELAXED);
    __atomic_store_n(&fence_[A830_MEMPTRS_BV_RPTR/4],0u,__ATOMIC_RELAXED);
    __atomic_store_n(&fence_[NativeAdrenoRingFenceBvOffset/4],issued_,__ATOMIC_RELAXED);
    __atomic_store_n(&fence_[A830_MEMPTRS_FENCE/4],issued_,__ATOMIC_RELEASE);
    next_=given_=0;reset_pending_=true;
    __atomic_store_n(&poisoned_,false,__ATOMIC_RELEASE);
    return kIOReturnSuccess;
}
