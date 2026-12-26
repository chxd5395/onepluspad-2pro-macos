/* SPDX-License-Identifier: MIT */
/* The device under test on a modelled machine: the CP runs one submission per step(), so a test decides when the GPU gets how far. It has one
 * set of ring registers and goes from ring to ring as the driver asks it to: from an application's also within the IBs, else only at a yield. */
#ifndef GPU_RIG_H
#define GPU_RIG_H
#include "GpuHost.h"
#include "A830HostSched.h"
#include "A830Regs.h"
#include "GpuDevice.h"
#include "GpuSurfaceCache.h"
#include "IOSurfaceModel.h"
#include "NativeAdrenoGpuContext.h"

inline int failures;
#define CHECK(x) do {if(!(x)) {std::printf("%s:%d: %s\n",__FILE__,__LINE__,#x);++failures;}} while(0)

bool GpuCpuPagesFit() {return true;}
IOReturn GpuCacheMaintain(void *,size_t,GpuCacheOperation) {return kIOReturnSuccess;}
IOReturn GpuCacheSetWriteCombined(const GpuSpan *,size_t,bool) {return kIOReturnSuccess;}

class Rig {
    enum : uint64_t {Cb=0x20000,Asid=1};
    enum : uint32_t {RingWords=GpuRingBytes/4};
    NativeAdrenoSmmuContext smmu_;
    GpuMemory memory_[GpuBufferCount];
    GpuRange ranges_[GpuBufferCount];
    NativeAdrenoGpuBuffer buffers_[GpuBufferCount]{};
    struct Free {void operator()(uint8_t *memory) const {std::free(memory);}};
    std::unique_ptr<uint8_t,Free> records_[GpuRings];
    std::map<uint64_t,uint64_t> tlb_;                  /* page -> physical */
    uint64_t root_=0;
    /* The CP: its registers, and what it knows of the ring it runs, or left. */
    struct Ring {uint32_t at=0,wptr=0;uint64_t save=0;bool inside=false;uint32_t opcode=0;uint64_t since=0,spent=0;};
    Ring rings_[GpuRings];
    unsigned loaded_=0;
    uint32_t cntl_=0,keepalive_=0,dropped_=0;
    uint64_t smmu_info_=0,restore_=0;
    ArmSmmu4KIo io_{};
    NativeAdrenoSmmuProgrammer programmer_{};

