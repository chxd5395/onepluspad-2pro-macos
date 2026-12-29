/* SPDX-License-Identifier: MIT */
#ifndef A830_GOVERNOR_H
#define A830_GOVERNOR_H
#include <stdint.h>

/* The lowest GPU clock that keeps up, in kHz. Two things ask for one:
 *   the work: a window of time in which the GPU was busy for a share of it needs the clock that makes the share BusyTarget;
 *   the display: a frame worked on from since to done needs the clock that makes it for the first refresh any clock makes. A load whose
 *     frames take 9 ms shows at 60 Hz with the GPU 60 % busy, so the first rule alone leaves it there.
 * A video's frames come at every other refresh and leave the GPU idle for longer than one: no clock shows more of them, so each may take a
 * whole refresh, whenever it began. An animation that misses every other refresh looks the same, so this takes more than SlowFrames of them
 * that were asked to be in time. A frame of the interface in between counts against it, but does not end it.
 * Work with no display behind it has nothing to be in time for, and what waits for it is the CPU: at BusyTarget the GPU would be three
 * quarters of that wait, so it gets the clock that makes it less than half.
 * Adreno 830 efficiency shaping:
 *   - PeakGateKhz (900 MHz, NOM) gates single-window BusyFull spikes so brief bursts do not jump straight into the 967-1100 MHz
 *     TURBO voltage cliff; sustained load (>= PeakHoldWindows) or urgent display frame deadlines unlock full peak OPPs.
 *   - Above PeakGateKhz, hysteresis holds only PeakTailWindows (32 ms) before falling back to <= 900 MHz instead of hanging for 96 ms.
 *   - ResumeKhz adapts to the active display refresh period (144 Hz -> 734 MHz, 120 Hz -> 660 MHz SVS_L0, 90 Hz -> 607 MHz, <=60 Hz -> 525 MHz).
 * Neither depends on the clock it was measured at: raising the clock does not raise what is asked for. What was asked in the last Windows
 * windows holds. Times are ns. */
class A830Governor {
public:
    enum : uint32_t {
        BusyTarget=750,                                /* permille: above it fewer seconds of a 120 Hz load reach 115 fps */
        BusyAlone=450,                                 /* without a display */
        BusyFull=900,                                  /* the window says nothing about how much more there is */
        FrameMargin=1100,
        Windows=6,                                     /* outlasts the pause that counts as idle: what a load asked for is there when it resumes */
        PeakGateKhz=900000,                            /* NOM efficiency boundary (L11); above is the TURBO voltage/DDR cliff */
        PeakHoldWindows=2,                             /* sustained heavy windows (32 ms) before work-driven ramp passes PeakGateKhz */
        PeakTailWindows=2,                             /* max tail windows (32 ms) held above PeakGateKhz after a heavy burst */
        LateFrames=8,                                  /* in a row, for all the clock did */
        SlowFrames=8,                                  /* two refreshes apart or more, less two for each that is not */
        Resume144Khz=734000,                           /* L9 (SVS_L1): 4M-cycle desktop frame inside a 144 Hz (6.94 ms) refresh */
        Resume120Khz=660000,                           /* L8 (SVS_L0, bus 6): 4M-cycle desktop frame inside a 120 Hz (8.33 ms) refresh */
        Resume90Khz=607000,                            /* L7 (SVS, bus 6): 90 Hz (11.11 ms) refresh */
        Resume60Khz=525000,                            /* L6 (LOW_SVS_L2, bus 4): <=60 Hz (16.67 ms) golden efficiency sweet spot */
        ResumeKhz=Resume120Khz,                        /* default 120 Hz panel resume floor */
    };
    static constexpr uint64_t GiveUpNs=1000000000;
    static constexpr uint64_t AloneNs=70000000;        /* no frame done for this long: longer than from one to the next at 15 a second */

