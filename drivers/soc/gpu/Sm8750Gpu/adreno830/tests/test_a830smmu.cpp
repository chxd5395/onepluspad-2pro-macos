/* SPDX-License-Identifier: MIT */
/* A830Smmu over the model of the hypervisor-emulated SM8750 GPU SMMU (A830SmmuModel.h): ARCHITECTURE 4.5, 4.6, 4.12.
 * host-test: A830Smmu.cpp */
#include "XnuMemoryFixture.h"
#include "A830SmmuModel.h"
#include "A830Regs.h"
#include <cstdio>
#include <cstring>
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)

static A830SmmuModel model;
static unsigned cases;

/* What a programmed bank reads back: ASIDPNE is not kept, CB0's TCR carries its upper guard. */
static constexpr uint32_t kSctlrRead=0x167,kMair0=0xFF44;
static uint32_t tcrOf(unsigned cb) {return cb==0?0xB5A03520u:0x80803520u;}

/* Every store the model receives through the recording I/O, in order. */
struct Store {
    uint32_t offset;uint64_t value;unsigned bits;
    bool operator==(const Store &o) const {return offset==o.offset && value==o.value && bits==o.bits;}
};
static std::vector<Store> stores;
struct Recorder {
    static int write32(void *c,size_t at,uint32_t v) {stores.push_back({uint32_t(at),v,32});return A830SmmuModel::write32(c,at,v);}
    static int write64(void *c,size_t at,uint64_t v) {stores.push_back({uint32_t(at),v,64});return A830SmmuModel::write64(c,at,v);}
};
static ArmSmmu4KIo recording;
/* The board configuration over the model just booted, its stores recorded. */
static A830SmmuConfig recordedConfig(A830SmmuHostPlatform &host,Adreno830Status *status,bool irqs=true)
{
    recording=model.io;recording.write32=Recorder::write32;recording.write64=Recorder::write64;
    stores.clear();
    A830SmmuConfig config=A830SmmuBoardConfig(model,host,status,irqs);
    config.io=&recording;
    return config;
}
static void fault(void *cookie,const A830SmmuFault &f)
{
    auto *seen=static_cast<std::vector<A830SmmuFault> *>(cookie);
    seen->push_back(f);
}

/* Survey: the IDs of the SoC, the preferred slots, the boot values recorded; refusals for CLIENTPD, a SID already routed, a
 * route translating to CB0/CB2, IDs without 4K pages; a moved slot. Nothing is written. */
