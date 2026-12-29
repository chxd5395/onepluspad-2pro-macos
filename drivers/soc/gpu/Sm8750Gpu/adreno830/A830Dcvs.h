/* SPDX-License-Identifier: MIT */
#ifndef A830_DCVS_H
#define A830_DCVS_H
#include "A830Governor.h"
#include "A830PowerState.h"
#include "A830Recovery.h"
#include "Adreno830Board.h"
#include "Sm8750Tsens.h"

/* The GPU's clock: A830Governor's answer with the boosts input asks for, under the ceilings, voted to the GMU.
 *
 * Busy time: the GMU's XO power counter 0 (selected with countable 0x20 and enabled in S5): 19.2 MHz ticks while the GPU is busy.
 * Boosts: input holds at least touchBoostKhz until touchHoldMs after the last event; requestBoost() a floor and a cap of the caller's.
 * Ceiling: the selected table's top; without ACD the fastest level that needs none (setAcd). Below it the external one
 *   (adreno830_dcvs_set_ceiling: Sm8750Thermal and the power profile). This driver decides nothing from a temperature: it reads the GPU's
 *   sensors for the status rows and adreno830_thermal_state().
 * Votes: GX_BW_PERF_VOTE {1, level, bus | 0xFFFF0000} when the level changes. An error answer is counted and logged and the level kept
 *   (Linux a6xx_gmu_set_freq); the next window votes again. No answer at all is a GMU failure and goes to the recovery (A830FaultHfi).
 *   While the GMU sleeps the target is recorded (A830PowerState::setTarget) and sent as HFI M9 at the next start.
 * pagani-gpu-dcvs=0 votes pagani-gpu-perf once and keeps it, under the ceilings.
 *
 * The service thread (run()) also drives the pending recovery, slumber and the pre-wake (A830PowerState::tick), the hang watchdog while
 * work is in flight, the fault poll of unwired interrupts and the status rows once a second. */

struct A830DcvsTable {
    const Adreno830Level *levels;       /* ascending; GMU level g is levels[g - 1] (level 0 = off is not in the table) */
    uint8_t count;                      /* 11 (common table) .. Adreno830LevelMax */
    const uint32_t *ddrKbps;            /* DDR bus table (12 levels) */
    uint8_t ddrLevels;
};

struct A830DcvsConfig {
    /* boot knobs */
    bool governor=true;                 /* pagani-gpu-dcvs (1); 0 = fixed at fixedLevel */
    uint32_t minMhz=160;                /* pagani-gpu-dcvs-min: the governor's floor */
    uint8_t fixedLevel=2;               /* pagani-gpu-perf */
    bool acd=false;                     /* ACD running (pagani-gpu-acd=1 and its HFI table acknowledged) */
    bool abVote=false;                  /* send an AB vote (needs HFI M7 GET_VALUE GMU_AB_VOTE == 1) */
    uint8_t initialLevel=2,initialBus=2;/* the M9 vote of S5 */
    uint32_t windowMs=16;
    uint32_t idleMs=64;                 /* without a submission, with nothing in flight: the floor */
    uint32_t idleWindowMs=0;            /* the window while idle, a submission wakes the thread anyway (0: windowMs) */
    /* A submission this long after the previous one begins a burst (machdep.sm8750_gpu_busy; Android's 80 ms KGSL idle timer). */
    uint32_t burstGapMs=80;
    uint32_t touchBoostKhz=660000,touchHoldMs=160;   /* L8 (SVS_L0) default for 120 Hz; adapts to 60/90/144 Hz */
    uint32_t keyBoostKhz=443000,keyHoldMs=100;       /* L5 (LOW_SVS_L1) lightweight floor for keyboard typing */
    uint32_t statusMs=1000;             /* status rows, fault poll, memory row */
    uint32_t residencyMs=10000;         /* residency window of the DCVS row */
};

struct A830DcvsOps {
    void *context;
    IOReturn (*perfVote)(void *context,uint8_t level,uint32_t bw);   /* A830Hfi::perfVote: GX_BW_PERF_VOTE {1, level, bw} */
    void (*pollFaults)(void *context);                               /* A830Gmu/A830Smmu poll of unwired lines (may be null) */
    void (*everySecond)(void *context);                              /* awake or asleep (may be null) */
};

