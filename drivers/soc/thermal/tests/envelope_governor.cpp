// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Governor.h"
#include "ClusterPolicy.h"
#include "ThermalEnvelope.h"
#include "Sm8750Bandwidth.h"

#include <chrono>
#include <initializer_list>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <mutex>

#define CHECK(cond)                                                                                    \
    do {                                                                                               \
        if (!(cond)) {                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                       \
            std::abort();                                                                              \
        }                                                                                              \
    } while (0)

namespace {

using namespace sm8750thermal;
using namespace sm8750thermal::envelope;

constexpr uint32_t kPerfOpps[16] = {
    384000,  556800,  748800,  960000,  1152000, 1363200, 1555200, 1785600,
    1996800, 2227200, 2400000, 2745600, 2918400, 3072000, 3321600, 3532800,
};
constexpr uint32_t kPrimeOpps[16] = {
    1017600, 1209600, 1401600, 1689600, 1958400, 2246400, 2438400, 2649600,
    2745600, 2841600, 3072000, 3321600, 3532800, 3801600, 4089600, 4320000,
};

scmi::Domain makeDomain(const uint32_t (&table)[16])
{
    scmi::Domain d{};
    d.count = 16;
    d.canSet = true;
    for (unsigned i = 0; i < 16; ++i) {
        d.levels[i].khz = table[i];
        d.levels[i].key = i;
        d.levels[i].latencyUs = 30;
    }
    return d;
}

// What erhai_gpu_levels_khz returns for this board's bin 2, and with the top at 342 MHz (no ACD).
constexpr uint32_t kBin2[14] = {160000, 222000, 342000, 389000, 443000, 525000, 607000,
                                660000, 734000, 832000, 900000, 967000, 1050000, 1100000};
constexpr unsigned kBin2NoAcd = 3;

// Zones with this board's level counts: 16 CPU levels per cluster, 14 GPU levels.
Zones boardZones()
{
    Zones z;
    z.setMaxState(kCpu0, 15);
    z.setMaxState(kCpu1, 15);
    z.setMaxState(kGpu, 13);
    return z;
}

// Every passive zone of a CPU cluster at one temperature.
void sampleCluster(Zones &z, unsigned cluster, int milliC, uint64_t ms)
{
    for (unsigned s = 1; s <= erhai::tsens[cluster].passiveLast; ++s) z.sample(z.tsens[cluster][s], milliC, ms);
}

void testCpuFullSpeedBelowPassiveTrip()
{
    const scmi::Domain prime = makeDomain(kPrimeOpps);
    Zones z = boardZones();
    uint64_t ms = 0;
    // Ten minutes from 25 C up to 117.9 C, then ten at 100 C, sampled every 100 ms as the driver does.
    for (int t = 25000; t <= 117900; t += 10, ms += 100) sampleCluster(z, 1, t, ms);
    for (unsigned i = 0; i < 6000; ++i, ms += 100) sampleCluster(z, 1, 100000, ms);
    CHECK(z.cdev[kCpu1].state == 0 && z.cdev[kCpu0].state == 0);
    CHECK(prime.levels[cpuCeilingLevel(prime, z.cdev[kCpu1].state)].khz == 4320000u);
    CHECK(z.stage() == Stage::Nominal);
    CHECK(iopmThermalWarningLevel(z.stage()) == 0u);
    CHECK(cpuSpeedLimitPercent(prime.levels[15].khz, prime.levels[15].khz) == 100u);
}

void testCpuStepsAtPassiveTrip()
{
    Zones z = boardZones();
    Zone &zone = z.tsens[0][3];
    uint64_t ms = 0;
    for (; ms < 1000; ms += 100) z.sample(zone, 117000, ms);
    CHECK(z.cdev[kCpu0].state == 0);
    // Crossing 118 C is the sensor's threshold interrupt: one step at once.
    int t = 118000;
    CHECK(z.sample(zone, t, ms) && z.cdev[kCpu0].state == 1);
    // Still rising: a step at every 250 ms of passive polling (sampled by the 100 ms poll), none in between.
    const uint64_t start = ms;
    unsigned steps = 1;
    for (ms += 100; ms <= start + 2000; ms += 100) {
        t += 50;
        const bool evaluated = z.sample(zone, t, ms);
        if (evaluated) ++steps;
        CHECK(z.cdev[kCpu0].state == steps);
    }
    CHECK(steps == 1 + 8);   // 2 s of polling at 250 ms
    CHECK(z.cdev[kCpu1].state == 0 && z.cdev[kGpu].state == 0);
    CHECK(z.stage() == Stage::Fair);
    // A steady temperature above the trip holds the state.
    for (unsigned i = 0; i < 50; ++i, ms += 100) z.sample(zone, t, ms);
    CHECK(z.cdev[kCpu0].state == steps);
    // Cooling inside the hysteresis band (110-118 C): a step back up at every poll, never past the first state.
    unsigned prev = steps;
    for (t = 117000; t >= 110500; t -= 100, ms += 100) {
        z.sample(zone, t, ms);
        CHECK(z.cdev[kCpu0].state <= prev && prev - z.cdev[kCpu0].state <= 1 && z.cdev[kCpu0].state >= 1);
        prev = z.cdev[kCpu0].state;
    }
    CHECK(prev == 1);
    // Below 110 C and falling: the trip is left and the cluster runs at its fastest level.
    z.sample(zone, 109900, ms);
    CHECK(z.cdev[kCpu0].state == 0 && z.stage() == Stage::Nominal);
    // Within the band again, below the trip: nothing happens until 118 C.
    for (unsigned i = 0; i < 50; ++i, ms += 100) z.sample(zone, 115000 + int(i), ms);
    CHECK(z.cdev[kCpu0].state == 0);
}

void testCpuZonesShareTheCluster()
{
    Zones z = boardZones();
    uint64_t ms = 0;
    z.sample(z.tsens[1][1], 119000, ms);
    z.sample(z.tsens[1][2], 118000, ms);
    // Each zone steps from the cluster's current state (step_wise reads the cooling device's state).
    CHECK(z.cdev[kCpu1].state == 2);
    ms += 300;
    z.sample(z.tsens[1][1], 119500, ms);
    CHECK(z.cdev[kCpu1].state == 3);
    // One zone leaves its trip; the cluster keeps the deepest state another zone holds.
    z.sample(z.tsens[1][2], 109000, ms);
    CHECK(z.cdev[kCpu1].state == 3);
    // The slowest level with a passive trip still reached is the end of the hardware's steps.
    for (unsigned i = 0; i < 100; ++i) {
        ms += 300;
        z.sample(z.tsens[1][1], 120000 + int(i), ms);
    }
    CHECK(z.cdev[kCpu1].state == 15 && z.cdev[kCpu0].state == 0);
    const scmi::Domain prime = makeDomain(kPrimeOpps);
    CHECK(cpuCeilingLevel(prime, z.cdev[kCpu1].state) == 0u);
    CHECK(cpuSpeedLimitPercent(prime.levels[0].khz, prime.levels[15].khz) == 24u);
    CHECK(z.stage() == Stage::Serious);   // also the 120 C hot trip
}

void testGpuStepsAtPassiveTrip()
{
    Zones z = boardZones();
    Zone &zone = z.tsens[2][4];
    uint64_t ms = 0;
    for (; ms < 600000; ms += 100) z.sample(zone, 104900, ms);
    CHECK(z.cdev[kGpu].state == 0 && gpuCeilingKhz(kBin2, 14, 0) == 0);
    // At 105 C and rising: a level at every TSENS read (the stock 4 ms period is shorter than the read).
    int t = 105000;
    for (unsigned i = 1; i <= 5; ++i, ms += 100, t += 100) {
        z.sample(zone, t, ms);
        CHECK(z.cdev[kGpu].state == i);
    }
    CHECK(gpuCeilingKhz(kBin2, 14, 1) == 1050000u && gpuCeilingKhz(kBin2, 14, 5) == 734000u && gpuCeilingKhz(kBin2, 14, 13) == 160000u);
    CHECK(z.cdev[kCpu0].state == 0 && z.cdev[kCpu1].state == 0);
    // A sensor without a reading leaves the zone as it is.
    const unsigned held = z.cdev[kGpu].state;
    CHECK(held == 5);
    // Dropping inside the band (100-105 C): back up a level per read, not past the first.
    for (t = 104000; t >= 100500; t -= 500, ms += 100) z.sample(zone, t, ms);
    CHECK(z.cdev[kGpu].state == 1);
    z.sample(zone, 99900, ms);
    CHECK(z.cdev[kGpu].state == 0 && z.stage() == Stage::Nominal);
    // The GPU zones carry no hot trip; the CPU's 105 C does nothing.
    sampleCluster(z, 0, 110000, ms);
    CHECK(z.cdev[kCpu0].state == 0);
}

void testGpuLevels()
{
    CHECK(gpuCeilingKhz(kBin2, kBin2NoAcd, 1) == 222000u && gpuCeilingKhz(kBin2, kBin2NoAcd, 2) == 160000u);
    CHECK(gpuCeilingKhz(kBin2, kBin2NoAcd, 9) == 160000u && gpuCeilingKhz(kBin2, 0, 3) == 0);
    Zones z = boardZones();
    for (unsigned i = 0; i < 20; ++i) z.sample(z.tsens[2][1], 106000 + int(i), 100 * i);
    CHECK(z.cdev[kGpu].state == 13);
    z.setMaxState(kGpu, kBin2NoAcd - 1);
    CHECK(z.cdev[kGpu].state == 2);
}

void testXoTrips()
{
    Zones z = boardZones();
    uint64_t ms = 0;
    // The XO thermistor is read every second.
    for (; ms < 60000; ms += 1000) z.sample(z.xo, 87900, ms);
    CHECK(z.cdev[kCpu0].state == 0 && z.cdev[kGpu].state == 0);
    z.sample(z.xo, 88000, ms);
    // 88 C: both clusters a level down, the GPU to at least cooling state 5 (734 MHz on this bin).
    CHECK(z.cdev[kCpu0].state == 1 && z.cdev[kCpu1].state == 1 && z.cdev[kGpu].state == 5);
    CHECK(gpuCeilingKhz(kBin2, 14, z.cdev[kGpu].state) == 734000u);
    // Rising: the next step comes with the 5 s passive poll.
    int t = 88000;
    for (unsigned i = 0; i < 4; ++i) {
        ms += 1000;
        z.sample(z.xo, t += 100, ms);
        CHECK(z.cdev[kCpu0].state == 1);
    }
    ms += 1000;
    z.sample(z.xo, t += 100, ms);
    CHECK(z.cdev[kCpu0].state == 2 && z.cdev[kCpu1].state == 2 && z.cdev[kGpu].state == 6);
    // 90 C is a crossing: evaluated at once, both trips step from the same state.
    ms += 1000;
    z.sample(z.xo, 90000, ms);
    CHECK(z.cdev[kCpu0].state == 3 && z.cdev[kGpu].state == 7);
    CHECK(z.stage() == Stage::Fair);
    ms += 1000;
    z.sample(z.xo, 100000, ms);
    CHECK(z.stage() == Stage::Serious);
    // Below 80 C and falling: both trips are left (88 - 8, 90 - 10).
    ms += 1000;
    z.sample(z.xo, 80000, ms);
    CHECK(z.cdev[kCpu0].state >= 1);
    ms += 1000;
    z.sample(z.xo, 79900, ms);
    CHECK(z.cdev[kCpu0].state == 0 && z.cdev[kCpu1].state == 0 && z.cdev[kGpu].state == 0);
    CHECK(z.stage() == Stage::Nominal);
}

void testHotTripsReport()
{
    Zones z = boardZones();
    z.sample(z.tsens[3][2], 119900, 0);
    CHECK(z.stage() == Stage::Nominal);
    z.sample(z.tsens[3][2], 120000, 100);
    CHECK(z.stage() == Stage::Serious && z.cdev[kCpu0].state == 0);
    z.sample(z.tsens[3][2], 115100, 200);
    CHECK(z.stage() == Stage::Serious);
    z.sample(z.tsens[3][2], 114900, 300);
    CHECK(z.stage() == Stage::Nominal);

    CHECK(iopmThermalWarningLevel(Stage::Nominal) == 0u);
    CHECK(iopmThermalWarningLevel(Stage::Fair) == 5u && iopmThermalWarningLevel(Stage::Serious) == 5u);
    CHECK(iopmThermalWarningLevel(Stage::Critical) == 10u);
    // Warning (100) and Trap (110) start ThermalTrap's sleep and screen trap: never sent.
    for (Stage s : {Stage::Nominal, Stage::Fair, Stage::Serious, Stage::Critical})
        CHECK(iopmThermalWarningLevel(s) < 100u);
}

// Each branch of Linux's get_target_state (gov_step_wise.c), on a 16-level device.
void testStepWiseRules()
{
    Instance fresh, lowered;
    lowered.lower = 5;
    CHECK(stepWiseTarget(fresh, 0, 15, Trend::raising, true) == 1);
    CHECK(stepWiseTarget(fresh, 0, 15, Trend::stable, true) == 1);
    CHECK(stepWiseTarget(lowered, 0, 15, Trend::raising, true) == 5);
    CHECK(stepWiseTarget(fresh, 15, 15, Trend::raising, true) == 15);
    CHECK(stepWiseTarget(fresh, 3, 15, Trend::raising, false) == kNoTarget);
    Instance on;
    on.initialized = true;
    on.target = 4;
    CHECK(stepWiseTarget(on, 4, 15, Trend::raising, true) == 5);
    CHECK(stepWiseTarget(on, 15, 15, Trend::raising, true) == 15);
    CHECK(stepWiseTarget(on, 4, 15, Trend::dropping, true) == 3);
    CHECK(stepWiseTarget(on, 1, 15, Trend::dropping, true) == 1);
    CHECK(stepWiseTarget(on, 0, 15, Trend::dropping, true) == 1);
    CHECK(stepWiseTarget(on, 7, 15, Trend::stable, true) == 4);
    CHECK(stepWiseTarget(on, 4, 15, Trend::dropping, false) == kNoTarget);
    CHECK(stepWiseTarget(on, 4, 15, Trend::raising, false) == 4);
    CHECK(stepWiseTarget(on, 4, 15, Trend::stable, false) == 4);
    lowered.initialized = true;
    CHECK(stepWiseTarget(lowered, 6, 15, Trend::dropping, true) == 6);
    CHECK(stepWiseTarget(lowered, 9, 15, Trend::dropping, true) == 8);
    // A lower bound past the device's levels is its last level.
    CHECK(stepWiseTarget(lowered, 0, 2, Trend::raising, true) == 2);
    CHECK(stepWiseTarget(fresh, 0, 0, Trend::raising, true) == 0);
}

// The zones and their bindings, as the trees describe them.
void testZoneBindings()
{
    const Zones z;
    CHECK(z.tsens[0][0].hasHot && !z.tsens[0][0].passiveCount);        // aoss0
    CHECK(z.tsens[0][1].passiveCount == 1 && z.tsens[0][1].instances[0][0].cdev == kCpu0);
    CHECK(z.tsens[0][12].passiveCount == 1 && z.tsens[0][12].hasHot);
    CHECK(z.tsens[0][12].instances[0][1].cdev == kCdevs);
    CHECK(z.tsens[0][13].hasHot && !z.tsens[0][13].passiveCount);      // cpuss-0-0
    CHECK(z.tsens[1][1].passiveCount == 1 && z.tsens[1][1].instances[0][0].cdev == kCpu1);
    CHECK(z.tsens[1][4].passiveCount == 1 && z.tsens[1][5].passiveCount == 0);
    CHECK(z.tsens[0][1].passive[0].milliC == 118000 && z.tsens[0][1].passive[0].hystMilliC == 8000);
    CHECK(z.tsens[0][1].pollMs == 250 && z.tsens[1][4].pollMs == 250);
    CHECK(!z.tsens[2][1].hasHot && !z.tsens[2][8].hasHot);              // gpuss0, gpuss7
    CHECK(z.tsens[2][1].instances[0][0].cdev == kGpu && z.tsens[2][8].instances[0][0].cdev == kGpu);
    CHECK(z.tsens[2][1].passive[0].milliC == 105000 && z.tsens[2][1].passive[0].hystMilliC == 5000);
    CHECK(z.tsens[2][9].hasHot && !z.tsens[2][9].passiveCount);         // modem0
    CHECK(z.tsens[3][8].hasHot && !z.tsens[3][8].passiveCount);
    CHECK(z.tsens[0][1].hot.milliC == 120000 && z.tsens[0][1].hot.hystMilliC == 5000);
    CHECK(z.xo.passiveCount == 2 && z.xo.pollMs == 5000);
    CHECK(z.xo.instances[0][0].cdev == kCpu0 && z.xo.instances[0][1].cdev == kCpu1);
    CHECK(z.xo.instances[0][2].cdev == kGpu && z.xo.instances[0][2].lower == 5);
    CHECK(z.xo.instances[1][2].cdev == kCdevs);
    CHECK(z.xo.hasHot && z.xo.hot.milliC == 100000 && z.xo.hot.hystMilliC == 0);
}

// Cooling state n is the n-th level below the top (devfreq and cpufreq cooling).
void testCoolingStateLevels()
{
    const uint32_t bin[14] = {1100000, 1050000, 967000, 900000, 832000, 734000, 660000,
                              607000, 525000, 443000, 389000, 342000, 222000, 160000};
    CHECK(gpuCeilingKhz(kBin2, 14, 0) == 0);
    for (unsigned s = 1; s < 14; ++s) CHECK(gpuCeilingKhz(kBin2, 14, s) == bin[s]);
    CHECK(gpuCeilingKhz(kBin2, 14, 20) == 160000u);
    CHECK(gpuCeilingKhz(kBin2 + 1, 13, 0) == 0 && gpuCeilingKhz(kBin2 + 1, 13, 12) == 222000u);
    CHECK(gpuCeilingKhz(kBin2, 13, 1) == 967000u);

    const scmi::Domain perf = makeDomain(kPerfOpps);
    CHECK(cpuCeilingLevel(perf, 0) == 15u && cpuCeilingLevel(perf, 1) == 14u);
    CHECK(cpuCeilingLevel(perf, 15) == 0u && cpuCeilingLevel(perf, 40) == 0u);
    CHECK(cpuCeilingLevel(scmi::Domain{}, 3) == 0u);
    CHECK(cpuSpeedLimitPercent(3532800u, 3532800u) == 100u);
    CHECK(cpuSpeedLimitPercent(perf.levels[14].khz, perf.levels[15].khz) == 94u);
    CHECK(cpuSpeedLimitPercent(384000u, 3532800u) == 11u);
    CHECK(cpuSpeedLimitPercent(1u, 3532800u) == 1u && cpuSpeedLimitPercent(5u, 0u) == 100u);
}

// A zone that has not been read, or a sensor that stops reading, changes nothing.
void testMissingReadings()
{
    Zones z = boardZones();
    CHECK(z.stage() == Stage::Nominal && !z.tsens[0][1].seen);
    z.sample(z.tsens[0][1], 119000, 0);
    CHECK(z.cdev[kCpu0].state == 1);
    for (uint64_t ms = 100; ms < 10000; ms += 100) z.sample(z.tsens[0][2], 60000, ms);
    CHECK(z.cdev[kCpu0].state == 1 && z.tsens[0][1].passiveState[0].reached);
    z.sample(z.tsens[0][1], 119500, 10000);
    CHECK(z.cdev[kCpu0].state == 2);
}

void testGpuVoteFailures()
{
    GpuVote slot;
    bool online = false;
    unsigned checks = 0, votes = 0, requiredKhz = 0;
    auto vote = [&](unsigned) { ++votes; return online; };
    auto parkIfAbove = [&](unsigned required) {
        ++checks;
        requiredKhz = required;
    };
    slot.update(525000, 0, vote, parkIfAbove);
    CHECK(votes == 1 && !checks && !slot.acceptedKhz);
    slot.update(160000, 160000, vote, parkIfAbove);
    CHECK(votes == 2 && checks == 1 && requiredKhz == 160000 && !slot.acceptedKhz);
    online = true;  // GPU service starts after the emergency park found no live DCVS.
    slot.update(160000, 160000, vote, parkIfAbove);
    CHECK(slot.acceptedKhz == 160000 && votes == 3);
    online = false;
    slot.update(734000, 734000, vote, parkIfAbove);
    CHECK(checks == 2 && slot.acceptedKhz == 160000 && requiredKhz == 734000);
    slot.update(0, 0, vote, parkIfAbove);
    CHECK(slot.acceptedKhz == 160000);
    online = true;
    slot.update(0, 0, vote, parkIfAbove);
    slot.update(0, 0, vote, parkIfAbove);
    CHECK(votes == 6 && checks == 2 && !slot.acceptedKhz);
    online = false;
    slot.update(734000, 734000, vote, parkIfAbove);
    CHECK(checks == 3 && requiredKhz == 734000);
}

void testMultiThreadContinuityAndSubordinateInteractiveFloor()
{
    const scmi::Domain perf = makeDomain(kPerfOpps);
    const uint32_t maxKhz = perf.levels[15].khz;
    constexpr uint64_t kUs = 192ULL;

    governor::Tracker tr;
    tr.halfLife = 32000ULL * kUs;
    tr.base = 0;

    // 4 short pipeline threads (WindowServer, Metal encoder, IPC worker, driver workloop) rotating on CPU 0
    // every 400 us with zero idle time. Each individual thread only runs 25% of wall time (~0.25 PELT),
    // which previously dropped core.slot on every contextSwitch and starved CPU->GPU submission!
    governor::ThreadLoad pipeline[4]{};
    uint64_t now = 1000ULL * kUs;
    uint32_t curKhz = perf.levels[4].khz;   // start low (1.15 GHz)
    tr.contextSwitch(0, now, nullptr, &pipeline[0], curKhz, maxKhz);
    for (unsigned step = 1; step <= 400; ++step) {
        now += 400ULL * kUs;   // 400 us slice -> 160 ms total continuous 4-thread handoff
        governor::ThreadLoad *off = &pipeline[(step - 1) % 4];
        governor::ThreadLoad *on = &pipeline[step % 4];
        tr.contextSwitch(0, now, off, on, curKhz, maxKhz);
        const uint32_t req = tr.domainDemandKhz(1ULL << 0, now, curKhz, maxKhz);
        curKhz = perf.levels[scmi::slowestAtLeast(perf, req)].khz;
    }
    // Individual thread PELT is ~25%, yet per-CPU runqueue continuity drives the domain to 100% max OPP!
    CHECK(pipeline[0].util < (governor::kUtilOne * 40) / 100);
    CHECK(curKhz == maxKhz);

    // Interactive burst floor test on CPU 1: two short threads briefly hand off (total busy < 1.2 ms),
    // activating the ~1.69 GHz interactive floor even before PELT builds high utilization.
    governor::ThreadLoad uiA{}, uiB{};
    // Pre-age both threads so their individual PELT utilization is near zero (< 5%).
    uiA.stamp = 100ULL * kUs;
    uiA.util = governor::kUtilOne / 32;
    uiA.fiUtil = governor::kUtilOne / 32;
    uiB.stamp = 100ULL * kUs;
    uiB.util = governor::kUtilOne / 32;
    uiB.fiUtil = governor::kUtilOne / 32;

    uint64_t t1 = 500000ULL * kUs;
    const uint32_t lowCur = perf.levels[0].khz;   // 384 MHz
    tr.contextSwitch(1, t1, nullptr, &uiA, lowCur, maxKhz);
    t1 += 200ULL * kUs;
    tr.contextSwitch(1, t1, &uiA, &uiB, lowCur, maxKhz);
    t1 += 200ULL * kUs;
    tr.contextSwitch(1, t1, &uiB, &uiA, lowCur, maxKhz);

    CHECK(tr.coreInteractiveFloorKhz(1, t1) == governor::kInteractiveFloorKhz);
    const uint32_t boostedReq = tr.domainDemandKhz(1ULL << 1, t1, lowCur, maxKhz);
    CHECK(boostedReq >= governor::kInteractiveFloorKhz);

    // Thermal ceiling strictly dominates interactive floor!
    CHECK(tr.domainDemandKhz(1ULL << 1, t1, lowCur, maxKhz, 1152000u) == 1152000u);
    CHECK(tr.domainDemandKhz(1ULL << 1, t1, lowCur, maxKhz, 384000u) == 384000u);
    CHECK(governor::effectiveTargetKhz(960000u, 2400000u, governor::kInteractiveFloorKhz) == 960000u);
    CHECK(governor::effectiveTargetKhz(2400000u, 748800u, governor::kInteractiveFloorKhz) ==
          governor::kInteractiveFloorKhz);

    // Enter idle and let 300 ms pass: interactive floor decays to 0 and Perf drops back to 384 MHz minimum OPP!
    t1 += 100ULL * kUs;
    tr.contextSwitch(1, t1, &uiA, nullptr, lowCur, maxKhz);
    const uint64_t idleLater = t1 + 300000ULL * kUs;
    CHECK(tr.coreInteractiveFloorKhz(1, idleLater) == 0u);
    const uint32_t idleReq = tr.domainDemandKhz(1ULL << 1, idleLater, lowCur, maxKhz);
    CHECK(scmi::slowestAtLeast(perf, idleReq) == 0u);
    CHECK(perf.levels[scmi::slowestAtLeast(perf, idleReq)].khz == 384000u);
}

// Low Power Mode: the lower of its ceiling and the user's cap*_khz, rounded down to each domain's levels; a saturated core and
// the input boost both stay under it; off, the user's cap alone (0: the top level).
void testLowPowerCap()
{
    using governor::effectiveCapKhz;
    using governor::kLowPowerCapPerfKhz;
    using governor::kLowPowerCapPrimeKhz;
    using governor::kPrimeDefaultCapKhz;
    CHECK(effectiveCapKhz(0, true, 0) == kLowPowerCapPerfKhz);
    CHECK(effectiveCapKhz(3072000, true, 0) == kLowPowerCapPerfKhz);
    CHECK(effectiveCapKhz(1785600, true, 0) == 1785600u);
    CHECK(effectiveCapKhz(kPrimeDefaultCapKhz, true, 1) == kLowPowerCapPrimeKhz);
    CHECK(effectiveCapKhz(kPrimeDefaultCapKhz, false, 1) == kPrimeDefaultCapKhz);
    CHECK(effectiveCapKhz(0, false, 0) == 0u);
    CHECK(effectiveCapKhz(3072000, false, 0) == 3072000u);

    const scmi::Domain perf = makeDomain(kPerfOpps), prime = makeDomain(kPrimeOpps);
    const unsigned perfCap = scmi::fastestAtMost(perf, effectiveCapKhz(0, true, 0));
    const unsigned primeCap = scmi::fastestAtMost(prime, effectiveCapKhz(kPrimeDefaultCapKhz, true, 1));
    const unsigned primeDefault = scmi::fastestAtMost(prime, effectiveCapKhz(kPrimeDefaultCapKhz, false, 1));
    CHECK(perf.levels[perfCap].khz == 1996800u && prime.levels[primeCap].khz == 2246400u);
    CHECK(prime.levels[primeDefault].khz == 3801600u);  // OPP 13, nearest hardware OPP to 3.7 GHz
    CHECK(scmi::fastestAtMost(prime, effectiveCapKhz(1785600, true, 1)) == 3u);

    constexpr uint64_t kUs = 192ULL;
    governor::Tracker tr;
    tr.halfLife = 32000ULL * kUs;
    governor::ThreadLoad busy{};
    uint64_t now = 1000ULL * kUs;
    tr.contextSwitch(6, now, nullptr, &busy, kPrimeOpps[0], kPrimeOpps[15]);
    now += 200000ULL * kUs;
    CHECK(tr.liveKhz(6, now, kPrimeOpps[0], kPrimeOpps[15]) == kPrimeOpps[15]);
    CHECK(tr.domainDemandKhz(1ULL << 6, now, kPrimeOpps[0], kPrimeOpps[15], prime.levels[primeCap].khz, 1) == 2246400u);
    CHECK(tr.domainDemandKhz(1ULL << 6, now, kPrimeOpps[0], kPrimeOpps[15], prime.levels[primeDefault].khz, 1) ==
          3801600u);

    tr.boostInput(now, 120000ULL * kUs);
    // Input boost applies to Perf only (1.9968 GHz == Perf LPM cap, center of 1.9-2.1 GHz sweet spot).
    CHECK(tr.domainDemandKhz(1ULL << 0, now, kPerfOpps[0], kPerfOpps[15], perf.levels[perfCap].khz, 0) ==
          governor::kInputBoostFloorPerfKhz);
    CHECK(governor::boostTargetKhz(1) == 0u);
    CHECK(tr.domainDemandKhz(1ULL << 0, now, kPerfOpps[0], kPerfOpps[15], 1785600u, 0) == 1785600u);
    governor::SchedutilDomain ds;
    ds.maxLevel = perfCap;
    CHECK(perf.levels[ds.clampLevel(scmi::slowestAtLeast(perf, governor::boostTargetKhz(0)))].khz ==
          governor::kInputBoostFloorPerfKhz);
    ds.maxLevel = 5;
    CHECK(perf.levels[ds.clampLevel(scmi::slowestAtLeast(perf, governor::boostTargetKhz(0)))].khz ==
          perf.levels[5].khz);
}

void testDualClusterDvfsAndPrimePeakGate()
{
    const scmi::Domain perf = makeDomain(kPerfOpps), prime = makeDomain(kPrimeOpps);
    constexpr uint64_t kUs = 192ULL;

    governor::Tracker tr;
    tr.halfLife = uint64_t(governor::kPeltHalfLifeMs) * 1000ULL * kUs;
    tr.perfPeakHoldAbs = uint64_t(governor::kPerfPeakHoldMs) * 1000ULL * kUs;
    tr.primePeakHoldAbs = uint64_t(governor::kPrimePeakHoldMs) * 1000ULL * kUs;
    tr.base = 0;

    // 1. Newly seen thread starts at 25% util for NONUI/background, 50% for interactive/UI/launch bursts.
    governor::ThreadLoad freshBg{}, freshUi{};
    uint64_t now = 10000ULL * kUs;
    tr.contextSwitch(0, now, nullptr, &freshBg, kPerfOpps[0], kPerfOpps[15], true, 0, false, governor::kFastPeakNone);
    CHECK(freshBg.util == governor::kInitUtil && freshBg.fiUtil == governor::kInitUtil);
    const uint32_t freshReq = tr.domainDemandKhz(1ULL << 0, now, kPerfOpps[0], kPerfOpps[15], 0, 0);
    CHECK(perf.levels[scmi::slowestAtLeast(perf, freshReq)].khz <= 1363200u);

    tr.contextSwitch(1, now, nullptr, &freshUi, kPerfOpps[8], kPerfOpps[15], true, 0, true, governor::kFastPeakPerf);
    CHECK(freshUi.util == governor::kInitUtilInteractive && freshUi.fiUtil == governor::kInitUtilInteractive);
    const uint32_t uiReq = tr.domainDemandKhz(1ULL << 1, now, kPerfOpps[8], kPerfOpps[15], 0, 0);
    CHECK(perf.levels[scmi::slowestAtLeast(perf, uiReq)].khz >= 2227200u);

    // 1b. Two-stage Perf sweet-spot gate: short non-interactive burst (< 16 ms) stays in 1.9-2.1 GHz sweet spot
    //     (1.9968 GHz, OPP 8), while sustained heavy load (>= 16 ms) unlocks 3.5328 GHz.
    uint64_t tPerf = 120000ULL * kUs;
    governor::ThreadLoad perfBurst{tPerf, governor::kUtilOne * 92 / 100, governor::kUtilOne * 55 / 100, 0, 0};
    tr.contextSwitch(2, tPerf, nullptr, &perfBurst, kPerfOpps[8], kPerfOpps[15], true, 0, false,
                     governor::kFastPeakNone);
    CHECK(tr.liveKhz(2, tPerf + 10000ULL * kUs, kPerfOpps[8], kPerfOpps[15], 0) == governor::kPerfHispeedKhz);
    CHECK(tr.liveKhz(2, tPerf + 16000ULL * kUs, kPerfOpps[8], kPerfOpps[15], 0) == kPerfOpps[15]);
    CHECK(perf.levels[scmi::slowestAtLeast(perf, governor::kPerfHispeedKhz)].khz == 1996800u);

    // 1c. Sustained BACKGROUND/UTILITY load stays in Perf's 1.9968 GHz sweet spot even after 200 ms,
    //     while a foreground thread on another Perf core still scales Perf freely to 3.5328 GHz uncapped.
    governor::ThreadLoad bgHeavy{tPerf, governor::kUtilOne * 95 / 100, governor::kUtilOne * 55 / 100, 0, 0};
    tr.contextSwitch(3, tPerf, nullptr, &bgHeavy, kPerfOpps[8], kPerfOpps[15], false, 0, false,
                     governor::kFastPeakNone, true);
    CHECK(tr.liveKhz(3, tPerf + 200000ULL * kUs, kPerfOpps[8], kPerfOpps[15], 0) == governor::kPerfHispeedKhz);
    CHECK(tr.domainDemandKhz((1ULL << 2) | (1ULL << 3), tPerf + 200000ULL * kUs, kPerfOpps[8], kPerfOpps[15], 0, 0) ==
          kPerfOpps[15]);

    // 1d. Unified dual-cluster DVFS table (kClusterConfig) matches measured SM8750 OPPs & ceilings.
    CHECK(governor::kClusterConfig[0].hispeedKhz == 1996800u &&
          governor::kClusterConfig[0].peakHoldMs == 16u &&
          governor::kClusterConfig[0].defaultCapKhz == 0u &&
          governor::kClusterConfig[0].lowPowerCapKhz == 1996800u &&
          governor::kClusterConfig[0].targetPermille == 800u);
    CHECK(governor::kClusterConfig[1].hispeedKhz == 2649600u &&
          governor::kClusterConfig[1].peakHoldMs == 32u &&
          governor::kClusterConfig[1].defaultCapKhz == 3801600u &&
          governor::kClusterConfig[1].lowPowerCapKhz == 2246400u &&
          governor::kClusterConfig[1].targetPermille == 850u);

    // 1e. 12 ms background high-frequency inheritance cap:
    //     - High-load FG -> BG inherits 3.5328 GHz for < 12 ms, then clamps strictly to 1.9968 GHz at >= 12 ms.
    //     - BG -> BG does NOT renew the 12 ms window.
    //     - Idle -> BG clamps immediately to 1.9968 GHz even with fi == 100%.
    //     - Sibling FG core on Perf clears/bypasses BG cap and still scales Perf to 3.5328 GHz.
    tr.bgInheritAbs = uint64_t(governor::kBgInheritMs) * 1000ULL * kUs;
    uint64_t tBg = 260000ULL * kUs;
    governor::ThreadLoad fgHot{tBg, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, 0};
    governor::ThreadLoad bg1{tBg, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, 0};
    governor::ThreadLoad bg2{tBg, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, 0};
    governor::ThreadLoad bgIdle{tBg, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, 0};
    tr.contextSwitch(4, tBg, nullptr, &fgHot, kPerfOpps[15], kPerfOpps[15], true, 0, false,
                     governor::kFastPeakPerf, false);
    tBg += 1000ULL * kUs;
    tr.contextSwitch(4, tBg, &fgHot, &bg1, kPerfOpps[15], kPerfOpps[15], false, 0, false,
                     governor::kFastPeakNone, true);
    CHECK(tr.liveKhz(4, tBg + 5000ULL * kUs, kPerfOpps[15], kPerfOpps[15], 0) == kPerfOpps[15]);
    // BG -> BG at +8 ms must NOT renew the 12 ms deadline (still expires at tBg + 12 ms).
    tr.contextSwitch(4, tBg + 8000ULL * kUs, &bg1, &bg2, kPerfOpps[15], kPerfOpps[15], false, 0, false,
                     governor::kFastPeakNone, true);
    CHECK(tr.liveKhz(4, tBg + 11000ULL * kUs, kPerfOpps[15], kPerfOpps[15], 0) == kPerfOpps[15]);
    CHECK(tr.liveKhz(4, tBg + 12000ULL * kUs, kPerfOpps[15], kPerfOpps[15], 0) == governor::kPerfHispeedKhz);
    CHECK(tr.domainDemandKhz(1ULL << 4, tBg + 12000ULL * kUs, kPerfOpps[15], kPerfOpps[15], 0, 0) ==
          governor::kPerfHispeedKhz);
    // Idle -> BG clamps immediately on core 5 even with fi == 100%.
    tr.contextSwitch(5, tBg, nullptr, &bgIdle, kPerfOpps[15], kPerfOpps[15], false, 0, false,
                     governor::kFastPeakNone, true);
    CHECK(tr.liveKhz(5, tBg + 100ULL * kUs, kPerfOpps[15], kPerfOpps[15], 0) == governor::kPerfHispeedKhz);
    // Foreground core 2 still lifts the Perf domain to 3.5328 GHz alongside capped BG cores 4 & 5.
    CHECK(tr.domainDemandKhz((1ULL << 2) | (1ULL << 4) | (1ULL << 5), tBg + 12000ULL * kUs,
                             kPerfOpps[15], kPerfOpps[15], 0, 0) == kPerfOpps[15]);
    // Switching core 4 back to foreground clears lowQosCap / bgInheritUntil immediately.
    tr.contextSwitch(4, tBg + 13000ULL * kUs, &bg2, &fgHot, kPerfOpps[8], kPerfOpps[15], true, 0, false,
                     governor::kFastPeakPerf, false);
    CHECK(tr.cores[4].lowQosCap == 0 && tr.cores[4].bgInheritUntil == 0ULL);
    CHECK(tr.liveKhz(4, tBg + 13000ULL * kUs, kPerfOpps[8], kPerfOpps[15], 0) == kPerfOpps[15]);

    // 1f. Core-load-based Perf cluster busy detection (avg >= 75% AND >= 4 cores >= 80%, idle = 0).
    governor::Tracker trSum;
    trSum.halfLife = uint64_t(governor::kPeltHalfLifeMs) * 1000ULL * kUs;
    trSum.base = 0;
    const uint64_t perfMask6 = 0x3fULL;
    uint64_t tSum = 50000ULL * kUs;
    governor::ThreadLoad loaders[6]{};
    for (unsigned i = 0; i < 6; ++i) loaders[i] = {tSum, governor::kUtilOne * 92 / 100, governor::kUtilOne * 92 / 100, 0, 0};
    // 1 busy core, 5 idle -> avg ~153‰, busyCores = 1 -> NOT busy.
    trSum.contextSwitch(0, tSum, nullptr, &loaders[0], kPerfOpps[15], kPerfOpps[15]);
    auto s1 = trSum.domainLoadSummary(perfMask6, tSum);
    CHECK(s1.totalCores == 6 && s1.busyCores == 1 && s1.avgPermille < governor::kPerfClusterBusyAvgPermille);
    // 4 busy cores (92%), 2 idle -> busyCores = 4 but avg ~613‰ < 750‰ -> NOT busy.
    for (unsigned i = 1; i < 4; ++i) trSum.contextSwitch(i, tSum, nullptr, &loaders[i], kPerfOpps[15], kPerfOpps[15]);
    auto s4Idle = trSum.domainLoadSummary(perfMask6, tSum);
    CHECK(s4Idle.busyCores == 4 && s4Idle.avgPermille < governor::kPerfClusterBusyAvgPermille);
    // Add 2 cores at 50% -> 4*920 + 2*500 = 4680 / 6 = 780‰ >= 750‰ AND busyCores = 4 >= 4 -> BUSY!
    for (unsigned i = 4; i < 6; ++i) {
        loaders[i] = {tSum, governor::kUtilOne / 2, governor::kUtilOne / 2, 0, 0};
        trSum.contextSwitch(i, tSum, nullptr, &loaders[i], kPerfOpps[15], kPerfOpps[15]);
    }
    auto sBusy = trSum.domainLoadSummary(perfMask6, tSum);
    CHECK(sBusy.busyCores == 4 && sBusy.avgPermille >= governor::kPerfClusterBusyAvgPermille);

    // 2. Interactive burst floor applies to Perf (domain 0) ONLY, never to Prime (domain 1).
    governor::ThreadLoad a{100ULL * kUs, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad b{100ULL * kUs, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    uint64_t tp = 500000ULL * kUs;
    tr.contextSwitch(6, tp, nullptr, &a, kPrimeOpps[0], kPrimeOpps[15]);
    tp += 200ULL * kUs;
    tr.contextSwitch(6, tp, &a, &b, kPrimeOpps[0], kPrimeOpps[15]);
    tp += 200ULL * kUs;
    tr.contextSwitch(6, tp, &b, &a, kPrimeOpps[0], kPrimeOpps[15]);
    CHECK(tr.domainDemandKhz(1ULL << 6, tp, kPrimeOpps[0], kPrimeOpps[15], 0, 1) < governor::kInteractiveFloorKhz);

    // 3. Prime uses tighter 85% targetPermille than Perf's 80% targetPermille.
    const uint64_t tMid = tp + 1000ULL * kUs;
    governor::ThreadLoad mid{tMid, governor::kUtilOne / 2, governor::kUtilOne / 2, 0, 0};
    tr.contextSwitch(6, tMid, nullptr, &mid, kPrimeOpps[6], kPrimeOpps[15], true, 0, false,
                     governor::kFastPeakPerf | governor::kFastPeakPrime);
    const uint32_t primeMid = tr.liveKhz(6, tMid, kPrimeOpps[6], kPrimeOpps[15], 1);
    const uint32_t perfEquiv = tr.liveKhz(6, tMid, kPrimeOpps[6], kPrimeOpps[15], 0);
    CHECK(primeMid < perfEquiv);

    // 4. Two-stage Prime sweet-spot gate: short heavy burst (< 32 ms) caps in the 2.5-2.7 GHz sweet spot
    //    (2.6496 GHz, OPP 7); sustained heavy load (>= 32 ms) unlocks up to ceiling (default 3.8016 GHz).
    uint64_t tb = 900000ULL * kUs;
    governor::ThreadLoad burst{tb, governor::kUtilOne * 95 / 100, governor::kUtilOne * 60 / 100, 0, 0};
    tr.contextSwitch(7, tb, nullptr, &burst, kPrimeOpps[7], kPrimeOpps[15]);
    CHECK(tr.liveKhz(7, tb + 10000ULL * kUs, kPrimeOpps[7], kPrimeOpps[15], 1) == governor::kPrimeHispeedKhz);
    CHECK(tr.liveKhz(7, tb + 31000ULL * kUs, kPrimeOpps[7], kPrimeOpps[15], 1) == governor::kPrimeHispeedKhz);
    CHECK(tr.liveKhz(7, tb + 32000ULL * kUs, kPrimeOpps[7], kPrimeOpps[15], 1) == kPrimeOpps[15]);
    CHECK(tr.domainDemandKhz(1ULL << 7, tb + 32000ULL * kUs, kPrimeOpps[7], kPrimeOpps[15],
                             governor::kPrimeDefaultCapKhz, 1) == 3801600u);
    // Entering idle resets the gate immediately so the next short burst starts in the 2.65 GHz sweet spot again.
    tr.contextSwitch(7, tb + 33000ULL * kUs, &burst, nullptr, kPrimeOpps[13], kPrimeOpps[15]);
    CHECK(tr.cores[7].highLoadSince == 0ULL);
    governor::ThreadLoad short2{tb + 40000ULL * kUs, governor::kUtilOne * 95 / 100, governor::kUtilOne * 60 / 100, 0, 0};
    tr.contextSwitch(7, tb + 40000ULL * kUs, nullptr, &short2, kPrimeOpps[7], kPrimeOpps[15]);
    CHECK(tr.liveKhz(7, tb + 45000ULL * kUs, kPrimeOpps[7], kPrimeOpps[15], 1) == governor::kPrimeHispeedKhz);
    CHECK(prime.levels[scmi::slowestAtLeast(prime, governor::kPrimeHispeedKhz)].khz == 2649600u);

    // 5. Fast-peak track (UI_APP cold launch, Critical compositor, Game Mode, Realtime) unlocks ceiling
    //    immediately without waiting 32 ms, while releasing idle clears fastPeak cleanly.
    governor::ThreadLoad launch{tb + 50000ULL * kUs, governor::kUtilOne * 92 / 100, governor::kUtilOne * 60 / 100, 0, 0};
    tr.contextSwitch(7, tb + 50000ULL * kUs, nullptr, &launch, kPrimeOpps[7], kPrimeOpps[15], true, 0, true,
                     governor::kFastPeakPerf | governor::kFastPeakPrime);
    CHECK(tr.liveKhz(7, tb + 52000ULL * kUs, kPrimeOpps[7], kPrimeOpps[15], 1) == kPrimeOpps[15]);
    // Prime saturation check: core 7 alone is busy while core 6 is idle -> not saturated;
    // once both Prime cores (6 and 7) are running heavy -> saturated.
    const uint64_t primeMask = (1ULL << 6) | (1ULL << 7);
    tr.contextSwitch(6, tb + 51000ULL * kUs, nullptr, nullptr, kPrimeOpps[7], kPrimeOpps[15]);
    CHECK(!tr.domainAllCoresBusy(primeMask, tb + 52000ULL * kUs));
    governor::ThreadLoad busy6{tb + 52000ULL * kUs, governor::kUtilOne * 90 / 100, governor::kUtilOne * 90 / 100, 0, 0};
    tr.contextSwitch(6, tb + 52000ULL * kUs, nullptr, &busy6, kPrimeOpps[7], kPrimeOpps[15]);
    CHECK(tr.domainAllCoresBusy(primeMask, tb + 52500ULL * kUs));
    tr.contextSwitch(7, tb + 53000ULL * kUs, &launch, nullptr, kPrimeOpps[13], kPrimeOpps[15]);
    CHECK(tr.cores[7].fastPeak == governor::kFastPeakNone && !tr.domainAllCoresBusy(primeMask, tb + 53000ULL * kUs));

    // 6. CoreLoad cacheline alignment, Prime establishedPeak under cap1 (3.8016 GHz), mid-heavy FG->BG
    //    12 ms inheritance, explicit 2 ms/1 ms burst thresholds at 16 ms PELT, and cross-cluster rescaling.
    static_assert(alignof(governor::CoreLoad) >= 64, "CoreLoad must be cacheline-aligned");

    // 6a. Prime establishedPeak scales against effective cap (3.8016 GHz -> 90% = 3.421 GHz -> ~79.2% of 4.32 GHz).
    const uint64_t tCap = tb + 80000ULL * kUs;
    governor::ThreadLoad primeEst{tCap, governor::kUtilOne * 95 / 100, governor::kUtilOne * 83 / 100,
                                  governor::kUtilOne * 83 / 100, kPrimeOpps[15]};
    tr.contextSwitch(7, tCap, nullptr, &primeEst, kPrimeOpps[13], kPrimeOpps[15]);
    // Without effMaxKhz (4.32 GHz ref), 83% < 90% holds at 2.65 GHz; with cap1=3.8016 GHz ref, unlocks 3.8016 GHz!
    CHECK(tr.liveKhz(7, tCap + 5000ULL * kUs, kPrimeOpps[13], kPrimeOpps[15], 1) == governor::kPrimeHispeedKhz);
    CHECK(tr.domainDemandKhz(1ULL << 7, tCap + 5000ULL * kUs, kPrimeOpps[13], kPrimeOpps[15],
                             governor::kPrimeDefaultCapKhz, 1) == 3801600u);

    // 6b. Mid-heavy foreground (wall >= 85%, fi = 65% < 90%, sustained >= 16 ms) -> BG inherits > 1.9968 GHz
    //     for < 12 ms via allowBgInherit on sustainedCsw, then clamps to 1.9968 GHz at >= 12 ms.
    const uint64_t tMidBg = tCap + 30000ULL * kUs;
    governor::ThreadLoad midFg{tMidBg, governor::kUtilOne * 92 / 100, governor::kUtilOne * 65 / 100, 0, kPerfOpps[15]};
    governor::ThreadLoad midBg{tMidBg, governor::kUtilOne * 92 / 100, governor::kUtilOne * 65 / 100, 0, kPerfOpps[15]};
    tr.contextSwitch(2, tMidBg, nullptr, &midFg, kPerfOpps[12], kPerfOpps[15], true, 0, false,
                     governor::kFastPeakNone, false);
    tr.contextSwitch(2, tMidBg + 20000ULL * kUs, &midFg, &midBg, kPerfOpps[12], kPerfOpps[15], false, 0, false,
                     governor::kFastPeakNone, true);
    CHECK(tr.liveKhz(2, tMidBg + 25000ULL * kUs, kPerfOpps[12], kPerfOpps[15], 0) > governor::kPerfHispeedKhz);
    CHECK(tr.liveKhz(2, tMidBg + 32000ULL * kUs, kPerfOpps[12], kPerfOpps[15], 0) == governor::kPerfHispeedKhz);

    // 6c. Explicit 2 ms idle-clear and 1 ms rapid-wake thresholds at 16 ms PELT half-life.
    governor::Tracker trBurst;
    trBurst.halfLife = uint64_t(governor::kPeltHalfLifeMs) * 1000ULL * kUs;
    trBurst.burstClearAbs = uint64_t(governor::kBurstIdleClearMs) * 1000ULL * kUs;
    trBurst.rapidWakeAbs = uint64_t(governor::kRapidWakeMs) * 1000ULL * kUs;
    trBurst.base = 0;
    uint64_t tB = 100000ULL * kUs;
    governor::ThreadLoad buA{tB, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    trBurst.contextSwitch(0, tB, nullptr, &buA, kPerfOpps[0], kPerfOpps[15]);
    tB += 200ULL * kUs;
    trBurst.contextSwitch(0, tB, &buA, nullptr, kPerfOpps[0], kPerfOpps[15]);
    tB += 800ULL * kUs;  // 0.8 ms < 1 ms -> rapid wake boost applies
    trBurst.contextSwitch(0, tB, nullptr, &buA, kPerfOpps[0], kPerfOpps[15]);
    CHECK((trBurst.cores[0].burstSlot & 2047u) >= governor::kRapidWakeBoost);
    tB += 200ULL * kUs;
    trBurst.contextSwitch(0, tB, &buA, nullptr, kPerfOpps[0], kPerfOpps[15]);
    tB += 1500ULL * kUs;  // 1.5 ms < 2 ms -> decayed but NOT cleared to zero
    trBurst.contextSwitch(0, tB, nullptr, &buA, kPerfOpps[0], kPerfOpps[15]);
    CHECK((trBurst.cores[0].burstSlot & 2047u) > 0u);
    tB += 200ULL * kUs;
    trBurst.contextSwitch(0, tB, &buA, nullptr, kPerfOpps[0], kPerfOpps[15]);
    tB += 2200ULL * kUs;  // 2.2 ms >= 2 ms -> cleared to zero
    trBurst.contextSwitch(0, tB, nullptr, &buA, kPerfOpps[0], kPerfOpps[15]);
    CHECK((trBurst.cores[0].burstSlot & 2047u) == 0u);

    // 6d. Cross-cluster capacity rescaling (Perf 3.5328 GHz <-> Prime 4.32 GHz).
    governor::ThreadLoad mig{tB, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, kPerfOpps[15]};
    trBurst.contextSwitch(6, tB, nullptr, &mig, kPrimeOpps[7], kPrimeOpps[15]);
    // 1.0 * 3532800 / 4320000 = 0.8178 (no overshoot to 1.0 on Prime).
    CHECK(mig.lastMaxKhz == kPrimeOpps[15] && mig.fiUtil < governor::kUtilOne * 85 / 100 &&
          mig.fiUtil > governor::kUtilOne * 78 / 100);
    mig.fiUtil = governor::kUtilOne * 60 / 100;
    mig.fiEst = mig.fiUtil;
    trBurst.contextSwitch(1, tB, nullptr, &mig, kPerfOpps[8], kPerfOpps[15]);
    // 0.60 * 4320000 / 3532800 = 0.7337 (no undershoot back on Perf).
    CHECK(mig.lastMaxKhz == kPerfOpps[15] && mig.fiUtil > governor::kUtilOne * 70 / 100 &&
          mig.fiUtil < governor::kUtilOne * 77 / 100);
}

void testClusterPolicyStateMachine()
{
    using namespace cluster;
    CHECK(primePolicyFor(false, 0, 0) == PrimePolicy::Normal);
    CHECK(primePolicyFor(false, 1, 0) == PrimePolicy::ThermalTrim);
    CHECK(primePolicyFor(false, 0, 2) == PrimePolicy::ThermalTrim);
    CHECK(primePolicyFor(false, 2, 0) == PrimePolicy::LowPower);
    CHECK(primePolicyFor(true, 0, 0) == PrimePolicy::LowPower);

    ClusterPolicy pol;
    uint64_t appWord = 0, vmWord = 0, critWord = 0;
    CHECK(pol.onInit(&appWord, 50, kTgFlagUiApp, sizeof(appWord), 1000) == Recommendation::E);
    CHECK(pol.onInit(&vmWord, kTgIdVm, 0, sizeof(vmWord), 1000) == Recommendation::E);
    CHECK(pol.onInit(&critWord, 51, kTgFlagCritical, sizeof(critWord), 1000) == Recommendation::E);
    // Rejects undersized machine_data buffer cleanly.
    CHECK(pol.onInit(&appWord, 52, 0, 4, 1000) == Recommendation::None);

    // Static kernel VM group stays pinned to E when allowBgUtilP is false.
    for (uint64_t t = 1010; t <= 1100; t += 10)
        CHECK(pol.evaluate(&vmWord, PerfClass::Kernel, 1000, 0, true, false, t, PrimePolicy::Normal) ==
              Recommendation::None);

    // Short 10 ms spike on App group does not promote (needs 16 ms continuous dwell).
    CHECK(pol.evaluate(&appWord, PerfClass::NonUi, 900, 0, false, false, 1010, PrimePolicy::Normal) ==
          Recommendation::None);
    // Long idle gap (500 ms) resets up-migration dwell so a single wake spike never falsely promotes.
    CHECK(pol.evaluate(&appWord, PerfClass::NonUi, 900, 0, false, false, 1510, PrimePolicy::Normal) ==
          Recommendation::None);
    // Continuous heavy load promotes after 16 ms.
    CHECK(pol.evaluate(&appWord, PerfClass::NonUi, 900, 0, false, false, 1520, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(pol.evaluate(&appWord, PerfClass::NonUi, 900, 0, false, false, 1526, PrimePolicy::Normal) ==
          Recommendation::P);

    // ThermalTrim sheds medium load (500 < 650) back to E after 20 ms, while Critical keeps Normal thresholds.
    CHECK(pol.evaluate(&appWord, PerfClass::NonUi, 500, 0, false, false, 1536, PrimePolicy::ThermalTrim) ==
          Recommendation::None);  // dwell 10 ms < 20 ms
    CHECK(pol.evaluate(&appWord, PerfClass::NonUi, 500, 0, false, false, 1546, PrimePolicy::ThermalTrim) ==
          Recommendation::E);     // dwell 20 ms -> demoted to Perf
    CHECK(pol.evaluate(&critWord, PerfClass::Ui, 600, 2500, false, false, 1570, PrimePolicy::ThermalTrim) ==
          Recommendation::P);

    // Background thread inside an App group cannot promote the App group.
    uint64_t appWord2 = 0;
    CHECK(pol.onInit(&appWord2, 53, kTgFlagApplication, sizeof(appWord2), 2000) == Recommendation::E);
    for (uint64_t t = 2010; t <= 2060; t += 10)
        CHECK(pol.evaluate(&appWord2, PerfClass::Background, 1000, 0, true, false, t, PrimePolicy::Normal) ==
              Recommendation::None);

    // Perf-busy spillover promotes medium-heavy App (600 >= 550) in 6 ms when waiting >= 1.5 ms,
    // and immediately when saturated Perf is queuing >= 3 ms (make -j8).
    CHECK(pol.evaluate(&appWord2, PerfClass::UserInitiated, 600, 1600, true, false, 2066, PrimePolicy::Normal) ==
          Recommendation::P);

    // LowPower immediately demotes non-critical P-group.
    CHECK(pol.evaluate(&appWord2, PerfClass::UserInitiated, 1000, 0, true, false, 2070, PrimePolicy::LowPower) ==
          Recommendation::E);
    CHECK(pol.onDeinit(&appWord2, sizeof(appWord2)) == Recommendation::Smp && appWord2 == 0ULL);
    // Uninitialized word is safely ignored.
    CHECK(pol.evaluate(&appWord2, PerfClass::Ui, 1000, 5000, true, false, 2080, PrimePolicy::Normal) ==
          Recommendation::None);

    // On-demand staged cold launch (32 -> 64 -> 150 -> 250 ms) + Prime headroom admission:
    // - New UI_APP under Normal with Prime headroom starts on Prime; under LowPower or primeSaturated stays on E.
    uint64_t coldWord = 0, lpmWord = 0, satWord = 0;
    CHECK(pol.onInit(&coldWord, 60, kTgFlagUiApp, sizeof(coldWord), 3000, PrimePolicy::Normal, true, false) ==
          Recommendation::P);
    CHECK(ClusterPolicy::launchActive(&coldWord) && ClusterPolicy::fastPeakEligible(&coldWord));
    CHECK(pol.onInit(&lpmWord, 61, kTgFlagUiApp, sizeof(lpmWord), 3000, PrimePolicy::LowPower, true, false) ==
          Recommendation::E);
    CHECK(!ClusterPolicy::launchActive(&lpmWord));
    CHECK(pol.onInit(&satWord, 68, kTgFlagUiApp, sizeof(satWord), 3000, PrimePolicy::Normal, true, true) ==
          Recommendation::E);
    CHECK(!ClusterPolicy::launchActive(&satWord));

    // Repeated foreground flags_update must NOT reset launch start time; heavy demand extends
    // across 32 -> 64 -> 150 ms checkpoints and stops unconditionally at the 250 ms hard cap.
    CHECK(pol.evaluate(&coldWord, PerfClass::Ui, 700, 0, false, false, 3032, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(ClusterPolicy::launchActive(&coldWord));  // extended at 32 ms (>= 60%)
    CHECK(pol.onFlagsUpdate(&coldWord, kTgFlagUiApp | kTgFlagGameMode, sizeof(coldWord), 3050,
                            PrimePolicy::Normal, false) == Recommendation::None);
    CHECK(ClusterPolicy::launchActive(&coldWord));
    // Latency >= 1.5 ms also extends at the 64 ms checkpoint even if util dipped.
    CHECK(pol.evaluate(&coldWord, PerfClass::Ui, 350, 1600, false, false, 3064, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(ClusterPolicy::launchActive(&coldWord));  // extended at 64 ms (latency >= 1.5 ms)
    CHECK(pol.evaluate(&coldWord, PerfClass::Ui, 700, 0, false, false, 3150, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(ClusterPolicy::launchActive(&coldWord));  // extended at 150 ms (>= 60%)
    CHECK(pol.evaluate(&coldWord, PerfClass::Ui, 700, 0, false, false, 3240, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(ClusterPolicy::launchActive(&coldWord));
    CHECK(pol.evaluate(&coldWord, PerfClass::Ui, 50, 0, false, false, 3250, PrimePolicy::Normal) ==
          Recommendation::None);  // hard cap 250 ms reached -> launch cleared, hands off to normal hysteresis
    CHECK(!ClusterPolicy::launchActive(&coldWord));
    CHECK(pol.evaluate(&coldWord, PerfClass::Ui, 50, 0, false, false, 3330, PrimePolicy::Normal) ==
          Recommendation::E);

    // Light cold launch exits early on 2 consecutive valid samples < 25% and demotes immediately to E,
    // or at 32 ms when < 60% (immediately demoting if < downUtil, staying on P if >= downUtil).
    uint64_t lightLaunch = 0, gateDemote = 0, gateKeep = 0, bgLaunch = 0;
    CHECK(pol.onInit(&lightLaunch, 69, kTgFlagUiApp, sizeof(lightLaunch), 3400, PrimePolicy::Normal, true, false) ==
          Recommendation::P);
    CHECK(pol.evaluate(&lightLaunch, PerfClass::Ui, 100, 0, false, false, 3406, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(ClusterPolicy::launchActive(&lightLaunch));  // 1st low sample (< 25%)
    const uint64_t earlyBefore = pol.launchEarlyExits;
    CHECK(pol.evaluate(&lightLaunch, PerfClass::Ui, 100, 0, false, false, 3412, PrimePolicy::Normal) ==
          Recommendation::E);
    CHECK(!ClusterPolicy::launchActive(&lightLaunch) && detail::unpackRec(lightLaunch) == detail::kRecE &&
          pol.launchEarlyExits == earlyBefore + 1u);

    CHECK(pol.onInit(&gateDemote, 74, kTgFlagUiApp, sizeof(gateDemote), 3420, PrimePolicy::Normal, true, false) ==
          Recommendation::P);
    CHECK(pol.evaluate(&gateDemote, PerfClass::Ui, 350, 0, false, false, 3452, PrimePolicy::Normal) ==
          Recommendation::E);  // failed 32 ms gate (< 60%) and < 400 UI downUtil -> immediate demote
    CHECK(!ClusterPolicy::launchActive(&gateDemote) && detail::unpackRec(gateDemote) == detail::kRecE);

    CHECK(pol.onInit(&gateKeep, 75, kTgFlagUiApp, sizeof(gateKeep), 3420, PrimePolicy::Normal, true, false) ==
          Recommendation::P);
    CHECK(pol.evaluate(&gateKeep, PerfClass::Ui, 480, 0, false, false, 3452, PrimePolicy::Normal) ==
          Recommendation::None);  // failed 32 ms gate (< 60%) but >= 400 UI downUtil -> stays on P in hysteresis
    CHECK(!ClusterPolicy::launchActive(&gateKeep) && detail::unpackRec(gateKeep) == detail::kRecP);

    // Backgrounding (flags_update dropping UI_APP/GAME_MODE) clears launch and immediately demotes
    // light/launch Prime groups back to E; re-entering foreground while Prime has headroom starts launch,
    // while primeSaturated rejects it and a repeated foreground update does not spuriously start launch.
    CHECK(pol.onInit(&bgLaunch, 70, kTgFlagApplication, sizeof(bgLaunch), 3500, PrimePolicy::Normal, true, false) ==
          Recommendation::E);
    CHECK(pol.onFlagsUpdate(&bgLaunch, kTgFlagApplication | kTgFlagUiApp, sizeof(bgLaunch), 3510,
                            PrimePolicy::Normal, true) == Recommendation::None);  // rejected: Prime saturated
    CHECK(!ClusterPolicy::launchActive(&bgLaunch));
    CHECK(pol.onFlagsUpdate(&bgLaunch, kTgFlagApplication | kTgFlagUiApp, sizeof(bgLaunch), 3512,
                            PrimePolicy::Normal, false) == Recommendation::None);  // repeated fg update: no spurious launch
    CHECK(!ClusterPolicy::launchActive(&bgLaunch));
    CHECK(pol.onFlagsUpdate(&bgLaunch, kTgFlagApplication, sizeof(bgLaunch), 3515,
                            PrimePolicy::Normal, false) == Recommendation::None);  // backgrounded while on E
    CHECK(pol.onFlagsUpdate(&bgLaunch, kTgFlagApplication | kTgFlagUiApp, sizeof(bgLaunch), 3520,
                            PrimePolicy::Normal, false) == Recommendation::P);  // re-entered fg with Prime headroom
    CHECK(ClusterPolicy::launchActive(&bgLaunch));
    CHECK(pol.onFlagsUpdate(&bgLaunch, kTgFlagApplication, sizeof(bgLaunch), 3530,
                            PrimePolicy::Normal, false) == Recommendation::E);  // backgrounded -> immediate demote to E
    CHECK(!ClusterPolicy::launchActive(&bgLaunch) && detail::unpackRec(bgLaunch) == detail::kRecE);
    // Re-foregrounding a recently backgrounded idle group must NOT spuriously trigger freshSpawnFg launch.
    CHECK(pol.onFlagsUpdate(&bgLaunch, kTgFlagApplication | kTgFlagUiApp, sizeof(bgLaunch), 3700,
                            PrimePolicy::Normal, false) == Recommendation::None);
    CHECK(!ClusterPolicy::launchActive(&bgLaunch) && detail::unpackRec(bgLaunch) == detail::kRecE);

    // Backgrounding a steady-state Prime group: light (< 500) demotes immediately, heavy (>= 500) keeps P
    // without extending its idle timestamp, and Critical is always preserved.
    uint64_t bgSteadyLight = detail::pack(3600, 350, 0, detail::kClsInitialized | detail::kClsUiApp, detail::kRecP);
    CHECK(pol.onFlagsUpdate(&bgSteadyLight, kTgFlagApplication, sizeof(bgSteadyLight), 3605,
                            PrimePolicy::Normal, false) == Recommendation::E);
    CHECK(detail::unpackRec(bgSteadyLight) == detail::kRecE);
    uint64_t bgSteadyHeavy = detail::pack(3600, 800, 0, detail::kClsInitialized | detail::kClsUiApp, detail::kRecP);
    CHECK(pol.onFlagsUpdate(&bgSteadyHeavy, kTgFlagApplication, sizeof(bgSteadyHeavy), 3604,
                            PrimePolicy::Normal, false) == Recommendation::None);
    CHECK(detail::unpackRec(bgSteadyHeavy) == detail::kRecP && detail::unpackMs(bgSteadyHeavy) == 3600u);
    uint64_t bgCrit = detail::pack(3600, 100, 0,
                                   detail::kClsInitialized | detail::kClsUiApp | detail::kClsCritical, detail::kRecP);
    CHECK(pol.onFlagsUpdate(&bgCrit, kTgFlagCritical, sizeof(bgCrit), 3605,
                            PrimePolicy::Normal, false) == Recommendation::None);
    CHECK(detail::unpackRec(bgCrit) == detail::kRecP);

    // Idle sweep demotes silent P-group at >= 120 ms while preserving its last-active timestamp; a later
    // Cmd+Tab (> 500 ms idle, util == 0) must NOT spuriously wake Prime.
    uint64_t idleSweepWord = 0;
    CHECK(pol.onInit(&idleSweepWord, 76, kTgFlagUiApp, sizeof(idleSweepWord), 3500, PrimePolicy::Normal, true, false) ==
          Recommendation::P);
    bool keepTracked = false;
    CHECK(pol.sweepTrackedPrime(&idleSweepWord, 3610, PrimePolicy::Normal, false, &keepTracked) ==
          Recommendation::None);  // 110 ms < 120 ms -> stays on P
    CHECK(keepTracked && detail::unpackRec(idleSweepWord) == detail::kRecP);
    CHECK(pol.sweepTrackedPrime(&idleSweepWord, 3620, PrimePolicy::Normal, false, &keepTracked) ==
          Recommendation::E);     // 120 ms >= 120 ms -> demoted cleanly to E
    CHECK(!keepTracked && detail::unpackRec(idleSweepWord) == detail::kRecE &&
          detail::unpackMs(idleSweepWord) == 3500u);
    CHECK(pol.onFlagsUpdate(&idleSweepWord, kTgFlagApplication | kTgFlagUiApp, sizeof(idleSweepWord), 4100,
                            PrimePolicy::Normal, false) == Recommendation::None);
    CHECK(!ClusterPolicy::launchActive(&idleSweepWord) && detail::unpackRec(idleSweepWord) == detail::kRecE);

    // ThermalTrim sweep proactively demotes non-Critical P-groups below 650 util without waiting 120 ms,
    // while keeping heavy (>= 650) or Critical P-groups intact.
    uint64_t trimLight = detail::pack(3700, 500, 0, detail::kClsInitialized | detail::kClsUiApp, detail::kRecP);
    uint64_t trimHeavy = detail::pack(3700, 850, 0, detail::kClsInitialized | detail::kClsUiApp, detail::kRecP);
    uint64_t trimCrit = detail::pack(3700, 200, 0, detail::kClsInitialized | detail::kClsCritical, detail::kRecP);
    const uint64_t idleBeforeTrim = pol.idleDemotes;
    CHECK(pol.sweepTrackedPrime(&trimLight, 3705, PrimePolicy::ThermalTrim, false, &keepTracked) ==
          Recommendation::E);
    CHECK(!keepTracked && detail::unpackRec(trimLight) == detail::kRecE &&
          (detail::unpackHold(trimLight) & detail::kHoldCooldownBit) != 0u &&
          pol.idleDemotes == idleBeforeTrim);
    CHECK(pol.sweepTrackedPrime(&trimHeavy, 3705, PrimePolicy::ThermalTrim, false, &keepTracked) ==
          Recommendation::None);
    CHECK(keepTracked && detail::unpackRec(trimHeavy) == detail::kRecP);
    CHECK(pol.sweepTrackedPrime(&trimCrit, 3705, PrimePolicy::ThermalTrim, false, &keepTracked) ==
          Recommendation::None);
    CHECK(keepTracked && detail::unpackRec(trimCrit) == detail::kRecP);
    // Switching foreground to an actively busy app (>= 30% util) or entering Game Mode still admits launch.
    uint64_t busySwitch = 0;
    CHECK(pol.onInit(&busySwitch, 73, kTgFlagApplication, sizeof(busySwitch), 3000, PrimePolicy::Normal, false) ==
          Recommendation::E);
    CHECK(pol.evaluate(&busySwitch, PerfClass::NonUi, 450, 0, false, false, 4195, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(pol.onFlagsUpdate(&busySwitch, kTgFlagApplication | kTgFlagUiApp, sizeof(busySwitch), 4200,
                            PrimePolicy::Normal, false) == Recommendation::P);
    CHECK(ClusterPolicy::launchActive(&busySwitch));

    // Independent single-thread foreground heavy path + Perf-busy spillover + input boost:
    // - Medium foreground load (fi=750, wall=800 < 85%) stays on Perf even at high Perf OPP.
    // - Single-thread foreground heavy load (wall=900 >= 85%) promotes independently in 16 ms even when Perf cluster isn't busy.
    // - During active user input, foreground UI/UserInitiated bursts bypass at >= 750 in 8 ms.
    uint64_t shelfWord = 0, singleHeavy = 0, inputWord = 0;
    CHECK(pol.onInit(&shelfWord, 62, kTgFlagApplication, sizeof(shelfWord), 4000, PrimePolicy::Normal, false) ==
          Recommendation::E);
    for (uint64_t t = 4010; t <= 4060; t += 10)
        CHECK(pol.evaluate(&shelfWord, PerfClass::NonUi, 750, 0, false, false, t, PrimePolicy::Normal,
                           800, true, false) == Recommendation::None);
    CHECK(pol.evaluate(&shelfWord, PerfClass::NonUi, 450, 0, true, false, 4070, PrimePolicy::Normal,
                       900, true, false) == Recommendation::None);
    CHECK(pol.evaluate(&shelfWord, PerfClass::NonUi, 450, 0, true, false, 4078, PrimePolicy::Normal,
                       900, true, false) == Recommendation::P);

    CHECK(pol.onInit(&singleHeavy, 71, kTgFlagApplication, sizeof(singleHeavy), 4000, PrimePolicy::Normal, false) ==
          Recommendation::E);
    CHECK(pol.evaluate(&singleHeavy, PerfClass::NonUi, 500, 0, false, false, 4010, PrimePolicy::Normal,
                       900, true, false) == Recommendation::None);  // 10 ms < 16 ms
    CHECK(pol.evaluate(&singleHeavy, PerfClass::NonUi, 500, 0, false, false, 4016, PrimePolicy::Normal,
                       900, true, false) == Recommendation::P);     // 16 ms independent single-thread promotion

    CHECK(pol.onInit(&inputWord, 65, kTgFlagUiApp, sizeof(inputWord), 4100, PrimePolicy::Normal, false) ==
          Recommendation::E);
    CHECK(pol.evaluate(&inputWord, PerfClass::UserInitiated, 400, 0, false, false, 4109, PrimePolicy::Normal,
                       800, true, true) == Recommendation::P);

    // Per-class post-demotion cooldowns:
    // - Normal foreground (NonUi/Application): 32 ms
    // - Interactive/UI/touch (UI_APP / Ui / inputActive): 24 ms
    // - Background/System/Kernel: 120 ms (<= 127 ms 7-bit cap)
    CHECK(pol.evaluate(&shelfWord, PerfClass::NonUi, 100, 0, false, false, 4140, PrimePolicy::Normal) ==
          Recommendation::E);  // demoted -> enters 32 ms foreground cooldown
    CHECK(pol.evaluate(&shelfWord, PerfClass::NonUi, 950, 0, true, false, 4155, PrimePolicy::Normal) ==
          Recommendation::None);  // 15 ms < 32 ms cooldown -> suppressed
    CHECK(pol.evaluate(&shelfWord, PerfClass::NonUi, 950, 0, true, false, 4165, PrimePolicy::Normal) ==
          Recommendation::None);  // 25 ms < 32 ms cooldown -> still suppressed
    CHECK(pol.evaluate(&shelfWord, PerfClass::NonUi, 950, 0, true, false, 4175, PrimePolicy::Normal) ==
          Recommendation::None);  // 35 ms -> cooldown expired at 4172, 3 ms post-cooldown dwell (< 16 ms)
    CHECK(pol.evaluate(&shelfWord, PerfClass::NonUi, 950, 0, true, false, 4185, PrimePolicy::Normal) ==
          Recommendation::None);  // 13 ms post-cooldown dwell (< 16 ms; cooldown time not double-counted)
    CHECK(pol.evaluate(&shelfWord, PerfClass::NonUi, 950, 0, true, false, 4188, PrimePolicy::Normal) ==
          Recommendation::P);     // 16 ms post-cooldown dwell -> promotes cleanly

    // Interactive UI cooldown is 24 ms (re-promotes after 24 ms cooldown + 10 ms UI dwell).
    CHECK(pol.evaluate(&inputWord, PerfClass::Ui, 50, 0, false, false, 4200, PrimePolicy::Normal) ==
          Recommendation::E);  // demoted -> enters 24 ms interactive cooldown
    CHECK(pol.evaluate(&inputWord, PerfClass::Ui, 950, 0, false, false, 4210, PrimePolicy::Normal) ==
          Recommendation::None);  // 10 ms < 24 ms cooldown -> suppressed
    CHECK(pol.evaluate(&inputWord, PerfClass::Ui, 950, 0, false, false, 4220, PrimePolicy::Normal) ==
          Recommendation::None);  // 20 ms < 24 ms cooldown -> still suppressed
    CHECK(pol.evaluate(&inputWord, PerfClass::Ui, 950, 0, false, false, 4226, PrimePolicy::Normal) ==
          Recommendation::None);  // 26 ms -> cooldown cleared (rem 4 <= dt 6)
    CHECK(pol.evaluate(&inputWord, PerfClass::Ui, 950, 0, false, false, 4236, PrimePolicy::Normal) ==
          Recommendation::P);     // 10 ms dwell -> re-promotes

    // System/Kernel cooldown is 120 ms (clamped <= 127 ms).
    uint64_t sysWord = 0;
    CHECK(pol.onInit(&sysWord, kTgIdSystem, 0, sizeof(sysWord), 4300, PrimePolicy::Normal, false) ==
          Recommendation::E);
    CHECK(pol.evaluate(&sysWord, PerfClass::Kernel, 950, 3500, true, false, 4310, PrimePolicy::Normal) ==
          Recommendation::P);
    CHECK(pol.evaluate(&sysWord, PerfClass::Kernel, 100, 0, false, false, 4360, PrimePolicy::Normal) ==
          Recommendation::E);  // demoted -> 120 ms cooldown
    CHECK((detail::unpackHold(sysWord) & detail::kHoldCooldownBit) != 0 &&
          (detail::unpackHold(sysWord) & detail::kHoldValueMask) == detail::kCooldownBackgroundMs);
    CHECK(pol.evaluate(&sysWord, PerfClass::Kernel, 950, 3500, true, false, 4460, PrimePolicy::Normal) ==
          Recommendation::None);  // 100 ms < 120 ms -> still cooling down
    CHECK(pol.evaluate(&sysWord, PerfClass::Kernel, 950, 3500, true, false, 4475, PrimePolicy::Normal) ==
          Recommendation::None);  // 115 ms < 120 ms -> still cooling down
    CHECK(pol.evaluate(&sysWord, PerfClass::Kernel, 950, 3500, true, false, 4485, PrimePolicy::Normal) ==
          Recommendation::P);     // 125 ms >= 120 ms -> cooldown expired, kernel spill re-promotes

    // Frame bursts in the hysteresis band ([400, 550) for Ui) must not erase light-frame credit.
    uint64_t burst = detail::pack(100, 100, 0, detail::kClsInitialized, detail::kRecP);
    auto uiSample = [&](uint32_t load, uint64_t when) {
        return pol.evaluate(&burst, PerfClass::Ui, load, 0, false, false, when, PrimePolicy::Normal);
    };
    for (unsigned i = 1; i <= 12; ++i) uiSample(i % 2 ? 450 : 250, 100 + 8 * i);
    CHECK(detail::unpackRec(burst) == detail::kRecE);
    burst = detail::pack(200, 100, 40, detail::kClsInitialized, detail::kRecP);
    uiSample(950, 202);
    CHECK(detail::unpackHold(burst) == 0 && detail::unpackUtil(burst) == 950);
    uiSample(100, 208);
    CHECK(detail::unpackRec(burst) == detail::kRecP);

    // Prime demotion calibration:
    // 1. Stale fiEst (900) must not pin a periodic light thread (actual fiUtil = 30) on Prime, while E -> P
    //    promotion still uses fiEst for immediate burst re-promotion.
    uint64_t fiEstPin = detail::pack(5100, 900, 0, detail::kClsInitialized | detail::kClsUiApp, detail::kRecP);
    CHECK(pol.evaluate(&fiEstPin, PerfClass::Ui, 900, 0, false, false, 5250, PrimePolicy::Normal,
                       20, false, false, false, 30) == Recommendation::E);
    CHECK(detail::unpackRec(fiEstPin) == detail::kRecE && detail::unpackUtil(fiEstPin) < 100u);
    // After 24 ms interactive cooldown, fiEst = 900 still drives E -> P promotion cleanly.
    CHECK(pol.evaluate(&fiEstPin, PerfClass::Ui, 900, 0, false, false, 5276, PrimePolicy::Normal,
                       0, false, false, false, 30) == Recommendation::None);
    CHECK(pol.evaluate(&fiEstPin, PerfClass::Ui, 900, 0, false, false, 5286, PrimePolicy::Normal,
                       0, false, false, false, 30) == Recommendation::P);

    // 2. Calibrated downUtil (400 UI, 320 Game) + 2x fast-demote for very light load (< downUtil/2)
    //    vs full dwell (48 ms UI / 64 ms Game) for moderate light load [downUtil/2, downUtil).
    uint64_t uiMod = detail::pack(5300, 350, 0, detail::kClsInitialized | detail::kClsUiApp, detail::kRecP);
    CHECK(pol.evaluate(&uiMod, PerfClass::Ui, 350, 0, false, false, 5324, PrimePolicy::Normal) ==
          Recommendation::None);  // 24 ms < 48 ms (moderate load 350 >= 200 uses 1x step)
    CHECK(pol.evaluate(&uiMod, PerfClass::Ui, 350, 0, false, false, 5340, PrimePolicy::Normal) ==
          Recommendation::None);  // 40 ms < 48 ms
    CHECK(pol.evaluate(&uiMod, PerfClass::Ui, 350, 0, false, false, 5348, PrimePolicy::Normal) ==
          Recommendation::E);     // 48 ms -> demotes Perf-sweet-spot work (350 < 400) back to Perf

    uint64_t uiVeryLight = detail::pack(5400, 100, 0, detail::kClsInitialized | detail::kClsUiApp, detail::kRecP);
    CHECK(pol.evaluate(&uiVeryLight, PerfClass::Ui, 100, 0, false, false, 5416, PrimePolicy::Normal) ==
          Recommendation::None);  // 16 ms * 2 = 32 < 48 ms
    CHECK(pol.evaluate(&uiVeryLight, PerfClass::Ui, 100, 0, false, false, 5424, PrimePolicy::Normal) ==
          Recommendation::E);     // 24 ms * 2 = 48 >= 48 ms -> 2x fast-demote!

    uint64_t gameMod = detail::pack(5500, 290, 0, detail::kClsInitialized | detail::kClsGame, detail::kRecP);
    CHECK(pol.evaluate(&gameMod, PerfClass::Ui, 290, 0, false, false, 5532, PrimePolicy::Normal) ==
          Recommendation::None);  // 32 ms < 64 ms (moderate 290 >= 160)
    CHECK(pol.evaluate(&gameMod, PerfClass::Ui, 290, 0, false, false, 5564, PrimePolicy::Normal) ==
          Recommendation::E);     // 64 ms -> demotes light Game work (290 < 320) back to Perf

    uint64_t gameVeryLight = detail::pack(5600, 100, 0, detail::kClsInitialized | detail::kClsGame, detail::kRecP);
    CHECK(pol.evaluate(&gameVeryLight, PerfClass::Ui, 100, 0, false, false, 5620, PrimePolicy::Normal) ==
          Recommendation::None);  // 20 ms * 2 = 40 < 64 ms
    CHECK(pol.evaluate(&gameVeryLight, PerfClass::Ui, 100, 0, false, false, 5632, PrimePolicy::Normal) ==
          Recommendation::E);     // 32 ms * 2 = 64 >= 64 ms -> 2x fast-demote!

    // Evaluation throttling: steady-state non-urgent callbacks within 4 ms (FG) / 16 ms (BG) perform
    // zero atomic RMW (tg_machine_data word untouched), while urgent latency/input bypasses immediately.
    uint64_t thFg = 0, thBg = 0;
    CHECK(pol.onInit(&thFg, 72, kTgFlagApplication, sizeof(thFg), 7000, PrimePolicy::Normal, false) ==
          Recommendation::E);
    CHECK(pol.onInit(&thBg, kTgIdBackground, 0, sizeof(thBg), 7000, PrimePolicy::Normal, false) ==
          Recommendation::E);
    const uint64_t fgBefore = thFg, bgBefore = thBg;
    CHECK(pol.evaluate(&thFg, PerfClass::NonUi, 200, 0, false, false, 7002, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(thFg == fgBefore);  // 2 ms < 4 ms -> zero CAS
    CHECK(pol.evaluate(&thFg, PerfClass::NonUi, 200, 0, false, false, 7004, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(thFg != fgBefore);  // 4 ms -> evaluated
    CHECK(pol.evaluate(&thBg, PerfClass::Background, 100, 0, false, false, 7010, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(thBg == bgBefore);  // 10 ms < 16 ms -> zero CAS
    CHECK(pol.evaluate(&thBg, PerfClass::Background, 100, 0, false, false, 7016, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(thBg != bgBefore);  // 16 ms -> evaluated
    // Urgent latency >= 1.5 ms bypasses 4 ms FG throttle immediately.
    const uint64_t fgBeforeUrg = thFg;
    CHECK(pol.evaluate(&thFg, PerfClass::NonUi, 600, 3200, true, false, 7005, PrimePolicy::Normal) ==
          Recommendation::P);
    CHECK(thFg != fgBeforeUrg);

    // Prime saturation admission control: when both Prime cores are saturated, normal groups stay on
    // Perf's warm 12 MB L2 (recording primeSaturatedSkips), while Critical/Realtime still preempt Prime.
    uint64_t normSat = 0, critSat = 0;
    CHECK(pol.onInit(&normSat, 66, kTgFlagApplication, sizeof(normSat), 4500, PrimePolicy::Normal, false) ==
          Recommendation::E);
    CHECK(pol.onInit(&critSat, 67, kTgFlagCritical, sizeof(critSat), 4500, PrimePolicy::Normal, false) ==
          Recommendation::E);
    const uint64_t skipsBefore = pol.primeSaturatedSkips;
    for (uint64_t t = 4510; t <= 4540; t += 10)
        CHECK(pol.evaluate(&normSat, PerfClass::NonUi, 950, 3500, true, false, t, PrimePolicy::Normal,
                           950, true, false, true) == Recommendation::None);
    CHECK(pol.primeSaturatedSkips > skipsBefore);
    // Once a Prime core frees up (primeSaturated = false), normal group promotes cleanly.
    CHECK(pol.evaluate(&normSat, PerfClass::NonUi, 950, 3500, true, false, 4550, PrimePolicy::Normal,
                       950, true, false, false) == Recommendation::P);
    // Critical compositor still preempts Prime even when Prime is saturated.
    CHECK(pol.evaluate(&critSat, PerfClass::Ui, 600, 1800, true, false, 4555, PrimePolicy::Normal,
                       600, true, false, true) == Recommendation::P);

    // Realtime audio/stylus thread stays on E when uncontended, promotes immediately on >= 1.5 ms stall.
    uint64_t rtWord = 0;
    CHECK(pol.onInit(&rtWord, 63, 0, sizeof(rtWord), 5000, PrimePolicy::Normal, false) == Recommendation::E);
    CHECK(pol.evaluate(&rtWord, PerfClass::Realtime, 200, 200, false, false, 5010, PrimePolicy::Normal) ==
          Recommendation::None);
    CHECK(pol.evaluate(&rtWord, PerfClass::Realtime, 200, 1600, false, false, 5015, PrimePolicy::Normal) ==
          Recommendation::P);

    // Multi-core saturation spillover: Perf busy + >= 3 ms wait promotes immediately when Prime has room,
    // and can override foreground cooldown when Prime has idle headroom (but not when Prime is saturated).
    uint64_t compileWord = 0;
    CHECK(pol.onInit(&compileWord, 64, 0, sizeof(compileWord), 6000, PrimePolicy::Normal, false) ==
          Recommendation::E);
    CHECK(pol.evaluate(&compileWord, PerfClass::NonUi, 600, 3200, true, false, 6002, PrimePolicy::Normal) ==
          Recommendation::P);
    CHECK(pol.evaluate(&compileWord, PerfClass::NonUi, 100, 0, false, false, 6060, PrimePolicy::Normal) ==
          Recommendation::E);  // enters 32 ms foreground cooldown
    CHECK(pol.evaluate(&compileWord, PerfClass::NonUi, 600, 3200, true, false, 6065, PrimePolicy::Normal,
                       600, true, false, true) == Recommendation::None);  // Prime saturated -> wait out cooldown
    CHECK(pol.evaluate(&compileWord, PerfClass::NonUi, 600, 3200, true, false, 6070, PrimePolicy::Normal,
                       600, true, false, false) == Recommendation::P);    // Prime has headroom -> emergency spill!
}

void testUninterruptedQuantumRise()
{
    const auto domain = makeDomain(kPerfOpps);
    governor::Tracker tracker;
    tracker.halfLife = 32000;
    governor::SchedutilDomain policy;
    policy.rateLimitAbs = governor::rateLimitUs(domain);
    policy.maxLevel = domain.count - 1;
    uint32_t reg = domain.levels[0].key;
    scmi::FastChannel channel{&reg};

    // An established worker just below the existing 80% target resumes at the lowest OPP.
    constexpr uint64_t dispatch = 1000000;
    governor::ThreadLoad worker{dispatch, governor::kUtilOne * 25 / 32, governor::kUtilOne / 16, 0, 0};
    tracker.contextSwitch(0, dispatch, nullptr, &worker, kPerfOpps[0], kPerfOpps[15]);
    const auto target = [&](uint64_t now) {
        return scmi::slowestAtLeast(domain, tracker.domainDemandKhz(1, now, kPerfOpps[0], kPerfOpps[15]));
    };
    CHECK(target(dispatch) == 0u);
    CHECK(target(dispatch + 500) == 0u);  // A short wake does not cross an OPP.

    // XNU's normal AMP timeslice is 10 ms (sched_amp.c initial_quantum_size, sched_prim.c).
    const uint64_t quantum = dispatch + 10000;
    const unsigned requested = target(quantum);
    uint64_t now = quantum;
    const auto clock = [&] { return now; };
    const auto rise = [&](unsigned level) {
        return policy.commitFast(channel, domain, level, clock, governor::FastRequest::RiseOnly);
    };
    CHECK(requested == 1u);
    CHECK(rise(requested) == 1 && reg == domain.levels[1].key);
    CHECK(tracker.coreInteractiveFloorKhz(0, quantum) == 0u);
    now += policy.rateLimitAbs - 1;
    CHECK(rise(2) < 0);

    // The preceding candidate is stale by the time this writer owns the shared domain.
    ++now;
    CHECK(policy.commitFast(channel, domain, 3, clock) == 3);
    now += policy.rateLimitAbs - 1;
    CHECK(policy.commitFast(channel, domain, 2, clock) < 0);
    ++now;
    CHECK(rise(requested) < 0);
    policy.maxLevel = 2;
    CHECK(rise(4) < 0);

    // Symmetric hardware rate limit permits lowering once rateLimitAbs elapses, while Clamp is immediate.
    CHECK(policy.commitFast(channel, domain, 2, clock) == 2 && reg == domain.levels[2].key);
    now += policy.rateLimitAbs - 1;
    CHECK(policy.commitFast(channel, domain, 1, clock) < 0);
    policy.maxLevel = 1;
    CHECK(policy.commitFast(channel, domain, 1, clock, governor::FastRequest::Clamp) == 1 && reg == domain.levels[1].key);
}

void testDelayedSecondDomainWrite()
{
    const auto dom = makeDomain(kPrimeOpps);
    governor::SchedutilDomain policy[2]{};
    for (auto &ds : policy) {
        ds.rateLimitAbs = 100;
        ds.maxLevel = dom.count - 1;
    }
    uint32_t reg[2]{};
    const scmi::FastChannel fc0{&reg[0]}, fc1{&reg[1]};
    constexpr uint64_t pollSample = 1000;
    CHECK(policy[0].commitFast(fc0, dom, 1, [] { return pollSample; }) == 1);

    // Both domains share the load sample, but domain 0's telemetry delays domain 1.
    // Its write is issued at 1300 and completes at 1310, after the register changes.
    CHECK(policy[1].commitFast(fc1, dom, 2, [&] { return reg[1] == dom.levels[2].key ? 1310 : 1300; }) == 2);
    CHECK(policy[1].lastUpdate == 1310);
    uint64_t now = 1311;
    const auto clock = [&] { return now; };
    const auto rise = [&] { return policy[1].commitFast(fc1, dom, 3, clock, governor::FastRequest::RiseOnly); };
    CHECK(rise() < 0 && reg[1] == dom.levels[2].key);
    now = 1409;
    CHECK(rise() < 0 && policy[1].lastUpdate == 1310);
    ++now;
    CHECK(rise() == 3 && reg[1] == dom.levels[3].key && policy[1].lastUpdate == 1410);

    ++now;
    CHECK(policy[1].commitFast(fc1, dom, 1, clock, governor::FastRequest::SetUnknown) < 0);
    policy[1].maxLevel = 1;
    CHECK(policy[1].commitFast(fc1, dom, 1, clock, governor::FastRequest::Clamp) == 1);
    CHECK(reg[1] == dom.levels[1].key && policy[1].lastUpdate == now);
    now += 100;
    CHECK(policy[1].commitFast({}, dom, 0, clock) < 0 && policy[1].lastUpdate == 1411);
}

void testIdleReleaseAndPeriodicDaemonWakeDropsToMinOpp()
{
    const scmi::Domain perf = makeDomain(kPerfOpps);
    const uint32_t maxKhz = perf.levels[15].khz;
    const uint32_t minKhz = perf.levels[0].khz;
    constexpr uint64_t kUs = 192ULL;

    governor::Tracker tr;
    tr.halfLife = 32000ULL * kUs;
    tr.base = 0;

    // 1. Trigger 1.69 GHz interactive floor with continuous UI handoff, then enter idle immediately:
    //    coreInteractiveFloorKhz must drop to 0 on the thread->idle switch without waiting 16-300 ms.
    governor::ThreadLoad uiA{}, uiB{};
    uiA.stamp = 100ULL * kUs;
    uiA.util = governor::kUtilOne / 32;
    uiA.fiUtil = governor::kUtilOne / 32;
    uiB.stamp = 100ULL * kUs;
    uiB.util = governor::kUtilOne / 32;
    uiB.fiUtil = governor::kUtilOne / 32;

    uint64_t now = 100000ULL * kUs;
    tr.contextSwitch(0, now, nullptr, &uiA, minKhz, maxKhz);
    now += 200ULL * kUs;
    tr.contextSwitch(0, now, &uiA, &uiB, minKhz, maxKhz);
    now += 200ULL * kUs;
    tr.contextSwitch(0, now, &uiB, &uiA, minKhz, maxKhz);
    CHECK(tr.coreInteractiveFloorKhz(0, now) == governor::kInteractiveFloorKhz);

    now += 50ULL * kUs;
    tr.contextSwitch(0, now, &uiA, nullptr, governor::kInteractiveFloorKhz, maxKhz);
    CHECK(tr.coreInteractiveFloorKhz(0, now) == 0u);
    CHECK(scmi::slowestAtLeast(perf, tr.domainDemandKhz(0x3FULL, now, governor::kInteractiveFloorKhz, maxKhz)) == 0u);

    // 2. Periodic background daemon wakeups (2.5 ms idle, brief 150 us double-thread work, idle) across 6 cores
    //    must not latch the cluster at 1.69 GHz across sleep gaps.
    governor::ThreadLoad bgA{}, bgB{};
    bgA.stamp = now;
    bgA.util = governor::kUtilOne / 64;
    bgA.fiUtil = governor::kUtilOne / 64;
    bgB.stamp = now;
    bgB.util = governor::kUtilOne / 64;
    bgB.fiUtil = governor::kUtilOne / 64;

    uint64_t t = now + 5000ULL * kUs;
    for (unsigned round = 0; round < 12; ++round) {
        const unsigned cpu = round % 6u;
        tr.contextSwitch(cpu, t, nullptr, &bgA, minKhz, maxKhz);
        t += 150ULL * kUs;
        tr.contextSwitch(cpu, t, &bgA, &bgB, minKhz, maxKhz);
        t += 150ULL * kUs;
        tr.contextSwitch(cpu, t, &bgB, nullptr, minKhz, maxKhz);
        CHECK(tr.domainInteractiveFloorKhz(0x3FULL, t) == 0u);
        t += 3000ULL * kUs;
    }
}

#include "registered_callbacks.inc"

// The DRAM steps with a frequency, never falls as it rises, and has an answer past the table.
void testMemorySteps()
{
    CHECK(governor::memoryKbps(0, 0) == 547 * 4000 && governor::memoryKbps(0, 748800) == 547 * 4000 &&
          governor::memoryKbps(0, 748801) == 1353 * 4000 && governor::memoryKbps(0, 1996800) == 2092 * 4000 &&
          governor::memoryKbps(0, 1996801) == 3187 * 4000 && governor::memoryKbps(0, 3072000) == 3686 * 4000 &&
          governor::memoryKbps(0, 3532800) == 4761 * 4000);
    CHECK(governor::memoryKbps(1, 614400) == 547 * 4000 && governor::memoryKbps(1, 1017600) == 547 * 4000 &&
          governor::memoryKbps(1, 1017601) == 1353 * 4000 && governor::memoryKbps(1, 1344000) == 1353 * 4000 &&
          governor::memoryKbps(1, 1344001) == 2092 * 4000 && governor::memoryKbps(1, 3513600) == 4224 * 4000 &&
          governor::memoryKbps(1, 4473600) == 4761 * 4000);
    for (unsigned d = 0; d < 2; ++d)
        for (uint32_t khz = 300000; khz < 4500000; khz += 19200)
            CHECK(governor::memoryKbps(d, khz) <= governor::memoryKbps(d, khz + 19200));
}

}  // namespace

extern "C" void sm8750_bandwidth(unsigned user, uint32_t average, uint32_t peak)
{
    registered_callbacks::reportMemory(user, average, peak);
}

int main()
{
    testCpuFullSpeedBelowPassiveTrip();
    testCpuStepsAtPassiveTrip();
    testCpuZonesShareTheCluster();
    testGpuStepsAtPassiveTrip();
    testGpuLevels();
    testXoTrips();
    testHotTripsReport();
    testStepWiseRules();
    testZoneBindings();
    testCoolingStateLevels();
    testMissingReadings();
    testGpuVoteFailures();
    testMultiThreadContinuityAndSubordinateInteractiveFloor();
    testUninterruptedQuantumRise();
    testLowPowerCap();
    testDualClusterDvfsAndPrimePeakGate();
    testClusterPolicyStateMachine();
    testMemorySteps();
    registered_callbacks::testRegisteredQuantum();
    registered_callbacks::testUnregister(false);
    registered_callbacks::testUnregister(true);
    registered_callbacks::testUnregister(true, true);   // Secondary CPU with IPIs disabled
    registered_callbacks::testOldDispatchAfterRestart();
    registered_callbacks::testInputBoost();
    registered_callbacks::testStorageBoost();
    registered_callbacks::testDropWithoutIdleAndBackgroundFloorExclusion();
    testDelayedSecondDomainWrite();
    testIdleReleaseAndPeriodicDaemonWakeDropsToMinOpp();
    registered_callbacks::testShortBurstIdleDropWithoutStuckClock();
    registered_callbacks::testEstimateFallsPerSleepNotPerPreemption();
    registered_callbacks::testThreadGroupDynamicPlacement();
    return 0;
}