static void surveyCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    {
        model.boot(7,0x2,true);
        A830Smmu smmu;
        CHECK(smmu.survey(nullptr)==kIOReturnNotReady);
        CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnBusy);
        A830SmmuSurvey s{};
        CHECK(smmu.survey(&s)==kIOReturnSuccess && !model.writes);
        CHECK(s.idr0==0x4C017E18 && s.idr1==0x40000015 && s.idr2==0x5511 && s.scr0==0x002E0406);
        CHECK(s.smrs==24 && s.banks==21 && s.global_pages==32 && s.output_bits==36);
        CHECK(s.slot_gpu==0 && s.slot_lpac==3 && s.slot_gmu==1);
        CHECK(s.s2cr[5]==0x03000018 && !s.smr[5] && s.sgfsr==2 && (s.sacr&(1u<<26)));
        CHECK((s.warnings&A830SmmuWarnCacheLock) && (s.warnings&A830SmmuWarnGlobalFault) && (s.warnings&A830SmmuWarnBankEnabled));
        CHECK(!(s.warnings&A830SmmuWarnUsfcfg) && !(s.warnings&A830SmmuWarnSlotMoved));
        CHECK((s.cb_sctlr[0]&0x41)==0x41 && (s.cb_fsr[2]&0xA));   /* random boot values, recorded */
        CHECK(status.sticky[0]==2);
        smmu.fillStatus(&status);
        CHECK(status.aux[0]==(0x4C017E18ull|uint64_t(0x40000015)<<32) && status.aux[1]==(0x5511ull|uint64_t(0x002E0406)<<32));
        CHECK(status.smmu_slots==(0|3u<<8|1u<<16) && ((status.aux[3]>>32)&0xFFFFFF)==status.smmu_slots &&
              uint32_t(status.aux[3])==0x03000018);
        /* The aperture outcome rides in bits 56-58 (M14 P0): recorded, not run yet. */
        CHECK((status.aux[3]>>A830StatusApertureShift)==4 && status.aux[3]==(0x03000018ull|uint64_t(status.smmu_slots)<<32|A830StatusAperture(0)));
        ++cases;
    }
    {
        model.boot(8);model.at(0x00)|=1;   /* CLIENTPD: every stream would bypass */
        A830Smmu smmu;CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(smmu.survey(nullptr)==kIOReturnUnsupported && !model.writes);
        CHECK(smmu.failure().step==A830SmmuStepScr0 && smmu.failure().reason==A830ReasonUnexpectedState);
        CHECK(smmu.failure().reg==0x3DA0000 && smmu.failure().value==0x002E0407);
        CHECK(!smmu.programmer());
        ++cases;
    }
    {
        model.boot(9);model.at(0x800+4*7)=0x80000000|0x10005;   /* slot 7: SID 5 with mask 1 covers SID 5 */
        A830Smmu smmu;CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(smmu.survey(nullptr)==kIOReturnBusy && smmu.failure().step==A830SmmuStepSlots);
        CHECK(smmu.failure().reason==A830ReasonSmmuRoute && smmu.failure().reg==0x3DA0800+4*7 && smmu.failure().expect==5);
        ++cases;
    }
    {
        model.boot(10);model.at(0x800+4*9)=0x80000000|0x40;model.at(0xC00+4*9)=0x00000302;   /* someone translates to CB2 */
        A830Smmu smmu;CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(smmu.survey(nullptr)==kIOReturnBusy && smmu.failure().reason==A830ReasonSmmuRoute);
        CHECK(smmu.failure().reg==0x3DA0C00+4*9 && smmu.failure().value==0x302);
        ++cases;
    }
    {
        model.boot(11);model.at(0x24)|=1u<<31;   /* 64 KiB pages */
        A830Smmu smmu;CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(smmu.survey(nullptr)==kIOReturnUnsupported && smmu.failure().step==A830SmmuStepIds);
        model.boot(11);model.at(0x28)&=~(1u<<12);   /* no 4K granule */
        A830Smmu other;CHECK(other.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(other.survey(nullptr)==kIOReturnUnsupported && other.failure().reg==0x3DA0028);
        ++cases;
    }
    {
        /* Preferred GPU slot 0 and LPAC slot 3 hold unrelated streams: the lowest invalid slots, never 2. */
        model.boot(12);model.at(0x800)=0x80000000|0x200;model.at(0x800+12)=0x80000000|0x201;model.at(0xC00)=0x10000;
        A830Smmu smmu;CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        A830SmmuSurvey s{};CHECK(smmu.survey(&s)==kIOReturnSuccess);
        CHECK(s.slot_gpu==4 && s.slot_lpac==5 && s.slot_gmu==1 && (s.warnings&A830SmmuWarnSlotMoved));
        CHECK(smmu.gpuStream().slot==4 && smmu.lpacStream().slot==5 && smmu.lpacStream().sid==1 && smmu.gmuStream().cb==2);
        ++cases;
    }
}

/* Global steps 3 and 4: sACR's CACHE_LOCK cleared; an sGFSR write-back the hypervisor drops is recorded and never fails. Bank
 * reset: SCTLR 0, FSR cleared. The 710/712 handlers only after it; a bank not yet enabled has its random FSR cleared without a
 * fault being counted. */