struct A830DcvsStats {
    uint32_t windows,votes,voteFailures,voteTimeouts;
    uint32_t boostRequests;             /* requestBoost calls (sm8750-gpu-boost: input kexts, the CPU agent) */
    uint32_t keyBoosts,cliffGates,busMinVotes,busMaxVotes;   /* efficiency-curve diagnostics */
    /* machdep.sm8750_gpu_busy: bursts begun (burstGapMs), submissions inside a burst while the lowest level was voted; GPU busy time in
     * all and at the lowest level (each window's busy time counted at the level voted when the window closes); time at each GMU level. */
    uint32_t burstStarts,lowSubmits;
    uint64_t busyNs,lowBusyNs;
    uint64_t levelNs[Adreno830LevelMax + 1];
    uint8_t zone;
    uint8_t ceilingWhy;                 /* A830DcvsCeiling*: what sets the knob ceiling (setAcd) */
    uint16_t busyPermille;              /* last status period */
    int32_t tempDeci;                   /* hottest GPU sensor, last valid read */
    uint32_t residency[Adreno830LevelMax + 1];   /* permille of the last residency window, by GMU level */
    bool limiting;                      /* an external (thermal or power-profile) ceiling is below the knob ceiling */
};
/* Why the knob ceiling is where it is (A830DcvsStats::ceilingWhy): 0 = the table top. */
enum : uint8_t {A830DcvsCeilingAcdOff=1u<<0};

class A830Dcvs {
public:
    IOReturn init(const A830DcvsConfig &config,const A830DcvsTable &table,const A830PowerIo &io,const A830PowerEnv &env,
                  const A830DcvsOps &ops,A830PowerState *power,A830Recovery *recovery,const Sm8750TsensIo *tsens);
    /* S10: fixed mode votes pagani-gpu-perf once; then the service thread starts (both modes). */
    IOReturn start();
    /* One service iteration at `now`; returns the next deadline (ns). run() loops on it; tests call it directly. */
    uint64_t serviceTick(uint64_t now);
    void run();

    /* Hooks (lock-free, interrupt-safe). */
    void noteSubmit();                  /* the GPU got jobs, from a submission or from what let earlier ones go */
    void noteInput();                   /* touch, pen, trackpad: the boost and the slumber pre-wake */
    void noteKeyInput();                /* keyboard keystroke: lightweight LOW_SVS floor without heavy pre-wake */
    /* A frame the display wanted by due, or else a refresh period later; since and done as in GpuRun. From the display's thread. */
    void noteFrame(uint64_t since,uint64_t done,uint64_t due,uint64_t period);
    bool isIdle() const {return __atomic_load_n(&idle_,__ATOMIC_ACQUIRE);}
    /* A boost floor of khz (0: the touch boost's level) for holdMs (0: the touch hold), from any thread (sm8750-gpu-boost). Requests
     * combine: the highest floor until the latest end; every ceiling (knob, thermal, guard, external slots, Low Power Mode) wins. */
    void requestBoost(uint32_t khz,uint32_t holdMs,uint32_t capKhz=0);
    /* A boost's cap (Android's launch hint: max_pwrlevel 2 = 967 MHz), in force until the boost ends;
     * 0 = none. The lowest cap of overlapping requests wins. */
    uint32_t boostCap(uint64_t now) const;
    uint32_t submissions() const {return __atomic_load_n(&submits_,__ATOMIC_RELAXED);}
    void park();                        /* a reset is coming: hold the lowest level and its bus from the next tick on */
    void setAcd(bool running);          /* ACD came up or went away: the knob ceiling and its reason (stats().ceilingWhy) */
    /* UniXNU-piano: the external ceiling (adreno830_dcvs_set_ceiling) changed: apply it at the next tick, which this wakes. */
    void noteCeiling();

