/* SPDX-License-Identifier: MIT */
/* The Adreno 830 as the kernel core's tests need it (TurnipMetal's tests/kernel/GpuModel.h): its CP has one set of ring registers and goes from
 * ring to ring as the driver asks it to: from an application's also within the IBs, else only at a yield. */
#ifndef GPU_MACHINE_H
#define GPU_MACHINE_H
#include "GpuModel.h"
#include "A830Regs.h"
#include "A830Rings.h"
#include "NativeAdrenoGpuContext.h"

class Machine : public GpuModel {
    enum : uint64_t {Cb=0x20000,Asid=1};
    enum : uint32_t {RingWords=GpuRingBytes/4};
    NativeAdrenoSmmuContext smmu_;
    GpuMemory memory_[GpuBufferCount];
    GpuRange ranges_[GpuBufferCount];
    NativeAdrenoGpuBuffer buffers_[GpuBufferCount]{};
    struct Free {void operator()(uint8_t *memory) const {std::free(memory);}};
    std::unique_ptr<uint8_t,Free> records_[GpuRings::Count];
    /* The CP: its registers, and what it knows of the ring it runs, or left. */
    struct Ring {uint32_t at=0,wptr=0;uint64_t save=0;bool inside=false;uint32_t opcode=0;Progress progress;};
    Ring rings_[GpuRings::Count];
    unsigned loaded_=0;
    uint32_t cntl_=0,keepalive_=0,dropped_=0;
    bool collapsed_=false;                             /* IFPC */
    uint64_t smmu_info_=0,restore_=0;
    ArmSmmu4KIo io_{};
    NativeAdrenoSmmuProgrammer programmer_{};

    static Machine *self(void *context) {return static_cast<Machine *>(context);}
    static int tlbiAsid(void *c,size_t at,uint32_t value) {if(at==Cb+0x610 && value==Asid)self(c)->tlb_.clear();return self(c)->asleep;}
    static int tlbiPage(void *c,size_t at,uint64_t value) {if(at==Cb+0x620)self(c)->flushPage((value<<12)&((UINT64_C(1)<<49)-1));return self(c)->asleep;}
    static int tlbStatus(void *c,size_t,uint32_t *value) {*value=0;return self(c)->asleep;}
    static int barrier(void *) {return 0;}
    static int ringWrite(void *c,uint32_t reg,uint32_t value)
    {
        Machine *r=self(c);
        if(reg==A8XX_GMUCX_PWR_COL_PREEMPTION_KEEPALIVE) {r->keepalive_=value;return r->asleep;}
        if(r->collapsed_ && !r->drops)r->drops=1;      /* what wakes GX is lost */
        if(r->drops) {--r->drops;r->collapsed_=false;r->dropped_=reg==A8XX_CP_RB_WPTR?A830_AHB_FENCE_STATUS_WRITEDROPPED0:A830_AHB_FENCE_STATUS_WRITEDROPPED1;return 0;}
        r->dropped_=0;
        r->collapsed_=false;
        const auto half=[&](uint64_t &to,bool high) {to=high?uint32_t(to)|uint64_t(value)<<32:to>>32<<32|value;};
        if(reg==A8XX_CP_RB_WPTR) {
            CHECK(!r->leaving() && !r->keepalive_ && value==r->rings[r->loaded_].writeIndex());
            r->rings_[r->loaded_].wptr=value;
        }
        if(reg-A8XX_CP_CONTEXT_SWITCH_SMMU_INFO<2)half(r->smmu_info_,reg!=A8XX_CP_CONTEXT_SWITCH_SMMU_INFO);
        if(reg-A8XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR<2)half(r->restore_,reg!=A8XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR);
        if(reg==A8XX_CP_CONTEXT_SWITCH_CNTL) {
            CHECK(!r->leaving() && value==0x341 && r->keepalive_ && r->smmu_info_==GpuSmmuInfoIova);
            r->cntl_=value;
        }
        return r->asleep;
    }
    static int ringRead(void *c,uint32_t reg,uint32_t *value) {*value=reg==A8XX_CP_CONTEXT_SWITCH_CNTL?self(c)->cntl_:0;return self(c)->asleep;}
    static int fenceStatus(void *c,int,uint32_t *status) {*status=self(c)->dropped_;return 0;}
    /* The head of a record as the CP has it: a6xx_gpu.h, struct a6xx_preempt_record. */
    struct Record {uint32_t magic,info,error,data,cntl,rptr,wptr,pad;uint64_t rptr_addr,rbase,counter,bv_rptr_addr;};
    uint32_t *memptrs(unsigned ring) {return static_cast<uint32_t *>(memory_[GpuBufferMemptrs+ring].mapping());}
    uint8_t &lastByte(unsigned ring) {return records_[ring].get()[A830_PREEMPT_RECORD_BYTES-1];}
    /* Within the IBs BR leaves only while BV waits for it on the ring; BV may be ahead, and wait in the IB that begins the next command buffer. */
    bool mayLeave(const Ring &r,const uint32_t *words)
    {
        if(r.at==r.wptr || !r.inside)return r.at==r.wptr;
        for(uint32_t at=r.at;;) {
            at=(at+1+(words[at]>>28==4?words[at]&0x7f:words[at]&0x3fff))%RingWords;
            const uint32_t opcode=words[at]>>28==7?words[at]>>16&0x7f:0;
            if(at==r.wptr || opcode==A8XX_PM4_CP_THREAD_CONTROL)return true;
            uint32_t tag=0;
            if(opcode==A8XX_PM4_CP_INDIRECT_BUFFER)
                std::memcpy(&tag,cpu(words[(at+1)%RingWords]|uint64_t(words[(at+2)%RingWords])<<32),4);
            if(opcode==A8XX_PM4_CP_INDIRECT_BUFFER && !(tag&Continued))return false;
        }
    }
    bool leaving() const {return cntl_&0x11;}
    /* The ring asked for takes the other's place, and says so. */
    void change()
    {
        unsigned next=0;
        while(next<GpuRings::Count-1 && buffers_[GpuBufferRecord+next].iova!=restore_)++next;
        Ring &from=rings_[loaded_],&to=rings_[next];
        auto *left=reinterpret_cast<Record *>(records_[loaded_].get()),*taken=reinterpret_cast<Record *>(records_[next].get());
        CHECK(next!=loaded_ && from.save==buffers_[GpuBufferRecord+loaded_].iova && restore_==buffers_[GpuBufferRecord+next].iova);
        CHECK(left->magic==0xAE399D6E);
        left->rptr=from.at;left->wptr=from.wptr;lastByte(loaded_)=1;
        loaded_=next;to.progress.since=0;
        CHECK(taken->magic==0xAE399D6E && taken->cntl==A830_CP_RB_CNTL_VALUE && taken->rbase==buffers_[GpuBufferRing+loaded_].iova &&
            taken->rptr_addr==buffers_[GpuBufferMemptrs+loaded_].iova && taken->bv_rptr_addr==taken->rptr_addr+8);
        CHECK(taken->rptr==to.at);
        to.wptr=taken->wptr;
        cntl_=0x340;++changes;
        device.completed();
    }
public:
    A830Rings rings;
    bool slow_switch=false;                            /* no switch is done yet */
    unsigned drops=0,changes=0;                        /* writes that do not reach the GPU; switches done */