static void globalAndResetCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(21,0x2,true);
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess && smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.releaseCacheLock()==kIOReturnSuccess && !(model.at(0x10)&(1u<<26)));
    CHECK(smmu.clearGlobalFault()==kIOReturnSuccess && model.at(0x48)==2 && status.sticky[0]==2);   /* write-back ignored */
    model.sgfsr_write_ignored=false;
    CHECK(smmu.clearGlobalFault()==kIOReturnSuccess && model.at(0x48)==0);
    /* The interrupts need the resets first. */
    CHECK(smmu.attachIrqs()==0 && host.lines.empty() && (status.irq_off&(A830SmmuIrqOffGpu|A830SmmuIrqOffGmu)));
    CHECK(smmu.resetBank(2)==kIOReturnSuccess && smmu.resetBank(0)==kIOReturnSuccess);
    CHECK(model.at(A830SmmuModel::cb(0))==0 && model.at(A830SmmuModel::cb(2))==0);
    CHECK(!(model.at(A830SmmuModel::cb(0)+0x58)&0xC00001FE) && !(model.at(A830SmmuModel::cb(2)+0x58)&0xC00001FE));
    CHECK(smmu.attachIrqs()==2 && host.lines.size()==2 && host.lines[0].intid==710 && host.lines[1].intid==712);
    CHECK(!(status.irq_off&(A830SmmuIrqOffGpu|A830SmmuIrqOffGmu)));
    CHECK(smmu.attachIrqs()==2 && host.lines.size()==2);   /* never attached twice */
    model.fault(0,0x2,0x1234000,0);
    CHECK(host.fire(710)==1 && !(model.at(A830SmmuModel::cb(0)+0x58)&0xC00001FE));
    CHECK(!status.smmu_faults && !host.notifies && smmu.drainFaults(nullptr,nullptr)==0);
    /* A reset bank whose SCTLR does not read 0 stops S3. */
    model.boot(22);
    A830Smmu stuck;
    CHECK(stuck.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess && stuck.survey(nullptr)==kIOReturnSuccess);
    CHECK(stuck.resetBank(30)==kIOReturnBadArgument);
    ++cases;
}

/* A fault of the enabled GPU bank through 710: the ring's fences read first, the record drained once in order, the log line; the
 * aperture outcome; a route or a table root changed behind the driver; a failed start's release of everything. */