    /* A window closed. */
    void window(uint64_t now,uint32_t khz,uint32_t busy_permille)
    {
        resuming_=false;
        const uint32_t frame=__atomic_exchange_n(&frame_,0u,__ATOMIC_ACQ_REL);
        if(__atomic_load_n(&late_,__ATOMIC_ACQUIRE)>=LateFrames) {
            deaf_until_=now+GiveUpNs;
            __atomic_store_n(&late_,0u,__ATOMIC_RELEASE);
            for(Ask &ask:asks_)ask.frame=0;
        }
        __atomic_store_n(&deaf_,now<deaf_until_,__ATOMIC_RELEASE);
        __atomic_store_n(&unhurried_,busy_permille<500,__ATOMIC_RELEASE);
        const uint32_t target=now>__atomic_load_n(&shown_,__ATOMIC_ACQUIRE)+AloneNs?BusyAlone:BusyTarget;
        uint32_t work=busy_permille>=BusyFull?khz*2:uint32_t(uint64_t(khz)*busy_permille/target);
        if(busy_permille>=BusyFull || work>PeakGateKhz) {
            if(high_streak_<PeakHoldWindows)++high_streak_;
        } else high_streak_=0;
        if(work>PeakGateKhz && high_streak_<PeakHoldWindows) {
            work=PeakGateKhz;
            __atomic_fetch_add(&cliff_gates_,1u,__ATOMIC_RELAXED);
        }
        asks_[next_%Windows]={work,frame};
        next_=(next_+1u)%Windows;
        if(filled_<Windows)++filled_;
    }
    /* A frame of any display, or of a video that is encoded. From any thread. */
    void shown(uint64_t done)
    {
        if(done>__atomic_load_n(&shown_,__ATOMIC_ACQUIRE))__atomic_store_n(&shown_,done,__ATOMIC_RELEASE);
    }
    /* A frame the display wanted by due, or else a period later; khz 0: worked on at two clocks. From one thread at a time, any. */
    void frame(uint32_t khz,uint32_t top_khz,uint64_t since,uint64_t done,uint64_t due,uint64_t period)
    {
        if(done<=since || !period)return;
        const bool apart=since-last_>=period*3/2;
        last_=since;
        if(!apart)slow_-=slow_<2?slow_:2;
        else if(slow_<2*SlowFrames)++slow_;
        if(!khz)return;
        __atomic_store_n(&period_ns_,period,__ATOMIC_RELEASE);
        if(apart && slow_>SlowFrames && due<since+period && __atomic_load_n(&unhurried_,__ATOMIC_ACQUIRE))due=since+period;
        const uint64_t cycles=khz*(done-since),soonest=since+cycles/top_khz+1;
        uint64_t by=__atomic_load_n(&deaf_,__ATOMIC_ACQUIRE)?due+period:due;
        if(by<soonest)by+=(soonest-by+period-1)/period*period;
        const uint32_t late=__atomic_load_n(&late_,__ATOMIC_ACQUIRE);
        const uint32_t nextLate=done<=due?0:late || by==due?late+1:0;
        __atomic_store_n(&late_,nextLate,__ATOMIC_RELEASE);
        uint64_t ask=cycles/(by-since)*FrameMargin/1000;
        /* Gate stray single-frame TURBO spikes from low/mid clocks at 900 MHz NOM; if already at >= 900 MHz
         * or missing consecutive frames (nextLate >= 2), unlock full TURBO immediately. */
        if(ask>PeakGateKhz && khz<PeakGateKhz && nextLate<2) {
            ask=PeakGateKhz;
            __atomic_fetch_add(&cliff_gates_,1u,__ATOMIC_RELAXED);
        }
        if(ask>top_khz)ask=top_khz;
        if(ask>__atomic_load_n(&frame_,__ATOMIC_ACQUIRE))__atomic_store_n(&frame_,uint32_t(ask),__ATOMIC_RELEASE);
    }
    /* The GPU went idle: the next work starts at twice what the last asked for (capped at PeakGateKhz unless already above),
     * until a window has measured it (Linux msm_devfreq_active). An animation opens with its heaviest frame, so never below resumeKhz()
     * unless the only demand is the keyboard. Repeated idle ticks do not restart the history's lifetime. */
    void pause(uint64_t now)
    {
        if(!resuming_)pausedAt_=now;
        resuming_=true;
        high_streak_=0;
    }
    bool expireIdle(uint64_t now,uint64_t windowNs)
    {
        if(!resuming_ || !filled_ || now<pausedAt_ || now-pausedAt_<Windows*windowNs)return false;
        filled_=next_=0;
        return true;
    }
    bool resuming() const {return resuming_;}
    bool hasHistory() const {return filled_!=0;}
    uint32_t cliffGates() const {return __atomic_load_n(&cliff_gates_,__ATOMIC_RELAXED);}
    uint64_t periodNs() const {return __atomic_load_n(&period_ns_,__ATOMIC_ACQUIRE);}
    uint32_t resumeKhz() const
    {
        const uint64_t p=periodNs();
        if(!p)return Resume120Khz;
        if(p<=7500000ull)return Resume144Khz;
        if(p<=9500000ull)return Resume120Khz;
        if(p<=12500000ull)return Resume90Khz;
        return Resume60Khz;
    }
    uint32_t demandKhz() const
    {
        uint32_t most=0;
        for(uint32_t age=0;age<filled_;++age) {
            const Ask &ask=asks_[(next_+Windows-1u-age)%Windows];
            uint32_t w=ask.work,f=ask.frame;
            if(age>=PeakTailWindows) {
                if(w>PeakGateKhz)w=PeakGateKhz;
                if(f>PeakGateKhz)f=PeakGateKhz;
            }
            if(w>most)most=w;
            if(f>most)most=f;
        }
        if(!resuming_)return most;
        uint32_t wake=most*2;
        if(wake>PeakGateKhz && most<=PeakGateKhz)wake=PeakGateKhz;
        return wake;
    }
    uint32_t khz() const
    {
        const uint32_t demand=demandKhz(),floor=(resuming_ && !filled_)?resumeKhz():0;
        return demand>floor?demand:floor;
    }

private:
    struct Ask {uint32_t work,frame;} asks_[Windows]={};
    uint32_t next_=0;
    uint8_t filled_=0;
    uint8_t high_streak_=0;                            /* consecutive windows hitting BusyFull or > PeakGateKhz */
    bool resuming_=false;
    uint64_t pausedAt_=0;
    uint32_t cliff_gates_=0;                           /* windows/frames clamped at PeakGateKhz */
    uint32_t frame_=0;                                 /* the most a frame asked for since the last window */
    uint32_t late_=0;                                  /* frames in a row that a higher clock was to bring in time and that were late */
    uint64_t last_=0;                                  /* when the last frame began */
    uint64_t shown_=0;                                 /* when the last frame of any display was done */
    uint64_t period_ns_=0;                             /* latest display refresh period reported by frame() */
    uint32_t slow_=0;                                  /* SlowFrames */
    bool unhurried_=false;                             /* the GPU was busy for less than half of the last window */
    bool deaf_=false;                                  /* it did not: they get a refresh more for now */
    uint64_t deaf_until_=0;
};
#endif
