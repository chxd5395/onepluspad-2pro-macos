/* SPDX-License-Identifier: MIT */
#ifndef A830_RINGS_H
#define A830_RINGS_H
#include "GpuHardware.h"
#include "NativeAdrenoGpuContext.h"
#include "NativeAdrenoRing.h"

/* GpuRings on this GPU: the desktop's ring, the applications', and which of them the CP runs (Linux a8xx_preempt.c and a6xx_preempt.h, KGSL
 * adreno_gen8_preempt.c). The CP has one set of ring registers. For a switch it keeps the ring it leaves in that ring's record and
 * takes the next from its own. It leaves Desktop only between jobs, the others wherever it can. Nobody writes the write pointer during a
 * switch, and afterwards only the ring the CP runs then.
 * The desktop goes first. Among the applications it is the one that has had the least of the GPU (the fair policy of Linux
 * drivers/gpu/drm/scheduler): a program brings its time to the ring it is given and takes it along when it leaves. */
class A830Rings final : public GpuRings {
public:
    /* When the desktop always has work, the others wait so long and then have the CP for so long. Asked back at once instead, the CP could
     * leave before it did anything. */
    static constexpr uint64_t PatienceNs=100000000,TurnNs=2000000;
    /* An application gets so far ahead of the next before that one's turn, and whoever was idle starts as far behind: it need not wait. A
     * switch in the middle of a job costs the GPU 0.6 ms on the tablet, there and back; whoever it is made for pays, or a program that
     * waits for each of its small jobs would leave the others nothing. */
    static constexpr uint64_t AheadNs=4000000,InterruptNs=1000000;
    /* What does not make room in that time is hung. One workgroup can need seconds: MLX finds the largest of 2 GiB in one. */
    static constexpr uint64_t SwitchNs=5000000000;

    /* buffers: NativeAdrenoGpuContext's. ttbr0: what its context bank has. */
    IOReturn attach(const NativeAdrenoRingIo &,const NativeAdrenoGpuBuffer *buffers,uint64_t ttbr0);
    /* Before every start of the CP: the rings are empty, and it begins with Desktop. */
    void restart();
    /* No register is touched from here to restart(). */
    void stop() override {GpuHeld held(lock_);stopped_=true;}
    /* While the GPU is stopped for a recovery: nothing of what it was doing stays in the records. */
    void wipe();
    /* Any context: ends a switch the CP is done with, gives it what is new in its ring and has it go to another when that one's turn has
     * come. After every submission and every interrupt, and by whoever waits, should an interrupt get lost. */
    void look() override;

    IOReturn submit(unsigned ring,uint32_t context,const GpuIb *ibs,unsigned count,uint32_t *seq) override;
    uint32_t completed(unsigned ring) const override {return ring_[ring].completed();}
    NativeAdrenoRing &operator[](unsigned ring) {return ring_[ring];}
    unsigned current() const override {return __atomic_load_n(&current_,__ATOMIC_ACQUIRE);}
    /* An application's idle ring gets a program that has had so much of the GPU; how much that is by now. */
    void enter(unsigned ring,uint64_t used) override;
    uint64_t used(unsigned ring) const override {return __atomic_load_n(&used_[ring],__ATOMIC_RELAXED);}
    /* What is in flight, for those who decide about power: a switch is work, too, for it has registers read. */
    uint32_t submitted() const {uint32_t all=0;for(const NativeAdrenoRing &ring:ring_)all+=ring.lastSubmitted();return all;}
    uint32_t retired() const
    {
        uint32_t all=0;
        for(const NativeAdrenoRing &ring:ring_)all+=ring.completed();
        return all-__atomic_load_n(&switching_,__ATOMIC_ACQUIRE);
    }
    /* Only a recovery helps: a register did not take a write, or the CP does not finish a switch. */
    bool failed() const {return __atomic_load_n(&failed_,__ATOMIC_ACQUIRE);}
    /* Signed: the switch may have begun after now was read. */
    bool overdue(uint64_t now) const {
        return __atomic_load_n(&switching_,__ATOMIC_ACQUIRE) && int64_t(now-asked_)>=int64_t(GpuNsToAbs(SwitchNs));
    }
    GpuTimes &switches() override {return times_;}

private:
    struct Record;
    uint32_t words_[GpuMaxIbs*(4+NativeAdrenoRingBetweenWords)]{};
    uint32_t traced_[Count]={};                        /* the fences at the last look, for the trace */
    NativeAdrenoRing ring_[Count];
    NativeAdrenoRingIo io_{};
    Record *record_[Count]={};
    uint64_t record_iova_[Count]={},smmu_iova_=0;
    GpuSpin lock_;
    uint32_t current_=Desktop,next_=Desktop,switching_=0;   /* under lock_, as all below */
    bool stopped_=false,failed_=false;
    uint64_t asked_=0;                                 /* when the switch began */
    uint64_t waiting_=0,until_=0;                      /* since when the others have waited for the desktop; the end of their turn */
    uint64_t used_[Count]={};                          /* the GPU time of the program each ring has */
    uint64_t least_=0;                                 /* the most that the one with the least has had */
    uint64_t charged_=0;                               /* used_ counts up to then; */
    bool working_=false;                               /* from then on, too: an application's ring had work at that look */
    GpuCall *alarm_=nullptr;
    uint64_t alarm_at_=0;
    GpuTimes times_;                                   /* from asking the CP to switch until that was seen to be done */
    /* The CP can be done with a submission before its number is out. */
    bool busy(unsigned ring) const {return int32_t(ring_[ring].lastSubmitted()-ring_[ring].completed())>0;}
    void charge(uint64_t now);
    unsigned turn(uint64_t *again);
    IOReturn leave(unsigned to);
    bool arrived();
};
#endif
