// SPDX-License-Identifier: BSD-2-Clause-Patent
// Uses the pinned upstream A830PowerFakes.h register/scheduler model.
#include "GpuDesk.h"
#include "ErhaiGpuInputs.h"
#include "A830Suspend.h"
#include "Adreno830OppMax.h"
#include "../../thermal/ThermalEnvelope.h"

static const Adreno830Level bins[][16] = {SM8750_GPU_BIN0_LEVELS, SM8750_GPU_BIN1_LEVELS,
    SM8750_GPU_BIN2_LEVELS, SM8750_GPU_BIN3_LEVELS, SM8750_GPU_BIN4_LEVELS, SM8750_GPU_BIN5_LEVELS};
static const unsigned counts[] = {SM8750_GPU_BIN0_COUNT, SM8750_GPU_BIN1_COUNT, SM8750_GPU_BIN2_COUNT,
    SM8750_GPU_BIN3_COUNT, SM8750_GPU_BIN4_COUNT, SM8750_GPU_BIN5_COUNT};
static uint32_t temperature = 450;
static uint32_t tsens(void *, uint32_t) { return temperature | (1u << 21); }

static void initBin2(A830PowerState &power, A830Recovery &recovery, A830Dcvs &dcvs, A830DcvsConfig c)
{
    resetAll();
    CHECK(power.init(A830PowerConfig{},gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
    power.start(c.initialLevel,c.initialBus);
    static const A830DcvsTable table={bins[2],uint8_t(counts[2]),kDdr,12};
    static const Sm8750TsensIo sensors={nullptr,tsens};
    temperature=450;
    CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
    CHECK(dcvs.start()==kIOReturnSuccess);
}

/* The desk under the governor, on erhai's levels. */
struct GovernedDesk {
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    Desk desk{dcvs};
    GovernedDesk()
    {
        A830DcvsConfig c;
        c.acd=true;c.initialLevel=1;c.idleWindowMs=250;
        initBin2(power,recovery,dcvs,c);
    }
    Desk &settled(const Desk::Load &load) {desk.run(&load,1000);desk.count();desk.run(&load,5000);return desk;}
};

static void testDisplayedFrames()
{
    {   // A light repaint every refresh, begun late in it: still being drawn shortly before each refresh, and in time at a low clock.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=700,.startMs=4.5,.ahead=1});
        CHECK(d.fps()>119 && d.mhz()<350);
    }
    {   // 330 MHz of work.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=2750,.startMs=4.5});
        CHECK(d.fps()>119 && d.mhz()<530 && d.high()==0);
    }
    {   // Frames of 9.5 ms at 443 MHz: 60 Hz would keep the GPU 57 % busy; it goes up until they make every refresh.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=4200,.ahead=1});
        CHECK(d.fps()>119 && d.high()==0);
    }
    {   // Frames no clock makes faster: the clock is not raised for them but for a try a second.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=1500,.fixedMs=7.5,.ahead=1});
        CHECK(d.fps()<61 && d.high()<0.2);
    }
    {   // Frames the top clock does not make in time: what 60 Hz needs is enough.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=9500,.ahead=1});
        CHECK(d.fps()>59 && d.fps()<61 && d.mhz()<840);
    }
    {   // A video on the 120 Hz panel, drawn late in the refresh: no clock shows more of it.
        for(const double start:{0.5,2.5,4.5,6.5}) {
            GovernedDesk g;
            const Desk &d=g.settled({.kcycles=3700,.startMs=start,.everyRefresh=2,.ahead=2});
            CHECK(d.fps()>59 && d.fps()<61 && d.mhz()<620 && d.high()==0);
        }
    }
    {   // A video with a frame of the interface between two of its own, about three times a second.
        GovernedDesk g;
        const Desk::Load video={.kcycles=4100,.startMs=2.5,.everyRefresh=2},both={.kcycles=4100,.startMs=2.5};
        const auto seconds=[&](unsigned n) {for(n*=3;n;--n)g.desk.run(&video,325),g.desk.run(&both,Desk::Refresh/1e6);};
        seconds(1);
        g.desk.count();
        seconds(5);
        CHECK(g.desk.fps()>59 && g.desk.mhz()<700 && g.desk.high()<0.15);
    }
    {   // From a video to an animation: every refresh again at once.
        GovernedDesk g;
        const Desk::Load video={.kcycles=3700,.startMs=4.5,.everyRefresh=2},drag={.kcycles=2700};
        g.settled(video);
        g.desk.count();
        g.desk.run(&drag,250);
        CHECK(g.desk.fps()>112);
    }
    {   // Begun too late for the next refresh, they still make the one after it.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=4200,.startMs=4.5,.ahead=1});
        CHECK(d.fps()>59 && d.high()==0);
    }
    {   // An animation begun on a quiet desktop, one frame at a time: a frame that misses its refresh does not make it a video.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=2700,.startMs=4.5,.ahead=1});
        CHECK(d.fps()>119);
    }
    {   // One heavy frame among light ones: forgotten after some windows, and the light ones never double on it.
        GovernedDesk g;
        const Desk::Load light={.kcycles=700},heavy={.kcycles=6000};
        g.settled(light);
        const uint8_t before=g.dcvs.level();
        g.desk.run(&heavy,8);
        uint8_t most=0;
        for(unsigned i=0;i<15;++i) {g.desk.run(&light,10);if(g.dcvs.level()>most)most=g.dcvs.level();}
        CHECK(most>before && g.dcvs.level()==before);
    }
}

static void testWaitedWork()
{
    // A third of a millisecond at the top clock, waited for by a CPU that then needs one for the next piece; nothing was shown yet, or a caret.
    const Desk::Load caret={.kcycles=300,.everyRefresh=60};
    for(const bool shown:{false,true}) {
        GovernedDesk g;
        if(shown)g.settled(caret);
        g.desk.waited(330,1,500);
        g.desk.count();
        const double rate=g.desk.waited(330,1,3000);
        CHECK(rate>550 && g.desk.mhz()<600);
    }
    // The same share of the time with frames of a display whose deadlines the clock does not follow, 15 a second.
    A830Governor governor;
    uint64_t now=1000000000;
    const auto windows=[&](bool shown) {
        for(unsigned i=0;i<24;++i,now+=16666667) {if(shown && i%4==0)governor.shown(now);governor.window(now,400000,450);}
        return governor.khz();
    };
    CHECK(windows(true)==240000);
    CHECK(windows(false)==400000);
    CHECK(windows(true)==240000);
}

static void testIdleAndResume()
{
    const Desk::Load video={.kcycles=5000,.everyRefresh=2};
    {   // A short pause still inherits demand.
        GovernedDesk warm;
        warm.settled(video);
        const uint32_t before=warm.dcvs.khz(warm.dcvs.level());
        warm.desk.run(nullptr,130);
        CHECK(warm.dcvs.isIdle());
        warm.desk.run(&video,17);
        CHECK(!warm.dcvs.isIdle() && warm.dcvs.khz(warm.dcvs.level())>before);
    }
    GovernedDesk g;
    g.settled(video);
    const uint32_t running=g.dcvs.khz(g.dcvs.level());
    CHECK(running>=443000);
    g.desk.run(nullptr,130);
    CHECK(g.dcvs.isIdle() && g.dcvs.level()==1);
    // Once the previous demand expires only the display sets the wake floor.
    const uint32_t votes=g.dcvs.stats().votes;
    g.desk.run(nullptr,400);
    CHECK(g.dcvs.stats().votes==votes);
    g.desk.run(&video,17);
    CHECK(!g.dcvs.isIdle() && g.dcvs.khz(g.dcvs.level())==A830Governor::Resume120Khz);
    g.desk.run(&video,600);
    CHECK(g.dcvs.khz(g.dcvs.level())==running);
    // A light one does not inherit it: the resume is from what was asked last, for the one window that measures it.
    const Desk::Load caret={.kcycles=300,.everyRefresh=60};
    g.desk.run(&caret,2000);
    g.desk.count();
    g.desk.run(&caret,2000);
    CHECK(g.desk.mhz()<200);
    // The first frame of an animation is a whole desktop's: 4 million cycles make its 120 Hz refresh at L8 (660 MHz, SVS_L0).
    g.desk.run(nullptr,200);
    CHECK(g.dcvs.isIdle());
    g.desk.run(&video,5);
    CHECK(g.dcvs.khz(g.dcvs.level())==660000);
}

/* A submission between the look that finds the GPU idle and the mark of it. */
static void testIdleRace()
{
    GovernedDesk g;
    g.dcvs.noteSubmit();
    g.desk.run(nullptr,60);
    gHw.readHook=[&](uint8_t window,uint32_t offset,uint32_t *) {
        if(window==A830PowerWinGmu && offset==M(A8XX_GMUCX_POWER_COUNTER_XOCLK_H_0) && gEnv.wakes==0) {
            const uint64_t now=gEnv.now;
            gEnv.now-=65000000;g.dcvs.noteSubmit();gEnv.now=now;   // its time is not stored yet
            gHw.readHook=nullptr;
        }
        return false;
    };
    gEnv.now+=20000000;
    CHECK(g.dcvs.serviceTick(gEnv.now)<=gEnv.now+1000000 && g.dcvs.isIdle());
    gEnv.now+=1000000;
    g.dcvs.serviceTick(gEnv.now);
    CHECK(!g.dcvs.isIdle());
}

static void testThermalVoteRounding()
{
    A830PowerState power;
    A830Recovery recovery;
    A830Dcvs dcvs;
    A830DcvsConfig config;
    config.acd=true;
    initBin2(power,recovery,dcvs,config);
    sm8750thermal::envelope::GpuVote slot;
    unsigned attempts=0;
    bool online=true;
    auto vote=[&](unsigned khz) {
        ++attempts;
        if(online)adreno830_dcvs_set_ceiling(khz);
        return online;
    };
    auto update=[&](unsigned khz,unsigned required) {
        slot.update(khz,required,vote,adreno830_dcvs_park_if_above);
        dcvs.serviceTick(gEnv.now);
        return dcvs.khz(dcvs.ceiling());
    };

    CHECK(update(825000,0)==734000);
    online=false;
    CHECK(update(734000,734000)==734000);
    CHECK(update(734000,734000)==734000 && attempts==3);
    online=true;
    CHECK(update(734000,734000)==734000 && attempts==4);
    CHECK(update(0,0)==1100000);  // A permanent park would prevent this release.
    online=false;
    adreno830_dcvs_set_ceiling(525000);  // Another client holds a tighter slot.
    CHECK(update(734000,734000)==525000);
    adreno830_dcvs_set_ceiling(0);
    CHECK(update(734000,734000)==160000);  // An unprotected 1100 MHz bin still parks.
}

static void testOppMaxPublication()
{
    for (unsigned bin = 0; bin < 6; ++bin) {
        Adreno830OppMax published;
        A830VoteTables votes{};
        CHECK(published.mhz() == 0);
        for (unsigned i = 0; i < counts[bin]; ++i) {
            votes.level[i] = bins[bin][i];
            ++votes.levels;
            CHECK(published.mhz() == 0);
        }
        published.publish(votes);
        CHECK(published.mhz() == bins[bin][counts[bin] - 1].khz / 1000);
    }
}

/* The DCVS on erhai's fused bin 2 under a saturating load: the whole table (1100 MHz) with ACD, the fastest level without an ACD value
 * (342 MHz) without it, said so in ceilingWhy; the sensors decide nothing here (105 C reported, the ceiling unchanged): only the external
 * ceiling, the thermal control's, lowers it. */
static void testFullTableAndAcd()
{
    for (unsigned bin=0; bin<6; ++bin) {
        resetAll();
        A830PowerState power;
        A830Recovery recovery;
        A830Dcvs dcvs;
        CHECK(power.init(A830PowerConfig{},gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
        CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
        power.start(1,2);
        A830DcvsConfig c;
        c.acd=true;c.initialLevel=1;c.initialBus=2;
        const A830DcvsTable table={bins[bin],uint8_t(counts[bin]),kDdr,12};
        const Sm8750TsensIo sensors={nullptr,tsens};
        temperature=450;
        CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
        CHECK(dcvs.start()==kIOReturnSuccess);
        const auto step=[&] {
            gEnv.now+=16000000;
            gHw.busyTicks+=uint64_t(A830_XO_HZ)*16/1000;
            dcvs.noteSubmit();++gOps.lastSubmitted;gOps.retired=gOps.lastSubmitted;
            dcvs.serviceTick(gEnv.now);
        };
        for(unsigned i=0;i<20;++i)step();
        CHECK(dcvs.khz(dcvs.ceiling())==bins[bin][counts[bin]-1].khz && dcvs.stats().ceilingWhy==0);
        CHECK(dcvs.khz(dcvs.level())==bins[bin][counts[bin]-1].khz);
        if(bin==2)CHECK(dcvs.khz(dcvs.ceiling())==1100000);
        dcvs.setAcd(false);
        CHECK(dcvs.khz(dcvs.ceiling())==342000 && dcvs.stats().ceilingWhy==A830DcvsCeilingAcdOff);
        dcvs.setAcd(true);
        for(unsigned i=0;i<4;++i)step();
        temperature=1100;step();step();
        uint32_t flags=0;
        CHECK(adreno830_thermal_state(&flags)==1100 && (flags&A830ThermalEmergency) && !(flags&A830ThermalLimiting));
        CHECK(dcvs.ceiling()==counts[bin] && dcvs.khz(dcvs.level())==bins[bin][counts[bin]-1].khz);
        adreno830_dcvs_set_ceiling(342000);step();
        CHECK(dcvs.khz(dcvs.ceiling())==342000 && dcvs.khz(dcvs.level())==342000);
        CHECK(adreno830_thermal_state(&flags)==1100 && (flags&A830ThermalLimiting));
        adreno830_dcvs_set_ceiling(0);step();
        CHECK(dcvs.ceiling()==counts[bin]);
        temperature=450;
    }
}

/* A vote the GMU refuses keeps the level and goes again with the next window's decision (never ends the frequency changes); a vote
 * with no answer is a GMU failure for the recovery. */
static void testVoteFailures()
{
    resetAll();
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    A830DcvsConfig c;
    c.acd=true;c.initialLevel=1;c.initialBus=2;
    initBin2(power,recovery,dcvs,c);
    const auto step=[&] {
        gEnv.now+=16000000;
        gHw.busyTicks+=uint64_t(A830_XO_HZ)*16/1000;
        dcvs.noteSubmit();++gOps.lastSubmitted;gOps.retired=gOps.lastSubmitted;
        dcvs.serviceTick(gEnv.now);
    };
    step();
    const uint8_t before=dcvs.level();
    gOps.fail["perfVote"]=kIOReturnIOError;
    step();
    CHECK(dcvs.stats().voteFailures==1 && dcvs.level()==before && !recovery.pending());
    const unsigned votes=gOps.count("perfVote");
    dcvs.serviceTick(gEnv.now);   /* the same decision: not sent again */
    CHECK(gOps.count("perfVote")==votes);
    for(unsigned i=0;i<20;++i)step();
    CHECK(dcvs.level()==14 && dcvs.stats().voteFailures==1);
    dcvs.setAcd(false);step();
    gOps.fail["perfVote"]=kIOReturnNotResponding;
    dcvs.setAcd(true);step();
    CHECK(dcvs.stats().voteTimeouts==1 && recovery.pending());
}

/* The system suspend: a failed entry leaves the next sleep free to take part. */
static void testSuspendFailures()
{
    A830SuspendMachine m;
    CHECK(m.sleepWanted());
    m.sleepDone(A830SuspendFailed);
    CHECK(A830SuspendMachine::cancelWanted(A830SuspendFailed) && m.sleepWanted() && m.refusals==1);
    m.sleepDone(A830SuspendOk);
    CHECK(!m.sleepWanted() && m.wakeWanted());
}

/* A failed P1 slumber entry goes to the recovery; once the GPU is back, the next quiet period slumbers again. */
static void testSlumberAfterFailure()
{
    resetAll();
    A830PowerState power;A830Recovery recovery;
    A830PowerConfig pc;
    pc.slumber=A830SlumberFull;pc.idleMs=50;
    CHECK(power.init(pc,gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
    power.start(1,2);
    gOps.fail["rsccSleep"]=kIOReturnTimeout;
    power.tick(gEnv.now);
    gEnv.now+=100000000ull;
    power.tick(gEnv.now);
    CHECK(power.stats().failures==1 && recovery.pending());
    CHECK(recovery.runPending()==kIOReturnSuccess && power.phase()==A830PowerActive);
    const uint32_t entries=power.stats().entries;
    gEnv.now+=100000000ull;
    power.tick(gEnv.now);
    gEnv.now+=100000000ull;
    power.tick(gEnv.now);
    CHECK(power.stats().entries==entries+1 && power.phase()==A830PowerSlumber);
}

static void testInputPrewakeAndBoost()
{
    constexpr uint64_t Ms=1000000ull;
    resetAll();
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    A830PowerConfig pc;
    pc.slumber=A830SlumberFull;pc.idleMs=500;pc.touchPrewake=true;
    CHECK(power.init(pc,gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
    power.start(1,2);
    A830DcvsConfig c;
    c.acd=true;c.initialLevel=1;c.initialBus=2;
    c.idleWindowMs=250;
    static const A830DcvsTable table={bins[2],uint8_t(counts[2]),kDdr,12};
    static const Sm8750TsensIo sensors={nullptr,tsens};
    temperature=450;
    CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
    CHECK(dcvs.start()==kIOReturnSuccess);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==1 && power.phase()==A830PowerActive);

    // 1. Active GPU: sm8750_gpu_input_boost wakes thread and jumps to 660 MHz (L8 SVS_L0, bus_min=4) at 120 Hz, then drops at 160 ms.
    const uint32_t wakesBefore=gEnv.wakes;
    sm8750_gpu_input_boost();
    CHECK(gEnv.wakes==wakesBefore+1);
    const uint64_t boostStart=gEnv.now;
    uint64_t next=dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==660000 && dcvs.bus()==4);
    gEnv.now=boostStart+159*Ms;
    next=dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==660000 && next==boostStart+160*Ms);
    gEnv.now=boostStart+160*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==1 && dcvs.bus()==2);

    // 2. Quiet past idleMs: enters full slumber; slumber must not schedule 16 ms touch polling.
    gEnv.now+=600*Ms;
    dcvs.serviceTick(gEnv.now);
    gEnv.now+=600*Ms;
    next=dcvs.serviceTick(gEnv.now);
    CHECK(power.phase()==A830PowerSlumber);
    CHECK(next>=gEnv.now+500*Ms);

    // 3. Input while asleep: sm8750_gpu_input_boost wakes DCVS and pre-wakes GPU at 660 MHz / bus_min=4 before any Metal submit.
    const uint32_t wakesSlumber=gEnv.wakes;
    sm8750_gpu_input_boost();
    CHECK(gEnv.wakes==wakesSlumber+1);
    gEnv.now+=1*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(power.phase()==A830PowerActive && dcvs.khz(dcvs.level())==660000 && dcvs.bus()==4);

    // 4. Thermal/external ceiling still dominates touch boost.
    adreno830_dcvs_set_ceiling(525000);
    gEnv.now+=1*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==525000);
    adreno830_dcvs_set_ceiling(0);
}

static void testEfficiencyCurveAndCliffGating()
{
    constexpr uint64_t Ms=1000000ull;

    // 1. Two-stage cliff gating (>900 MHz NOM) and short 2-window high-frequency tail decay.
    {
        A830Governor gov;
        uint64_t now=100*Ms;
        // First saturated 16 ms window at 607 MHz (raw 2x = 1214 MHz) is gated at 900 MHz NOM.
        gov.shown(now);
        gov.window(now,607000,950);
        CHECK(gov.khz()==A830Governor::PeakGateKhz);
        // Second consecutive saturated window (32 ms sustained) unlocks TURBO (>900 MHz).
        now+=16*Ms;
        gov.shown(now);
        gov.window(now,900000,950);
        CHECK(gov.khz()>A830Governor::PeakGateKhz);
        // Light window 1 (peak age = 1 < PeakTailWindows): holds TURBO for 1 more window (no thrashing).
        now+=16*Ms;
        gov.shown(now);
        gov.window(now,1100000,100);
        CHECK(gov.khz()>A830Governor::PeakGateKhz);
        // Light window 2 (peak age = 2 >= PeakTailWindows): drops immediately back to <= 900 MHz NOM.
        now+=16*Ms;
        gov.shown(now);
        gov.window(now,1100000,100);
        CHECK(gov.khz()==A830Governor::PeakGateKhz);
        // After remaining 4 windows age out (total 6 windows = 96 ms), falls cleanly to light load demand.
        for(unsigned i=0;i<4;++i) {now+=16*Ms;gov.shown(now);gov.window(now,900000,100);}
        CHECK(gov.khz()<200000);
        // Pause/resume from mid-range (607 MHz) doubles up to NOM (900 MHz), not TURBO (1100 MHz).
        now+=16*Ms;
        gov.shown(now);
        gov.window(now,607000,750);
        gov.pause(now);
        CHECK(gov.khz()==A830Governor::PeakGateKhz);
        gov.pause(now+80*Ms);
        CHECK(!gov.expireIdle(now+95*Ms,16*Ms));
        CHECK(gov.expireIdle(now+96*Ms,16*Ms));
        CHECK(gov.khz()==A830Governor::Resume120Khz);
    }

    // A bus change during a frame preserves its period. A clock change invalidates it.
    {
        A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
        A830DcvsConfig c;
        c.acd=true;c.initialLevel=8;c.initialBus=6;c.minMhz=660;
        initBin2(power,recovery,dcvs,c);
        const uint64_t start=gEnv.now;
        gEnv.now+=2*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(dcvs.level()==8 && dcvs.bus()==4);
        dcvs.noteFrame(start,start+4*Ms,start+16*Ms,16666667);
        CHECK(dcvs.touchBoostTargetKhz()==525000);
        gEnv.now=start+8*Ms;
        dcvs.requestBoost(900000,100);
        dcvs.serviceTick(gEnv.now);
        CHECK(dcvs.khz(dcvs.level())==900000);
        dcvs.noteFrame(start+5*Ms,start+10*Ms,start+12*Ms,6944444);
        CHECK(dcvs.touchBoostTargetKhz()==525000);
    }
    // A key event during sustained rendering must not lower the nominal bus.
    {
        A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
        A830DcvsConfig c;
        c.acd=true;c.initialLevel=8;c.initialBus=6;c.minMhz=660;
        initBin2(power,recovery,dcvs,c);
        dcvs.serviceTick(gEnv.now);
        for(unsigned busy:{500u,400u}) {
            gEnv.now+=16*Ms;
            gHw.busyTicks+=uint64_t(A830_XO_HZ)*16*busy/1000000;
            dcvs.noteFrame(gEnv.now,gEnv.now,0,0);
            dcvs.noteSubmit();
            if(busy==400)dcvs.noteKeyInput();
            dcvs.serviceTick(gEnv.now);
            CHECK(dcvs.level()==8 && dcvs.bus()==6);
        }
        CHECK(dcvs.stats().keyBoosts==1);
    }

    // 2. Refresh-rate-adaptive ResumeKhz and touchBoostTargetKhz across 144 / 120 / 90 / 60 Hz.
    {
        A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
        A830DcvsConfig c;
        c.acd=true;c.initialLevel=1;c.initialBus=2;c.idleWindowMs=250;
        initBin2(power,recovery,dcvs,c);
        dcvs.serviceTick(gEnv.now);
        const struct {uint64_t periodNs;uint32_t wantKhz;uint8_t wantBusMin;} modes[]={
            {6944444ull,  734000u, 6u},   // 144 Hz -> L9 (SVS_L1, bus_min 6)
            {8333333ull,  660000u, 4u},   // 120 Hz -> L8 (SVS_L0, bus_min 4)
            {11111111ull, 607000u, 4u},   // 90 Hz  -> L7 (SVS, bus_min 4)
            {16666667ull, 525000u, 2u},   // 60 Hz  -> L6 (LOW_SVS_L2, bus_min 2)
        };
        for(const auto &m:modes) {
            gEnv.now+=200*Ms;
            dcvs.serviceTick(gEnv.now);
            dcvs.noteFrame(gEnv.now,gEnv.now+2*Ms,gEnv.now+m.periodNs,m.periodNs);
            CHECK(dcvs.touchBoostTargetKhz()==m.wantKhz);
            sm8750_gpu_input_boost();
            gEnv.now+=1*Ms;
            dcvs.serviceTick(gEnv.now);
            CHECK(dcvs.khz(dcvs.level())==m.wantKhz && dcvs.bus()==m.wantBusMin);
            gEnv.now+=160*Ms;
            dcvs.serviceTick(gEnv.now);
        }
    }

    // 3. Lightweight keyboard boost (443 MHz / 100 ms / bus_min=2) and no heavy slumber pre-wake.
    {
        resetAll();
        A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
        A830PowerConfig pc;
        pc.slumber=A830SlumberFull;pc.idleMs=500;pc.touchPrewake=true;
        CHECK(power.init(pc,gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
        CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
        power.start(1,2);
        A830DcvsConfig c;
        c.acd=true;c.initialLevel=1;c.initialBus=2;c.idleWindowMs=250;
        static const A830DcvsTable table={bins[2],uint8_t(counts[2]),kDdr,12};
        static const Sm8750TsensIo sensors={nullptr,tsens};
        temperature=450;
        CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
        CHECK(dcvs.start()==kIOReturnSuccess);
        dcvs.serviceTick(gEnv.now);

        sm8750_gpu_key_boost();
        const uint64_t keyStart=gEnv.now;
        uint64_t next=dcvs.serviceTick(gEnv.now);
        CHECK(dcvs.khz(dcvs.level())==443000 && dcvs.bus()==2);
        gEnv.now=keyStart+99*Ms;
        next=dcvs.serviceTick(gEnv.now);
        CHECK(dcvs.khz(dcvs.level())==443000 && next==keyStart+100*Ms);
        gEnv.now=keyStart+100*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(dcvs.level()==1 && dcvs.bus()==2);

        // Enter slumber: keyboard boost must not wake the DCVS thread, pre-wake GPU, or pollute targetLevel_.
        gEnv.now+=600*Ms;
        dcvs.serviceTick(gEnv.now);
        gEnv.now+=600*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(power.phase()==A830PowerSlumber && power.targetLevel()==1);
        const uint32_t wakesBeforeKey=gEnv.wakes;
        sm8750_gpu_key_boost();
        CHECK(gEnv.wakes==wakesBeforeKey);   // zero useless DCVS wakes while slumbering
        gEnv.now+=1*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(power.phase()==A830PowerSlumber && power.stats().touchWakes==0 && power.targetLevel()==1);

        // Sleep-branch boost expiry deadline: explicit boost while asleep wakes on expiry to restore floor target.
        dcvs.requestBoost(660000,50);
        gEnv.now+=1*Ms;
        next=dcvs.serviceTick(gEnv.now);
        CHECK(power.phase()==A830PowerSlumber && dcvs.khz(power.targetLevel())==660000 && next<=gEnv.now+50*Ms);
        gEnv.now+=50*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(power.targetLevel()==1);

        // Submit wake from slumber uses bus_min (bus 4 for L8 660 MHz), matching touch wake rather than busOf (6).
        CHECK(power.acquire()==kIOReturnSuccess);
        CHECK(power.phase()==A830PowerActive && power.votedLevel()==8 && power.votedBus()==4);
        power.release();
        dcvs.serviceTick(gEnv.now);

        // Slow typing across idleMs (64 ms): key boost + in-flight glyph submit waking from active-idle stays at
        // 443 MHz / bus 2 instead of bouncing to 660 MHz resumeKhz() / bus 6.
        gEnv.now+=80*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(dcvs.isIdle());
        sm8750_gpu_key_boost();
        dcvs.noteSubmit();++gOps.lastSubmitted;   // frame still in flight (retired < lastSubmitted)
        CHECK(power.inFlight());
        gEnv.now+=1*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(!dcvs.isIdle() && dcvs.khz(dcvs.level())==443000 && dcvs.bus()==2 && dcvs.stats().keyBoosts>=2);
        gOps.retired=gOps.lastSubmitted;

        // Real non-boost animation waking from cold idle (history expired) gets 660 MHz / nominal DDR bus (6).
        gEnv.now+=120*Ms;
        dcvs.serviceTick(gEnv.now);
        gEnv.now+=80*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(dcvs.isIdle());
        dcvs.noteSubmit();++gOps.lastSubmitted;gOps.retired=gOps.lastSubmitted;
        gEnv.now+=1*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(!dcvs.isIdle() && dcvs.khz(dcvs.level())==660000 && dcvs.bus()==6);

        // Light ~13 Hz background submits crossing idleMs (72 ms gap, no user input) stay at low clock & bus_min
        // instead of bouncing to 660 MHz / bus 6 on every frame while recent demand history is warm.
        // First settle 6 light windows so the prior cold-wake window ages out.
        for(unsigned w=0;w<6;++w) {
            dcvs.noteSubmit();++gOps.lastSubmitted;gOps.retired=gOps.lastSubmitted;
            gEnv.now+=16*Ms;
            gHw.busyTicks+=19200u;   // 1 ms busy in 16 ms (~6% busy)
            dcvs.serviceTick(gEnv.now);
        }
        CHECK(!dcvs.isIdle() && dcvs.level()==1 && dcvs.bus()==2);
        for(unsigned frame=0;frame<5;++frame) {
            // 72 ms idle gap (> 64 ms idleMs, < 64+96 ms history expiry) triggers pause() with warm light history.
            gEnv.now+=65*Ms;
            dcvs.serviceTick(gEnv.now);
            CHECK(dcvs.isIdle());
            gEnv.now+=7*Ms;
            dcvs.noteSubmit();++gOps.lastSubmitted;gOps.retired=gOps.lastSubmitted;
            gEnv.now+=1*Ms;
            dcvs.serviceTick(gEnv.now);
            CHECK(!dcvs.isIdle() && dcvs.khz(dcvs.level())<=222000 && dcvs.bus()==2);
            gEnv.now+=16*Ms;
            gHw.busyTicks+=19200u;   // 1 ms busy
            dcvs.serviceTick(gEnv.now);
        }
        // Once the pause outlasts history expiry (>= idleMs + 96 ms), cold wake restores 660 MHz / bus 6.
        gEnv.now+=70*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(dcvs.isIdle());
        gEnv.now+=100*Ms;
        dcvs.serviceTick(gEnv.now);
        dcvs.noteSubmit();++gOps.lastSubmitted;gOps.retired=gOps.lastSubmitted;
        gEnv.now+=1*Ms;
        dcvs.serviceTick(gEnv.now);
        CHECK(!dcvs.isIdle() && dcvs.khz(dcvs.level())==660000 && dcvs.bus()==6);
    }

    // 4. Dynamic [bus_min, bus, bus_max] DDR bus voting, cross-OPP hysteresis (L7 <-> L8), and frame() cliff gating.
    {
        A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
        A830DcvsConfig c;
        c.acd=true;c.initialLevel=8;c.initialBus=6;   // L8 (660 MHz): bus_min=4, bus=6, bus_max=8
        initBin2(power,recovery,dcvs,c);
        CHECK(dcvs.busMinOf(8)==4 && dcvs.busOf(8)==6 && dcvs.busMaxOf(8)==8);
        // Idle or boost-only low-busy uses bus_min (4); low active (<300) drops to bus_min (4).
        CHECK(dcvs.busFor(8,0,true,false)==4);
        CHECK(dcvs.busFor(8,400,false,true)==4);
        CHECK(dcvs.busFor(8,250,false,false)==4);
        // Moderate busy (500) uses nominal bus (6); saturated (>=850) steps to bus_max (8).
        CHECK(dcvs.busFor(8,500,false,false)==6);
        CHECK(dcvs.busFor(8,850,false,false)==8);
        // Cross-OPP hysteresis: L7 (607 MHz) and L8 (660 MHz) share [4, 6, 8]; stepping from L8@bus4 -> L7 at 38%
        // preserves bus 4 instead of bouncing to 6; stepping from L8@bus8 -> L7 at 75% preserves bus 8.
        c.initialLevel=8;c.initialBus=4;
        initBin2(power,recovery,dcvs,c);
        CHECK(dcvs.busFor(7,380,false,false)==4);
        c.initialLevel=8;c.initialBus=8;
        initBin2(power,recovery,dcvs,c);
        CHECK(dcvs.busFor(7,750,false,false)==8);
        // Fixed mode always returns nominal busOf().
        c.governor=false;c.fixedLevel=8;
        initBin2(power,recovery,dcvs,c);
        CHECK(dcvs.busFor(8,0,true,false)==6 && dcvs.busFor(8,950,false,false)==6);

        // Stray single-frame TURBO spike from low clock (342 MHz, 22 ms -> raw ask ~993 MHz) is gated at 900 MHz NOM;
        // consecutive late frames (or frames already running at >= 900 MHz) unlock full TURBO immediately.
        A830Governor fg;
        uint64_t t=100*Ms;
        fg.frame(342000,1100000,t,t+22*Ms,t+8333333ull,8333333ull);   // 1st late frame from 342 MHz -> gated at 900 MHz
        fg.window(t+24*Ms,342000,200);
        CHECK(fg.khz()==A830Governor::PeakGateKhz && fg.cliffGates()>=1u);
        t+=24*Ms;
        fg.frame(900000,1100000,t,t+8800000ull,t+8333333ull,8333333ull); // already at 900 MHz -> unlocks TURBO (~1045 MHz)
        fg.window(t+16*Ms,900000,500);
        CHECK(fg.khz()>A830Governor::PeakGateKhz);
    }
}

int main()
{
    testOppMaxPublication();
    testFullTableAndAcd();
    testVoteFailures();
    testSuspendFailures();
    testSlumberAfterFailure();
    testThermalVoteRounding();
    testWaitedWork();
    testDisplayedFrames();
    testIdleAndResume();
    testIdleRace();
    testInputPrewakeAndBoost();
    testEfficiencyCurveAndCliffGating();
    std::printf("PASS: six fused tables to their tops (1100 MHz on bin 2), 342 MHz without ACD, no thermal decision of the DCVS's own, "
                "refused and unanswered votes, suspend failures, slumber after a failure, displayed frames, idle and resume, "
                "input pre-wake and boost, efficiency curve cliff gating, refresh-adaptive boost, key boost, dynamic DDR bus\n");
}