static void faultAndReleaseCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    host.fenced=true;host.ring=2;host.completed=7;host.issued=9;
    model.boot(31);
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==0 && smmu.survey(nullptr)==0);
    CHECK(smmu.resetBank(2)==0 && smmu.resetBank(0)==0 && smmu.attachIrqs()==2);
    ArmSmmu4KContextImage gmuImage{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(3)<<48|0x9A100000,uint64_t(3)<<48};
    ArmSmmu4KContextImage gpuImage{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(1)<<48|0x9A200000,uint64_t(1)<<48};
    A830SmmuReadback rb;
    CHECK(smmu.claimStream(smmu.gmuStream())==0 && smmu.programContext(2,gmuImage,0x303,0,&rb)==0);
    CHECK(smmu.routeStream(smmu.gmuStream())==0);
    CHECK(smmu.claimStream(smmu.gpuStream())==0 && smmu.programContext(0,gpuImage,0x303,uint64_t(1)<<48|0x9A300000,&rb)==0);
    CHECK(smmu.routeStream(smmu.gpuStream())==0);
    uint32_t route=0;
    CHECK(smmu.lpacRouted(&route)!=0 && smmu.attachLpac(3,1,0)==0 && smmu.lpacRouted(&route)==0 && route==0x300);
    CHECK(smmu.apertureState(nullptr)==0 && smmu.grantAperture(0)==0 && smmu.apertureState(nullptr)==1);
    smmu.fillStatus(&status);
    CHECK((status.aux[3]>>A830StatusApertureShift)==(A830StatusAperture(1)>>A830StatusApertureShift));

    model.fault(0,0x2,0x123456000,1);
    CHECK(host.fire(710)==1 && status.smmu_faults==1 && host.notifies==1);
    host.ring=0;host.completed=host.issued=0;   /* another ring by the time the worker drains */
    std::vector<A830SmmuFault> seen;
    CHECK(smmu.drainFaults(fault,&seen)==1 && seen.size()==1 && smmu.drainFaults(fault,&seen)==0);
    CHECK(seen[0].far==0x123456000 && (seen[0].fsr&2) && seen[0].cb==0 && seen[0].sid==1 && !seen[0].polled);
    CHECK(seen[0].sampled && seen[0].completed==7 && seen[0].issued==9);
    char line[A830SmmuFaultLineBytes];
    A830SmmuFaultLine(line,seen[0]);
    CHECK(std::strstr(line," ring 0x2 completed 0x7 issued 0x9"));

    model.fault(0,0x2,0x1000,0);
    CHECK(host.fire(710)==1 && smmu.drainFaults(fault,&seen)==1);
    A830SmmuFaultLine(line,seen.back());
    CHECK(std::strstr(line," ring 0x0 completed 0x0 issued 0x0"));
    host.attached=false;
    model.fault(0,0x2,0x1000,0);
    CHECK(host.fire(710)==1 && smmu.drainFaults(fault,&seen)==1);
    A830SmmuFaultLine(line,seen.back());
    CHECK(!seen.back().sampled && !std::strstr(line," ring"));
    host.attached=true;
    model.fault(2,0x2,0x1000,5);
    CHECK(host.fire(712)==1 && smmu.drainFaults(fault,&seen)==1 && host.fence_reads==3);
    CHECK(!seen.back().sampled);

    A830SmmuFaultLine(line,{UINT64_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT16_MAX,255,0,1,255,UINT32_MAX,UINT32_MAX});
    CHECK(!std::strcmp(line,"gpu fault cb255 far 0xffffffffffffffff fsr 0xffffffff syn 0xffffffff 0xffffffff sid 0xffff"
        " ring 0xff completed 0xffffffff issued 0xffffffff"));
    A830SmmuFaultLine(line,{0x123456000,0x40000402,0x11,0,1,0,0,0,0,0,0});
    CHECK(!std::strcmp(line,"gpu fault cb0 far 0x123456000 fsr 0x40000402 syn 0x11 0x0 sid 0x1"));

    /* The VM's transactions clear EPD1: still the same context. */
    const uint32_t cb0=A830SmmuModel::cb(0);
    model.at(cb0+0x30)&=~A830_SMMU_TCR_EPD1;
    CHECK(smmu.verifyRoutes(0)==0 && smmu.verifyRoutes(2)==0);
    model.at(cb0+0x20)^=0x1000;
    CHECK(smmu.verifyRoutes(0)!=0 && smmu.verifyRoutes(2)==0);
    model.at(cb0+0x20)^=0x1000;
    CHECK(smmu.verifyRoutes(0)==0);
    CHECK(smmu.releaseAll()==0 && !model.at(cb0) && !model.at(A830SmmuModel::cb(2)));
    for(unsigned slot:{0u,1u,3u})CHECK(model.at(0xC00+4*slot)==0x20300);
    CHECK(smmu.verifyRoutes(0)!=0);
    ++cases;
}

/* ARCHITECTURE 4.12.1 storm guard: 64 handlings without progress mask CFIE and the SPI and the bank is polled; restoreIrqs turns
 * them back on. A bank whose interrupt is not wired is polled from the start. */
