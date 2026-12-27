/* SPDX-License-Identifier: MIT */
#include "A830Fence.h"
#include "A830Irq.h"
#include "A830Regs.h"
#include "Adreno830Status.h"

IOReturn A830Fence::start(const A830FenceConfig &config)
{
    if(started_)return kIOReturnBusy;
    if(!config.memptrs)return kIOReturnBadArgument;
    config_=config;
    started_=true;
    return kIOReturnSuccess;
}

bool A830Fence::polling() const
{
    const A830Irq *irq=config_.irq;
    return !irq || !irq->attached() || irq->off() || irq->polled();
}

/* ARCHITECTURE 4.13.3. assert_wait before the second look at the fence, so a wakeup between the look and thread_block is not lost; the
 * slice only covers a lost interrupt, or stands in for it while polling. */
IOReturn A830Fence::wait(uint32_t seq,uint64_t deadline_abs,A830WaitStats *stats)
{
    A830WaitStats local{};
    A830WaitStats &s=stats?*stats:local;
    s={};
    if(!started_)return kIOReturnNotReady;
    const uint64_t slice=GpuNsToAbs(uint64_t(polling()?A830_FENCE_POLL_SLICE_US:A830_FENCE_WAIT_SLICE_US)*1000);
    bool after_slice=false;
    IOReturn result=kIOReturnTimeout;
    for(;;) {
        const uint64_t now=GpuNow();
        int wait=GpuAssertWait(&event_,deadline_abs>now && deadline_abs-now>slice?now+slice:deadline_abs);
        if(passed(seq) || now>=deadline_abs) {
            if(wait==GpuWaitWaiting)GpuClearWait();
            if(!passed(seq))break;
            result=kIOReturnSuccess;
            if(after_slice) {s.late=true;adreno830_status_add64(&adreno830_status.late_wakeups,1);}
            break;
        }
        if(wait==GpuWaitWaiting) {++s.blocks;wait=GpuBlock();}
        after_slice=wait==GpuWaitTimedOut;
        if(after_slice)++s.slices;
        else if(wait==GpuWaitAwakened)++s.woken;
        else break;                                    /* interrupted */
    }
    s.returned=GpuNow();
    return result;
}

IOReturn A830Fence::ringWaiter(void *cookie,uint32_t seq,uint32_t timeout_us,uint32_t *observed)
{
    A830Fence *fence=static_cast<A830Fence *>(cookie);
    const IOReturn result=fence->waitNs(seq,uint64_t(timeout_us)*1000);
    if(observed)*observed=fence->completed();
    return result;
}

void A830Fence::signal()
{
    __atomic_fetch_add(&irq_seq_,1u,__ATOMIC_RELAXED);
    GpuWakeup(&event_);
    if(config_.signalled)config_.signalled(config_.signalled_context);
}