    Machine()
    {
        io_={this,0x40000,tlbStatus,nullptr,tlbiAsid,tlbiPage,barrier};
        programmer_={this,&io_,A830_SMMU_IDR0_S1TS|A830_SMMU_IDR0_SMS,0,A830_SMMU_IDR2_SM8750,
            [](void *,unsigned,const ArmSmmu4KStream *) {return kIOReturnSuccess;},
            [](void *c,unsigned,const ArmSmmu4KContextImage *image,uint64_t,NativeAdrenoSmmuProgramReport *report) {
                self(c)->root_=image->ttbr0&((UINT64_C(1)<<48)-1)&~UINT64_C(4095);report->context_offset=Cb;
                report->want=*image;return kIOReturnSuccess;},
            [](void *,unsigned,const ArmSmmu4KStream *) {return kIOReturnSuccess;},
            [](void *,unsigned,const ArmSmmu4KStream *,size_t) {return kIOReturnSuccess;},
            [](void *,unsigned,const ArmSmmu4KStream *,size_t) {return kIOReturnSuccess;},
            [](void *,unsigned) {return kIOReturnSuccess;},
            [](void *c,unsigned,uint64_t physical) {return self(c)->discard(physical);}};
        uint64_t root=0;
        const ArmSmmu4KStream stream={0,0};
        CHECK(!space.prepare({39,36,UINT64_C(1)<<39,GpuPoolStart,UINT64_C(1)<<39},&root));
        CHECK(!smmu_.prepare(root,0,Asid,36,39) && !smmu_.program(&programmer_,&stream,1) && !smmu_.attach());
        CHECK(!smmu_.walk(space));
        struct Made {unsigned buffer;uint64_t iova,bytes;};
        std::vector<Made> made={{GpuBufferSmmuInfo,GpuSmmuInfoIova,Page},{GpuBufferPostamble,GpuPostambleIova,Page}};
        for(unsigned ring=0;ring<GpuRings::Count;++ring) {
            made.push_back({GpuBufferRing+ring,GpuRingIova+ring*GpuRingBytes,GpuRingBytes});
            made.push_back({GpuBufferMemptrs+ring,GpuMemptrsIova+ring*Page,Page});
            records_[ring].reset(static_cast<uint8_t *>(std::calloc(1,A830_PREEMPT_RECORD_BYTES)));
            buffers_[GpuBufferRecord+ring]={0,A830_PREEMPT_RECORD_BYTES,GpuRecordIova+ring*GpuRecordStride,records_[ring].get()};
        }
        for(const auto &m:made) {
            CHECK(!memory_[m.buffer].allocate(m.bytes,36,true) && !space.reserveAt(&ranges_[m.buffer],m.iova,m.bytes) &&
                !space.map(&ranges_[m.buffer],memory_[m.buffer],{ArmSmmu4KRead|ArmSmmu4KWrite|ArmSmmu4KPrivileged,false}));
            buffers_[m.buffer]={0,m.bytes,m.iova,memory_[m.buffer].mapping()};
        }
        const NativeAdrenoRingIo io={this,ringWrite,ringRead,barrier,this,fenceStatus,nullptr,nullptr,nullptr};
        CHECK(!rings.attach(io,buffers_,smmu_.programReport()->want.ttbr0));
        const auto *info=static_cast<const uint32_t *>(memory_[GpuBufferSmmuInfo].mapping());
        CHECK(info[0]==0x241350D5 && (info[2]|uint64_t(info[3])<<32)==(root_|uint64_t(Asid)<<48));
        smmu_.setPower({this,
            [](void *c) {if(self(c)->asleep || self(c)->recovering)return false;++self(c)->holders;return true;},
            [](void *c) {--self(c)->holders;},[](void *c) {
                if(self(c)->recovering)std::exchange(self(c)->recovering,nullptr)();
                return self(c)->asleep;
            }});
    }
    /* The GMU takes GX between two jobs; the next write to the CP brings it back. */
    void collapse() {collapsed_=true;}
    uint32_t onRing(unsigned ring) {return rings[ring].lastSubmitted()-rings[ring].completed();}
    /* The CP runs the next submission up to its fence; false when there is none, or it stopped before that. */
    bool step()
    {
        for(;;) {
            Ring &r=rings_[loaded_];
            uint32_t *const shadow=memptrs(loaded_);
            const auto *words=static_cast<const uint32_t *>(memory_[GpuBufferRing+loaded_].mapping());
            __atomic_store_n(&shadow[0],r.at,__ATOMIC_RELEASE);
            if(leaving() && mayLeave(r,words)) {
                cntl_=0x350;                           /* it takes the request and saves */
                if(slow_switch)return false;
                change();
                continue;
            }
            if(r.at==r.wptr)return false;
            uint32_t at=r.at;
            const auto next=[&] {const uint32_t w=words[at];at=(at+1)%RingWords;return w;};
            const uint32_t header=next(),opcode=header>>16&0x7f;
            if(header>>28==4) {for(uint32_t n=header&0x7f;n;--n)next();r.at=at;continue;}
            uint32_t payload[12]={},n=header&0x3fff;
            for(uint32_t i=0;i<n;++i) {const uint32_t w=next();if(i<12)payload[i]=w;}
            const auto address=[&](unsigned i) {return payload[i]|uint64_t(payload[i+1])<<32;};
            if(opcode==A8XX_PM4_CP_INDIRECT_BUFFER) {
                const size_t before=ran.size();
                const Ran end=runIb(address(0),payload[2],r.progress);
                if(end==Ran::Hung)r.inside=false;
                if(end!=Ran::All)return false;
                CHECK(!(ran[before]&Continued) || r.opcode==opcode);   /* it goes on with the threads the one before left on */
            }
            r.at=at;r.opcode=opcode;
            if(opcode==A8XX_PM4_CP_RESET_CONTEXT_STATE)r.save=0;
            if(opcode==A8XX_PM4_CP_SET_PSEUDO_REG) {
                CHECK(n==12 && payload[3]==1);
                r.save=address(4);
            }
            if(opcode==A8XX_PM4_CP_SET_AMBLE)CHECK(address(0)==GpuPostambleIova && payload[2]==(11|3u<<20));
            if(opcode==A8XX_PM4_CP_SET_MARKER && (payload[0]==0xd || payload[0]==0xe)) {
                CHECK(loaded_!=A830Rings::Desktop);
                r.inside=payload[0]==0xd;
            }
            if(opcode==A8XX_PM4_CP_CONTEXT_SWITCH_YIELD && leaving() && !slow_switch)change();
            if(opcode==A8XX_PM4_CP_REG_TO_MEM) {
                CHECK(payload[0]==(A8XX_CP_ALWAYS_ON_COUNTER|2u<<18|1u<<30));
                const uint64_t count=counter(GpuNow());
                std::memcpy(cpu(address(1),true),&count,8);
            }
            if(opcode==A8XX_PM4_CP_EVENT_WRITE7 && payload[0]&A8XX_CP_EVENT_WRITE7_IRQ) {
                CHECK(address(1)==buffers_[GpuBufferMemptrs+loaded_].iova+A830_MEMPTRS_FENCE);
                __atomic_store_n(&shadow[0],at,__ATOMIC_RELEASE);
                __atomic_store_n(&shadow[1],payload[3],__ATOMIC_RELEASE);
                return true;
            }
        }
    }
    /* The CP starts, and gets ready to be asked to switch. */
    void restart()
    {
        for(Ring &r:rings_)r={};
        loaded_=0;cntl_=0;collapsed_=false;
        tlb_.clear();
        rings.restart();
        CHECK(!rings[A830Rings::Desktop].begin() && !step() && !keepalive_);
    }
    void wipe()
    {
        rings.wipe();
        for(unsigned ring=0;ring<GpuRings::Count;++ring)CHECK(!lastByte(ring));
    }
};
#endif