static void stormAndPollCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(41);
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess && smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.resetBank(2)==kIOReturnSuccess && smmu.resetBank(0)==kIOReturnSuccess);
    CHECK(smmu.attachIrqs()==2u && host.lines.size()==2u);
    CHECK(smmu.claimStream({0,0,0})==kIOReturnSuccess);
    ArmSmmu4KContextImage image{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(1)<<48|0x9A000000,uint64_t(1)<<48};
    A830SmmuReadback rb;
    CHECK(smmu.programContext(0,image,0x303,0,&rb)==kIOReturnSuccess && !rb.mismatch && rb.sctlr==kSctlrRead && rb.tcr2==0x38071);
    CHECK(smmu.routeStream({0,0,0})==kIOReturnSuccess);
    model.fault(0,0x2,0x1000,0);
    CHECK(host.fire(710)==1);
    std::vector<A830SmmuFault> seen;
    CHECK(smmu.drainFaults(fault,&seen)==1 && !seen.back().sampled);
    /* A level line nobody clears (the status stays the same fault): 64 times and it is off. */
    CHECK(host.fire(710,63)==63 && !(status.irq_off&A830SmmuIrqOffGpu));
    for(unsigned i=0;i<63;++i)model.fault(0,0x2,0x1000,0);
    unsigned ran=0;
    for(unsigned i=0;i<200 && host.lines[0].enabled;++i) {model.at(A830SmmuModel::cb(0)+0x58)=0;ran+=host.fire(710);}
    CHECK(!host.lines[0].enabled && (status.irq_off&A830SmmuIrqOffGpu) && smmu.storms()==1 && host.disables==1);
    CHECK(!(model.at(A830SmmuModel::cb(0))&A830_SMMU_SCTLR_CFIE) && ran);
    /* Polled now: the next fault is found once a second by the DCVS thread. */
    model.fault(0,0x8,0x2000,0);
    const uint32_t before=status.smmu_faults;
    smmu.poll();
    CHECK(status.smmu_faults==before+1 && !(model.at(A830SmmuModel::cb(0)+0x58)&0xC00001FE));
    CHECK(smmu.drainFaults(fault,&seen)==1 && seen.back().polled && seen.back().far==0x2000 && !seen.back().sampled);
    CHECK(smmu.restoreIrqs()==1 && host.lines[0].enabled && !(status.irq_off&A830SmmuIrqOffGpu) && host.enables==1);
    CHECK(model.at(A830SmmuModel::cb(0))&A830_SMMU_SCTLR_CFIE);
    /* No SPI interface: nothing wired, both banks polled. */
    model.boot(42);
    Adreno830Status quiet{};
    A830Smmu unwired;
    CHECK(unwired.init(A830SmmuBoardConfig(model,host,&quiet,false))==kIOReturnSuccess && unwired.survey(nullptr)==0);
    CHECK(unwired.resetBank(0)==0 && unwired.resetBank(2)==0 && unwired.attachIrqs()==0);
    CHECK((quiet.irq_off&(A830SmmuIrqOffGpu|A830SmmuIrqOffGmu))==(A830SmmuIrqOffGpu|A830SmmuIrqOffGmu));
    model.fault(2,0x2,0x60000000,5);
    unwired.poll();   /* the GMU bank is not enabled yet: cleared, not counted */
    CHECK(!quiet.smmu_faults && !(model.at(A830SmmuModel::cb(2)+0x58)&0xC00001FE));
    /* An attach whose readback is not an enabled level Group 1 SPI at 0xA0 is polled as if unwired. */
    model.boot(43);
    A830SmmuHostPlatform bad;bad.readback=0xA001;
    Adreno830Status other{};
    A830Smmu badwired;
    CHECK(badwired.init(A830SmmuBoardConfig(model,bad,&other))==kIOReturnSuccess && badwired.survey(nullptr)==0);
    CHECK(badwired.resetBank(0)==0 && badwired.resetBank(2)==0 && badwired.attachIrqs()==0 && bad.lines.size()==2u);
    CHECK(other.irq_off&A830SmmuIrqOffGpu);
    ++cases;
}

/* TLB synchronization (ARCHITECTURE 4.6.4): ten spins, then 1, 2, 4 ... us; a sync still busy after its budget fails
 * the step with the timeout reason and keeps the bank disabled. */
static void tlbCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(51);model.tlb_busy=20;
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess && smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.claimStream({0,0,0})==kIOReturnSuccess);
    ArmSmmu4KContextImage image{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(1)<<48|0x9A000000,uint64_t(1)<<48};
    A830SmmuReadback rb;
    host.delays=0;host.delayed=0;
    CHECK(smmu.programContext(0,image,0x303,0,&rb)==kIOReturnSuccess);
    CHECK(host.delays==10 && host.delayed==(1u+2+4+8+16+32+64+128+256+512));
    CHECK(model.tlbiall==1 && !model.tlbiasid && model.tlbsync==1);
    model.tlb_stuck=true;
    A830Smmu stuck;
    model.boot(52);model.tlb_busy=2;model.tlb_stuck=true;
    CHECK(stuck.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess && stuck.survey(nullptr)==kIOReturnSuccess);
    const uint64_t start=host.clock;
    CHECK(stuck.programContext(0,image,0x303,0,&rb)==kIOReturnTimeout);
    CHECK(stuck.failure().step==A830SmmuStepGpu+A830SmmuStepTlb && stuck.failure().reason==A830ReasonTimeout);
    CHECK(host.clock-start>=A830Smmu::SyncBudgetUs && host.clock-start<2*A830Smmu::SyncBudgetUs && stuck.tlbTimeouts()==1);
    CHECK(!(model.at(A830SmmuModel::cb(0))&1));   /* never enabled */
    model.tlb_stuck=false;model.tlb_busy=2;
    /* A ttbr1 with a different ASID or an unaligned table is refused before any write. */
    CHECK(smmu.programContext(0,image,0x303,uint64_t(2)<<48|0x9B000000,&rb)==kIOReturnBadArgument);
    CHECK(smmu.programContext(0,image,0x303,uint64_t(1)<<48|0x9B000800,&rb)==kIOReturnBadArgument);
    ++cases;
}