    static Rig *self(void *context) {return static_cast<Rig *>(context);}
    static int tlbiAsid(void *c,size_t at,uint32_t value) {if(at==Cb+0x610 && value==Asid)self(c)->tlb_.clear();return self(c)->asleep;}
    static int tlbiPage(void *c,size_t at,uint64_t value) {if(at==Cb+0x620)self(c)->tlb_.erase((value<<12)&((UINT64_C(1)<<49)-1));return self(c)->asleep;}
    static int tlbStatus(void *c,size_t,uint32_t *value) {*value=0;return self(c)->asleep;}
    static int barrier(void *) {return 0;}
    static int ringWrite(void *c,uint32_t reg,uint32_t value)
    {
        Rig *r=self(c);
        if(reg==A8XX_GMUCX_PWR_COL_PREEMPTION_KEEPALIVE) {r->keepalive_=value;return r->asleep;}
        if(r->drops) {--r->drops;r->dropped_=reg==A8XX_CP_RB_WPTR?A830_AHB_FENCE_STATUS_WRITEDROPPED0:A830_AHB_FENCE_STATUS_WRITEDROPPED1;return 0;}
        r->dropped_=0;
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
        while(next<GpuRings-1 && buffers_[GpuBufferRecord+next].iova!=restore_)++next;
        Ring &from=rings_[loaded_],&to=rings_[next];
        auto *left=reinterpret_cast<Record *>(records_[loaded_].get()),*taken=reinterpret_cast<Record *>(records_[next].get());
        CHECK(next!=loaded_ && from.save==buffers_[GpuBufferRecord+loaded_].iova && restore_==buffers_[GpuBufferRecord+next].iova);
        CHECK(left->magic==0xAE399D6E);
        left->rptr=from.at;left->wptr=from.wptr;lastByte(loaded_)=1;
        loaded_=next;to.since=0;
        CHECK(taken->magic==0xAE399D6E && taken->cntl==A830_CP_RB_CNTL_VALUE && taken->rbase==buffers_[GpuBufferRing+loaded_].iova &&
            taken->rptr_addr==buffers_[GpuBufferMemptrs+loaded_].iova && taken->bv_rptr_addr==taken->rptr_addr+8);
        CHECK(taken->rptr==to.at);
        to.wptr=taken->wptr;
        cntl_=0x340;++changes;
        device.completed();
    }
    static IOReturn acquire(void *c)
    {
        Rig *r=self(c);
        if(r->down)return kIOReturnNotResponding;
        r->asleep=false;++r->holders;
        return kIOReturnSuccess;
    }
    static void releasePower(void *c) {--self(c)->holders;}
    static bool look(void *task,uint32_t id,void **surface,IOMemoryDescriptor **memory,uint64_t *offset,uint64_t *bytes)
    {
        const auto found=surfaces().find(id);
        if(found==surfaces().end() || !found->second->visible.count(task))return false;
        IOSurface &s=*found->second;
        s.retain();
        *surface=static_cast<OSObject *>(&s);*memory=s.memory;*offset=s.offset;*bytes=s.bytes;
        return true;
    }
    /* Whoever locks the surface the moment it is marked must wait for the write it is marked for. */
    inline static void (*mark_)(void *watch);
    static void written(void *watch)
    {
        mark_(watch);
        GpuRun run{};
        CHECK(current()->device.waitSurface(watch,a830Now(),&run)==kIOReturnTimeout);
    }
    static IOMemoryMap *map(IOMemoryDescriptor *memory,void *,bool,uint64_t *address)
    {
        *address=reinterpret_cast<uint64_t>(memory->pages->bytes);
        return new IOMemoryMap(memory);
    }
public:
    enum : uint32_t {Continued=1u<<31};                /* in a tag: not the first IB of its command buffer */
    A830Rings rings;
    GpuSpace space;
    GpuDevice device;
    bool asleep=false,down=false,polled=false;
    int holders=0,ring_failures=0,pages_done=0;
    unsigned placed=0;                                 /* times the governor heard of work */
    std::function<void()> recovering;                  /* set: a recovery has the GPU, which still runs until this was called */
    uint64_t cp_ahead=0;                               /* the CP's always-on counter at 0 of the CPU's clock */
    uint64_t counter(uint64_t at) const {return at*12/625+cp_ahead;}   /* 19.2 MHz against this host's nanoseconds */
    uint32_t hang_at=0;                                /* the CP stops in a submission that runs an IB at this address */
    uint32_t pause_at=0;                               /* a step ends in this IB, and the next one goes on from there */
    std::map<uint32_t,uint64_t> lasts;                 /* ns on the CP that the IBs with these tags take; the steps end in them */
    bool slow_switch=false;                            /* no switch is done yet */
    unsigned drops=0,changes=0;                        /* writes that do not reach the GPU; switches done */
    std::vector<uint32_t> ran;                         /* the first dword of every IB, in the order the CP ran them */
    std::vector<uint64_t> faults;
    std::vector<std::string> lines;
    static std::map<uint32_t,std::unique_ptr<IOSurface>> &surfaces() {static std::map<uint32_t,std::unique_ptr<IOSurface>> all;return all;}
    static Rig *&current() {static Rig *rig;return rig;}

