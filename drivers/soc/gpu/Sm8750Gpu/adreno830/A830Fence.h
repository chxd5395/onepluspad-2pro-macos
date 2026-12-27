/* SPDX-License-Identifier: MIT */
#ifndef A830_FENCE_H
#define A830_FENCE_H
#include "GpuPlatform.h"
#include <IOKit/IOTypes.h>
#include <stddef.h>
#include <stdint.h>

/* The ring's completion fence (ARCHITECTURE 4.13). The CP writes the completed number to memptrs+4 (CP_EVENT_WRITE7 0x88000031:
 * CACHE_CLEAN | WRITE | IRQ, so the GPU's writes are visible before it and RBBM_INT_0 bit20 fires). The memptrs page is Normal-NC on both
 * sides: a load-acquire is all a reader needs. Numbers of the one ring complete in order; one has passed when
 * (int32_t)(fence - seq) >= 0. */
class A830Irq;

struct A830FenceConfig {
    volatile uint32_t *memptrs;   /* CPU view of the memptrs page: +0 BR RPTR shadow, +4 BR fence, +8 BV RPTR, +12 BV fence */
    A830Irq *irq;                 /* whether the fence interrupt comes; may be null */
    void (*signalled)(void *context);   /* every signal(), interrupt context */
    void *signalled_context;
};
/* How one wait went (optional output). */
struct A830WaitStats {
    uint32_t blocks;      /* thread_block calls */
    uint32_t woken;       /* blocks ended by a wakeup (the fence interrupt) */
    uint32_t slices;      /* blocks ended by the safety slice */
    bool late;            /* completed only after a safety slice: the interrupt did not wake the waiter */
    uint64_t returned;    /* GpuNow() at return */
};

class A830Fence final {
    A830FenceConfig config_{};
    char event_=0;               /* the wait channel */
    uint32_t irq_seq_=0;         /* fence interrupts seen */
    bool started_=false;
public:
    A830Fence()=default;
    A830Fence(const A830Fence &)=delete;
    A830Fence &operator=(const A830Fence &)=delete;
    IOReturn start(const A830FenceConfig &config);
    /* No lock and no MMIO: the bring-up's own submissions. deadline_abs is mach absolute time (a past one checks once). Timeout also
     * when the thread was interrupted. */
    IOReturn wait(uint32_t seq,uint64_t deadline_abs,A830WaitStats *stats=nullptr);
    IOReturn waitNs(uint32_t seq,uint64_t timeout_ns,A830WaitStats *stats=nullptr) {return wait(seq,GpuDeadlineAfterNs(timeout_ns),stats);}
    /* NativeAdrenoRingWaiter::wait: cookie = the fence; observed = the completed number. */
    static IOReturn ringWaiter(void *cookie,uint32_t seq,uint32_t timeout_us,uint32_t *observed);
    /* Primary interrupt context (A830Irq on bit20). */
    void signal();
    void wakeAll() {GpuWakeup(&event_);}
    uint32_t completed() const {return config_.memptrs?__atomic_load_n(&config_.memptrs[1],__ATOMIC_ACQUIRE):0;}
    bool passed(uint32_t seq) const {return static_cast<int32_t>(completed()-seq)>=0;}
    /* No fence interrupt comes: never attached, turned off, or polled. */
    bool polling() const;
    uint32_t irqSeq() const {return __atomic_load_n(&irq_seq_,__ATOMIC_RELAXED);}
};
#endif