/* Step-14 tolerance rules and the refusals around them: a TCR write the hardware drops disables the bank again and names
 * the register; an ACTLR write ignored under CACHE_LOCK is only recorded. */
static void readbackCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(61,0,true);   /* CACHE_LOCK left set: ACTLR does not take 0x303 */
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess && smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.releaseCacheLock()==kIOReturnSuccess && (model.at(0x10)&(1u<<26))==0u);
    model.at(0x10)|=1u<<26;   /* CACHE_LOCK set when CB0 is programmed */
    CHECK(smmu.resetBank(0)==kIOReturnSuccess && smmu.claimStream({0,0,0})==kIOReturnSuccess);
    const uint32_t actlr=model.at(A830SmmuModel::cb(0)+4);
    ArmSmmu4KContextImage image{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(1)<<48|0x9A000000,uint64_t(1)<<48};
    A830SmmuReadback rb;
    CHECK(smmu.programContext(0,image,0x303,0,&rb)==kIOReturnSuccess && rb.actlr==actlr && actlr!=0x303);
    CHECK(smmu.bankState(0)->actlr_read==actlr && smmu.bankState(0)->enabled);
    CHECK((actlr&0x20) || smmu.discardPage(0,0x9A400000)==kIOReturnUnsupported);
    /* Route before the bank is programmed is refused; the S2CR keeps FAULT. */
    A830Smmu early;
    model.boot(62);
    CHECK(early.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess && early.survey(nullptr)==kIOReturnSuccess);
    CHECK(early.claimStream({1,2,5})==kIOReturnSuccess && model.at(0xC00+4)==0x20300 && model.at(0x800+4)==0x80000005);
    CHECK(early.routeStream({1,2,5})==kIOReturnNotReady && model.at(0xC00+4)==0x20300);
    CHECK(early.claimStream({1,2,6})==kIOReturnBusy && early.claimStream({4,2,5})==kIOReturnBusy);
    /* A dropped TCR write: step 7 of the GMU bank, the bank left disabled. */
    struct Dropper {static int write32(void *c,size_t at,uint32_t v)
        {if(at==A830SmmuModel::cb(2)+0x30)return 0;return A830SmmuModel::write32(c,at,v);}};
    model.boot(63);   /* the claims above left SID 5 routed: a fresh boot */
    ArmSmmu4KIo dropping=model.io;dropping.write32=Dropper::write32;
    A830SmmuConfig config=A830SmmuBoardConfig(model,host,&status);config.io=&dropping;
    A830Smmu dropped;
    CHECK(dropped.init(config)==kIOReturnSuccess && dropped.survey(nullptr)==kIOReturnSuccess);
    CHECK(dropped.claimStream({1,2,5})==kIOReturnSuccess);
    CHECK(dropped.programContext(2,image,0x303,0,&rb)==kIOReturnIOError);
    CHECK(dropped.failure().step==A830SmmuStepGmu+A830SmmuStepTcr && dropped.failure().reason==A830ReasonReadback);
    CHECK(dropped.failure().reg==0x3DA0000+A830SmmuModel::cb(2)+0x30 && dropped.failure().expect==tcrOf(2));
    CHECK(!(model.at(A830SmmuModel::cb(2))&1) && dropped.routeStream({1,2,5})==kIOReturnNotReady);
    CHECK(model.aborts==0 && model.violations==0);
    ++cases;
}