    /* Pure helpers (tested directly). */
    uint8_t levelAtLeast(uint32_t khz) const;   /* lowest level >= khz, the top when none */
    uint8_t levelAtMost(uint32_t khz) const;    /* highest level <= khz, 1 when none */
    uint32_t khz(uint8_t level) const {return level>=1 && level<=table_.count?table_.levels[level-1].khz:0;}
    uint8_t busOf(uint8_t level) const;
    uint8_t busMinOf(uint8_t level) const;
    uint8_t busMaxOf(uint8_t level) const;
    uint8_t busFor(uint8_t level,uint32_t busyPermille,bool idle,bool boostOnly) const;
    uint32_t touchBoostTargetKhz() const;
    static uint32_t abQuantize(uint32_t abKbps,uint32_t topKbps);   /* KGSL adreno_gmu_bus_ab_quantize, 4 channels */

    uint8_t level() const {return level_;}
    uint8_t bus() const {return bus_;}
    uint8_t ceiling() const;            /* min(knob/ACD ceiling, external ceiling, a boost's cap) */
    uint8_t knobCeiling() const {return knobCeiling_;}   /* the ACD-off ceiling */
    const A830DcvsStats &stats() const {return stats_;}
    const Sm8750Thermal &thermal() const {return thermal_;}
    /* adreno830_thermal_state(): lock-free, any thread. */
    int32_t thermalState(uint32_t *flags) const;

private:
    /* Returns false when there is no earlier sample to measure from. */
    bool measure(uint64_t now,uint32_t *khz);
    void window(uint64_t now);
    uint8_t wanted(uint64_t now,bool &boostOnly) const;   /* the governor's level with the running boosts, under the ceilings */
    void noteLevel(uint64_t now,uint8_t level,uint8_t bus);
    void vote(uint64_t now,uint8_t level,uint8_t bus,uint32_t busyPermille);
    uint8_t fixedLevel() const;
    void updateWakeTargets();
    void sampleThermal();   /* the GPU sensors for the status rows and adreno830_thermal_state() */
    void publishThermal(bool active);   /* the word adreno830_thermal_state() reads */
    void sampleInput(uint64_t now);
    void periodic(uint64_t now);
    uint64_t readBusy();
    void account(uint64_t now);

    A830DcvsConfig config_{};
    A830DcvsTable table_{};
    A830PowerIo io_{};
    A830PowerEnv env_{};
    A830DcvsOps ops_{};
    A830PowerState *power_=nullptr;
    A830Recovery *recovery_=nullptr;
    const Sm8750TsensIo *tsens_=nullptr;
    Sm8750Thermal thermal_{};
    A830DcvsStats stats_{};
    A830Governor governor_;
    bool initialized_=false,started_=false;
    /* levels */
    uint8_t level_=0,bus_=0,floor_=1,knobCeiling_=1;
    uint8_t externalCeiling_=0;         /* the level of adreno830_dcvs_set_ceiling's kHz, 0 = none */
    uint64_t levelSince_=0;
    /* a vote the GMU refused: not sent again before the next window's decision */
    uint8_t refusedLevel_=0,refusedBus_=0;
    uint32_t refusedWindow_=0;
    uint32_t published_=0;                    /* adreno830_thermal_state: deci-C (int16) | A830Thermal* flags << 16 */
    /* the running window */
    uint64_t lastTicks_=0,lastSample_=0;
    uint64_t khzNs_=0;                  /* the clock voted, over the window's time */
    bool haveSample_=false;
    uint32_t lastBusyPermille_=0;
    bool idle_=false,resumingBus_=false;
    /* boosts */
    uint32_t boostKhz_=0;uint64_t boostUntilNs_=0;   /* requestBoost: the floor and its end */
    uint32_t boostCapKhz_=0;uint64_t boostCapUntilNs_=0;   /* a boost's cap and its end */
    uint64_t touchUntil_=0,keyUntil_=0;
    uint64_t lastPeriodNs_=0;
    /* hooks */
    uint32_t submits_=0,seenSubmits_=0,inputEvents_=0,inputSeen_=0,keyEvents_=0,keySeen_=0,parked_=0;
    uint64_t lastSubmitNs_=0;
    uint64_t frameDone_=0;              /* noteFrame's */
    /* periodic */
    uint64_t nextStatus_=0,nextWatchdog_=0,residencyStart_=0,statusBusyNs_=0,statusNs_=0,lastAccount_=0;
    uint64_t residencyNs_[Adreno830LevelMax + 1]={};
};