    explicit Rig(uint64_t budget=UINT64_C(1)<<30,uint64_t reserve=0)
    {
        current()=this;
        a830HostManualCalls(true);
        surfaces().clear();
        io_={this,0x40000,tlbStatus,nullptr,tlbiAsid,tlbiPage,barrier};
        programmer_={this,&io_,A830_SMMU_IDR0_S1TS|A830_SMMU_IDR0_SMS,0,A830_SMMU_IDR2_SM8750,
            [](void *,unsigned,const ArmSmmu4KStream *) {return kIOReturnSuccess;},
            [](void *c,unsigned,const ArmSmmu4KContextImage *image,uint64_t,NativeAdrenoSmmuProgramReport *report) {
                self(c)->root_=image->ttbr0&((UINT64_C(1)<<48)-1)&~UINT64_C(4095);report->context_offset=Cb;
                report->want=*image;return kIOReturnSuccess;},
            [](void *,unsigned,const ArmSmmu4KStream *) {return kIOReturnSuccess;},
            [](void *,unsigned,const ArmSmmu4KStream *,size_t) {return kIOReturnSuccess;},
            [](void *,unsigned,const ArmSmmu4KStream *,size_t) {return kIOReturnSuccess;},
            [](void *,unsigned) {return kIOReturnSuccess;}};
        uint64_t root=0;
        const ArmSmmu4KStream stream={0,0};
        CHECK(!space.prepare({39,36,UINT64_C(1)<<39,GpuPoolStart,UINT64_C(1)<<39},&root));
        CHECK(!smmu_.prepare(root,0,Asid,36,39) && !smmu_.program(&programmer_,&stream,1) && !smmu_.attach());
        CHECK(!space.attach(smmu_.binding()));
        struct Made {unsigned buffer;uint64_t iova,bytes;};
        std::vector<Made> made={{GpuBufferSmmuInfo,GpuSmmuInfoIova,Page},{GpuBufferPostamble,GpuPostambleIova,Page}};
        for(unsigned ring=0;ring<GpuRings;++ring) {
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
        restart();
        space.setPower({this,
            [](void *c) {if(self(c)->asleep || self(c)->recovering)return false;++self(c)->holders;return true;},
            releasePower,[](void *c) {
                if(self(c)->recovering)std::exchange(self(c)->recovering,nullptr)();
                return self(c)->asleep;
            }});
        GpuDeviceConfig config{};
        config.rings=&rings;config.space=&space;config.output_bits=36;config.render_reserve=reserve;
        config.info.budget_bytes=budget;config.info.max_bo_bytes=GpuMemoryMaxBytes;config.info.chip_id=0x44050001;
        config.services={this,acquire,releasePower,[](void *c) {return !self(c)->asleep;},[](void *c) {++self(c)->placed;},
            [](void *c) {return self(c)->polled;},[](void *c) {++self(c)->ring_failures;},
            [](const char *line) {current()->lines.push_back(line);},
            look,nullptr,nullptr,nullptr,map,[](IOMemoryMap *m) {delete m;},[](void *page) {std::free(page);++current()->pages_done;}};
        GpuSurfaceCachesStart(&device,this,&config.services);
        mark_=config.services.surface_written;config.services.surface_written=written;
        CHECK(!device.start(config));
    }

    ~Rig() {rings.stop();while(a830HostRunCalls(true)) {}}   /* no call comes later */

    /* ---- the machine */

    /* The physical address the GPU reaches at iova: from the TLB, else the walk; 0 for a fault. */
    uint64_t reach(uint64_t iova,bool write=false)
    {
        const uint64_t page=iova&~uint64_t(Page-1);
        if(const auto hit=tlb_.find(page);hit!=tlb_.end())return hit->second+iova%Page;
        uint64_t table=root_;
        for(unsigned level=1;level<=3;++level) {
            const uint8_t *cpu=ram.at(table);
            if(!cpu)return 0;
            uint64_t entry;
            std::memcpy(&entry,cpu+(iova>>(39-9*level)&511)*8,8);
            if((entry&3)!=3 || (level==3 && write && entry&0x80))return 0;
            table=entry&UINT64_C(0xfffffff000);
        }
        tlb_[page]=table;
        return table+iova%Page;
    }
    uint8_t *cpu(uint64_t iova,bool write=false) {const uint64_t p=reach(iova,write);return p?ram.at(p):nullptr;}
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
                uint32_t first=0;
                std::vector<uint64_t> missed;
                for(uint64_t end=address(0)+payload[2]*UINT64_C(4),p=address(0);p<end;p+=Page)
                    if(const uint8_t *ib=cpu(p)) {if(p==address(0))std::memcpy(&first,ib,4);} else missed.push_back(p);
                if(hang_at && first==hang_at) {r.inside=false;return false;}   /* a shader without an end */
                if(pause_at && first==pause_at) {pause_at=0;return false;}
                if(const auto it=lasts.find(first);it!=lasts.end()) {
                    const uint64_t t=a830Now();
                    r.spent+=r.since?t-r.since:0;r.since=t;
                    if(r.spent<it->second)return false;
                    r.since=r.spent=0;
                }
                CHECK(!(first&Continued) || r.opcode==opcode);   /* it goes on with the threads the one before left on */
                faults.insert(faults.end(),missed.begin(),missed.end());
                ran.push_back(first);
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
                const uint64_t count=counter(a830Now());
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
    /* The fence interrupt, its thread and the calls it kicks. */
    void interrupt() {device.completed();device.retired();settle();}
    void settle() {while(a830HostRunCalls(false)) {}}
    void run() {for(settle();step();)interrupt();}
    /* Until the rings are empty, whatever the jobs take, or so many ns went by. */
    void work(uint64_t ns=UINT64_C(20000000000))
    {
        for(const uint64_t end=a830Now()+ns;onRing() && a830Now()<end;)if(step())interrupt();else settle();
    }
    /* The CP starts, and gets ready to be asked to switch. */
    void restart()
    {
        for(Ring &r:rings_)r={};
        loaded_=0;cntl_=0;
        tlb_.clear();
        rings.restart();
        CHECK(!rings[A830Rings::Desktop].begin() && !step());
    }
    uint32_t recover(bool blame)
    {
        uint32_t replayed=0;
        device.halt(true);
        rings.wipe();
        device.rewind(blame,&replayed);
        restart();
        CHECK(!keepalive_);
        for(unsigned ring=0;ring<GpuRings;++ring)CHECK(!lastByte(ring));
        device.halt(false);
        device.retired();
        settle();
        return replayed;
    }
    uint32_t onRing(unsigned ring) {return rings[ring].lastSubmitted()-rings[ring].completed();}
    uint32_t onRing() {uint32_t all=0;for(unsigned ring=0;ring<GpuRings;++ring)all+=onRing(ring);return all;}

    /* ---- the system */

    static IOSurface *surface(uint32_t id,uint64_t bytes,std::set<void *> visible,uint64_t offset=0)
    {
        auto pages=std::make_shared<Pages>((offset+bytes+Page-1)/Page*Page);
        auto &made=surfaces()[id];
        made=std::make_unique<IOSurface>(new IOMemoryDescriptor(std::move(pages),kIODirectionInOut),offset,bytes,std::move(visible));
        return made.get();
    }
};

/* A program: its task, its connection and the calls it makes. */
struct Client {
    Rig &rig;
    Task task;
    GpuPage *page;
    GpuConnection *c;
    explicit Client(Rig &r,const char *name="test",bool render_server=false,int pid=100):rig(r)
    {
        page=static_cast<GpuPage *>(std::aligned_alloc(GpuPageBytes,GpuPageBytes));
        std::memset(static_cast<void *>(page),0,GpuPageBytes);
        c=rig.device.open(page,page,pid,name,render_server);
    }
    ~Client() {quit();}
    /* The program exits. */
    void quit()
    {
        if(!c)return;
        rig.device.close(c);
        rig.device.forget(c);
        c=nullptr;
        rig.settle();
    }
    IOReturn create(GpuBoCreated *out,GpuBoCreate request) {return rig.device.createBo(c,&task,request,out);}
    GpuBoCreated bo(uint64_t bytes=Page,uint32_t flags=GpuBoCached)
    {
        GpuBoCreated out{};
        CHECK(!create(&out,{0,bytes,GpuBoNew,flags}));
        return out;
    }
    GpuBoCreated import(uint32_t id)
    {
        GpuBoCreated out{};
        CHECK(!create(&out,{id,0,GpuBoSurface,0}));
        return out;
    }
    /* An IB whose first dword is tag. */
    GpuIb ib(uint32_t tag)
    {
        const GpuBoCreated b=bo();
        *reinterpret_cast<uint32_t *>(b.cpu)=tag;
        return {b.iova,16,tag&Rig::Continued?0:uint32_t(GpuIbBegins)};
    }
    GpuQueueCreated queue() {GpuQueueCreated q{};CHECK(!rig.device.createQueue(c,&q));return q;}
    GpuEventCreated event(uint64_t initial=0,GpuTimeline *shared=nullptr)
    {
        GpuEventCreated e{};
        CHECK(!rig.device.createEvent(c,shared,initial,&e));
        return e;
    }
    struct Job {
        std::vector<GpuIb> ibs;
        std::vector<GpuSurfaceUse> surfaces={};
        std::vector<GpuPoint> waits={},signals={};
    };
    IOReturn submit(uint64_t queue,const Job &job,uint64_t *value)
    {
        const GpuSubmit head={queue,uint16_t(job.ibs.size()),uint16_t(job.surfaces.size()),uint16_t(job.waits.size()),uint16_t(job.signals.size())};
        std::vector<uint8_t> bytes(sizeof head);
        std::memcpy(bytes.data(),&head,sizeof head);
        const auto add=[&](const auto &array) {
            const auto *from=reinterpret_cast<const uint8_t *>(array.data());
            bytes.insert(bytes.end(),from,from+array.size()*sizeof array[0]);
        };
        add(job.ibs);add(job.surfaces);add(job.waits);add(job.signals);
        return rig.device.submit(c,bytes.data(),bytes.size(),value);
    }
    uint64_t submit(uint64_t queue,const Job &job) {uint64_t value=0;CHECK(!submit(queue,job,&value));return value;}
    IOReturn wait(std::vector<GpuPoint> points,uint64_t deadline,uint32_t flags=0)
    {
        const GpuWait head={deadline,uint32_t(points.size()),flags};
        std::vector<uint8_t> bytes(sizeof head+points.size()*sizeof(GpuPoint));
        std::memcpy(bytes.data(),&head,sizeof head);
        if(!points.empty())std::memcpy(bytes.data()+sizeof head,points.data(),points.size()*sizeof(GpuPoint));
        return rig.device.wait(c,bytes.data(),bytes.size());
    }
    uint64_t slot(uint32_t n) const {return page->slots[n];}
};
#endif