/* Slumber with CX collapsed (M13): the SMMU comes back with boot values; routesIntact says so and restore() replays the
 * take-over from the recorded images over the unchanged tables. */
static void restoreCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(71);
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess && smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.resetBank(2)==0 && smmu.resetBank(0)==0);
    ArmSmmu4KContextImage gmuImage{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(3)<<48|0x9A100000,uint64_t(3)<<48};
    ArmSmmu4KContextImage gpuImage{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(1)<<48|0x9A200000,uint64_t(1)<<48};
    A830SmmuReadback rb;
    CHECK(smmu.claimStream(smmu.gmuStream())==0 && smmu.programContext(2,gmuImage,0x303,0,&rb)==0);
    CHECK(smmu.routeStream(smmu.gmuStream())==0);
    CHECK(smmu.claimStream(smmu.gpuStream())==0 && smmu.programContext(0,gpuImage,0x303,uint64_t(1)<<48|0x9A300000,&rb)==0);
    CHECK(smmu.routeStream(smmu.gpuStream())==0 && smmu.attachLpac(3,1,0)==0 && smmu.grantAperture(0)==0);
    /* The page whose writes are lost: its address, then the bit beside what the bank's ACTLR has. */
    CHECK(smmu.discardPage(0,0x9A400800)==kIOReturnBadArgument && smmu.discardPage(1,0x9A400000)==kIOReturnBadArgument);
    CHECK(smmu.discardPage(0,0x89A400000)==kIOReturnSuccess);
    CHECK(model.at64(0x6008)==0x89A400000 && model.at(A830SmmuModel::cb(0)+4)==0x323 && model.at(A830SmmuModel::cb(2)+4)==0x303);
    CHECK(smmu.routesIntact() && smmu.save()==kIOReturnSuccess);
    const uint32_t cb0=A830SmmuModel::cb(0),cb2=A830SmmuModel::cb(2);
    const uint64_t ttbr1=uint64_t(1)<<48|0x9A300000;
    CHECK(model.at(cb0+0x30)==tcrOf(0) && model.at64(cb0+0x28)==ttbr1 && model.at(cb0+0x38)==kMair0);
    model.boot(72);   /* CX collapsed: boot values again */
    CHECK(!smmu.routesIntact());
    const unsigned apertures=host.apertures;
    CHECK(smmu.restore()==kIOReturnSuccess && smmu.routesIntact() && host.apertures==apertures+1);
    CHECK(model.at(0xC00)==0x300 && model.at(0xC00+4)==0x302 && model.at(0xC00+12)==0x300 && model.at(0x800+12)==0x80000001);
    CHECK(model.at(cb0+0x30)==tcrOf(0) && model.at64(cb0+0x20)==gpuImage.ttbr0 && model.at(cb0)==kSctlrRead);
    CHECK(model.at64(cb0+0x28)==ttbr1 && model.at(cb2+0x30)==tcrOf(2) && model.at(cb2)==kSctlrRead && model.at(cb2+0x38)==kMair0);
    CHECK(model.at(cb2+4)==0x303 && model.at(cb0+4)==0x323 && model.at64(0x6008)==0x89A400000);
    CHECK(model.at64(cb2+0x20)==gmuImage.ttbr0 && model.aborts==0 && model.violations==0);
    /* Releasing one stream: FAULT and its bank off, its TLB invalidated. */
    CHECK(smmu.release(smmu.gmuStream())==kIOReturnSuccess && model.at(0xC00+4)==0x20300 && !model.at(cb2));
    CHECK(model.tlbiall==3 && !model.tlbiasid);
    ++cases;
}