extern "C" {
/* All are interrupt-safe and do nothing before S10. */
void adreno830_dcvs_submit(void);
/* A830Dcvs::noteFrame, in A830PowerEnv::nowNs's time; due 0: of a display whose deadlines the clock does not follow. From one thread at a
 * time, any, but for those with due 0. */
void adreno830_dcvs_frame(uint64_t since,uint64_t done,uint64_t due,uint64_t period);
/* sm8750-gpu-boost (Sm8750GpuBoost.h): mhzOrLevel 0 = the touch boost's level, 1..16 a GMU level, else MHz; holdMs 0 = the touch
 * hold, at most 5000. -1 before the DCVS runs. */
int adreno830_dcvs_boost(uint32_t mhz_or_level,uint32_t hold_ms);
/* The same with a cap in MHz for the hold (0 none; Android's launch cap 967). */
int adreno830_dcvs_boost_capped(uint32_t mhz_or_level,uint32_t hold_ms,uint32_t cap_mhz);
uint32_t adreno830_dcvs_boost_requests(void);
/* machdep.sm8750_gpu_busy (A830DcvsStats); false before the DCVS runs. mhz: 0 asleep, else the level's clock and how long it was voted. */
struct A830DcvsBusy {
    uint64_t busyNs,lowBusyNs;
    uint32_t submits,bursts,lowSubmits;
    unsigned levels;
    struct {uint32_t mhz;uint64_t ns;} level[Adreno830LevelMax + 1];
};
bool adreno830_dcvs_busy(struct A830DcvsBusy *out);
/* Input kexts (ErhaiTouch/ErhaiKeyboard): event-driven boost and slumber pre-wake, lock-free. */
void sm8750_gpu_input_boost(void);
void sm8750_gpu_key_boost(void);
/* BootProgress RamoopsLog, some seconds before a timed reset (pagani-reset-after): the GPU drops to its lowest level and bus
 * so the SoC and the DRAM stacked on it cool down before the reset (a hot DRAM loses more of the log across it). Interrupt
 * safe; BootProgress carries a weak empty default. */
void adreno830_dcvs_park(void);
/* UniXNU-piano (docs/drivers/thermal.md §10.5): a reversible ceiling, kHz (the highest level at or below it, the lowest level when
 * none is), 0 clears it; the GPU's only temperature limit (Sm8750Thermal through Sm8750Gpu's "sm8750-gpu-ceiling" platform function)
 * and the power profile's slots. It applies below the knob ceiling and to every boost, in fixed mode too, from the next service tick (which it
 * wakes); one set before S10 applies when the DCVS starts. Lock-free, any thread. */
void adreno830_dcvs_set_ceiling(uint32_t khz);
void adreno830_dcvs_park_if_above(uint32_t requiredKhz);
/* The display's power (bit 0: off; the count of changes above it), written by the board for the screen rule of A830PowerState
 * (pagani-screenoff bit 1, A830PowerConfig::screenSlumber) and nothing else. While the rule is on and the display off, input neither
 * boosts the GPU nor pre-wakes it. */
extern volatile uint32_t pagani_screen_state;
/* For PaganiArmCpu's governor (pagani-cpufreq=2; ArmCpu.cpp carries weak defaults returning 0), lock-free, any thread:
 *  - adreno830_thermal_state: the hottest GPU sensor of the last DCVS window in deci-degrees C (0 before a usable reading)
 *    and, in *flags (may be null), A830ThermalValid (a usable reading), A830ThermalLimiting (an external ceiling, the thermal
 *    control's or the power profile's, holds the GPU below its knob ceiling), A830ThermalEmergency (the sensor zone is critical:
 *    105 C until below 100 C; reported only, the decision is the thermal control's). While the GPU sleeps, is being recovered
 *    or is lost, the flags are 0 and the last temperature stays.
 *  - adreno830_cpu_hint: a free-running count of the times the GPU got jobs (adreno830_status.submits); a change means GPU
 *    work, and the CPU governor then keeps a mid level for 100 ms. */
enum : uint32_t {A830ThermalValid=1u<<0,A830ThermalLimiting=1u<<1,A830ThermalEmergency=1u<<2};
int32_t adreno830_thermal_state(uint32_t *flags);
uint32_t adreno830_cpu_hint(void);
}

#endif