/* The exact stores of 4.5.4 steps 3-13 for each bank and of the bank's disable; the VM's TLB I/O forwards the kit's stores. */
static void sequenceCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(91);
    A830Smmu smmu;
    CHECK(smmu.init(recordedConfig(host,&status))==kIOReturnSuccess && smmu.survey(nullptr)==kIOReturnSuccess);
    const ArmSmmu4KContextImage kit{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,0,0};
    for(unsigned cb:{2u,0u}) {
        const uint64_t guard=cb?0:(uint64_t(1)<<48|0x9A300000ull);
        ArmSmmu4KContextImage image=kit;
        image.ttbr0=uint64_t(cb+1)<<48|(cb?0x9A100000ull:0x9A200000ull);image.ttbr1=uint64_t(cb+1)<<48;
        const uint32_t off=A830SmmuModel::cb(cb);
        const uint32_t tcr=tcrOf(cb);
        stores.clear();
        A830SmmuReadback rb;
        CHECK(smmu.programContext(cb,image,0x303,guard,&rb)==kIOReturnSuccess && !rb.mismatch);
        const std::vector<Store> want={{off,0,32},{off+4,0x303,32},{0x1800+4*cb,1,32},{0x1000+4*cb,0x1F300,32},{off+0x10,0x38011,32},{off+0x30,tcr,32},
            {off+0x20,uint32_t(image.ttbr0),32},{off+0x24,uint32_t(image.ttbr0>>32),32},{off+0x28,uint32_t(guard),32},
            {off+0x2C,uint32_t(guard>>32),32},{off+0x38,kMair0,32},{off+0x3C,0,32},{off+0x58,0xC00001FE,32},
            {off+0x618,0xFFFFFFFF,32},{off+0x7F0,0xFFFFFFFF,32},
            {off,0x1167,32}};
        CHECK(stores==want);
        CHECK(rb.sctlr==kSctlrRead && rb.tcr==tcr && rb.mair0==kMair0 && rb.mair1==0 && rb.ttbr1==guard && rb.ttbr0==image.ttbr0);
        CHECK(smmu.bankState(cb)->image.tcr==tcr);
    }
    /* The VM's TLB I/O on CB0 (ASID 1): two TLBIVAL, a TLBIALL, a TLBIASID, the TLBSYNC; then a global store passes as is. */
    const ArmSmmu4KIo *io=smmu.tableIo();
    const uint32_t off0=A830SmmuModel::cb(0);
    stores.clear();
    CHECK(!io->write64(io->cookie,off0+0x620,uint64_t(1)<<48|0x20000));
    CHECK(!io->write64(io->cookie,off0+0x620,uint64_t(1)<<48|0x20001));
    CHECK(!io->write32(io->cookie,off0+0x618,0) && !io->write32(io->cookie,off0+0x610,1));
    CHECK(!io->write32(io->cookie,off0+0x7F0,0xFFFFFFFF));
    CHECK(stores==(std::vector<Store>{{off0+0x620,uint64_t(1)<<48|0x20000,64},{off0+0x620,uint64_t(1)<<48|0x20001,64},
                                          {off0+0x618,0,32},{off0+0x610,1,32},{off0+0x7F0,0xFFFFFFFF,32}}));
    uint32_t busy=1;
    for(unsigned i=0;i<4 && busy;++i)CHECK(!io->read32(io->cookie,off0+0x7F4,&busy));
    CHECK(!busy);
    stores.clear();
    CHECK(!io->write32(io->cookie,0x800+4*20,0));
    CHECK(stores==(std::vector<Store>{{0x800+4*20,0,32}}));
    /* Disabling CB2: SCTLR 0, then the bank's invalidation (ASID 3) and sync. */
    stores.clear();
    const uint32_t off2=A830SmmuModel::cb(2);
    CHECK(smmu.disableBank(2)==kIOReturnSuccess);
    CHECK(stores==(std::vector<Store>{{off2,0,32},{off2+0x618,0xFFFFFFFF,32},
                                      {off2+0x7F0,0xFFFFFFFF,32}}));
    CHECK(model.aborts==0 && model.violations==0);
    ++cases;
}

int main()
{
    surveyCases();
    globalAndResetCases();
    faultAndReleaseCases();
    stormAndPollCases();
    tlbCases();
    readbackCases();
    restoreCases();
    sequenceCases();
    std::printf("PASS: A830Smmu over the hypervisor-emulated SMMU model: %u cases\n",cases);
    return 0;
}
