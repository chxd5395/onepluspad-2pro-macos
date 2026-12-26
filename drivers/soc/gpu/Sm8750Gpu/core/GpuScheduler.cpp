/* SPDX-License-Identifier: MIT */
#include "GpuDevice.h"
#include "A830Regs.h"
#include "AdrenoPM4.h"
#ifndef ADRENO830_HOST_TEST
#include "FrameTrace.h"
extern "C" ErhaiTraceRing erhai_trace_gpu;
#endif

static bool passed(uint32_t fence,uint32_t seq) {return int32_t(fence-seq)>=0;}
static uint64_t used(const GpuJob *job) {return __atomic_load_n(&job->owner->used,__ATOMIC_RELAXED);}

bool GpuScheduler::init(A830Rings *rings)
{
    rings_=rings;
    return completion_.init();
}

unsigned GpuScheduler::ringFor(GpuJob *job) const
{
    if(__atomic_load_n(&job->marking,__ATOMIC_ACQUIRE) || (job->cold && !job->skipped))return NotYet;
    unsigned ring=job->desktop?unsigned(A830Rings::Desktop):1;
    while(!job->desktop && ring<FreeRing && !(lanes_[ring].depth() && lanes_[ring].owner==job->owner))++ring;
    if(ring!=FreeRing && lanes_[ring].depth()>=RingDepth)return NotYet;
    /* A ring runs its jobs in order, so what waits for one may follow it there. The other rings' have to be done. */
    const auto met=[&](const GpuMoment &moment) {
        return !moment.timeline || moment.timeline->reached()>=moment.value ||
            (ring!=FreeRing && moment.timeline->promised[ring]>=moment.value);
    };
    bool all=met({job->queue,job->value-1});
    for(unsigned i=0;i<job->waitCount();++i)all&=met(job->wait()[i]);
    return all?ring:unsigned(NotYet);
}

/* The one the CP is on, if it can be: there is no switch to wait for. */
unsigned GpuScheduler::freeRing() const
{
    const unsigned current=rings_->current();
    if(current!=A830Rings::Desktop && !lanes_[current].depth())return current;
    for(unsigned ring=1;ring<A830Rings::Count;++ring)if(!lanes_[ring].depth())return ring;
    return NotYet;
}

IOReturn GpuScheduler::emit(GpuJob *job,unsigned on)
{
    NativeAdrenoRing &ring=(*rings_)[on];
    size_t count=0;
    for(unsigned i=0;!job->skipped && i<job->ibs;++i) {
        const GpuIb &ib=job->ib()[i];
        if(i && ib.flags&GpuIbBegins)count+=ring.between(words_+count);
        AdrenoPM4Type7(A8XX_PM4_CP_INDIRECT_BUFFER,3,&words_[count++]);
        words_[count++]=uint32_t(ib.iova);words_[count++]=uint32_t(ib.iova>>32);words_[count++]=ib.dwords;
    }
    if(!count) {AdrenoPM4Type7(A8XX_PM4_CP_NOP,1,&words_[count++]);words_[count++]=0;}
    ring.useContext(job->context);
    const IOReturn status=ring.submitFramed(words_,count,&job->seq);
    if(status)return status;
    job->queue->promised[on]=job->value;
    for(unsigned i=0;i<job->signals;++i) {
        const GpuMoment &moment=job->signal()[i];
        if(moment.value>moment.timeline->promised[on])moment.timeline->promised[on]=moment.value;
    }
#ifndef ADRENO830_HOST_TEST
    ERHAI_TRACE(&erhai_trace_gpu,kErhaiTraceGpuSubmit,job->seq,uint32_t(job->pid),job->context);
#endif
    job->queue->served=++placed_;
    {
        GpuHeld held(completion_);
        Lane &lane=lanes_[on];
        lane.owner=job->owner;
        if(!lane.running.first)lane.busy_since=a830Now();
        lane.running.add(job);
        __atomic_fetch_add(&lane.jobs,1,__ATOMIC_RELAXED);
    }
    return kIOReturnSuccess;
}

IOReturn GpuScheduler::place(bool *placed)
{
    *placed=false;
    if(halted_)return kIOReturnSuccess;
    IOReturn status=kIOReturnSuccess;
    for(;;) {                                          /* a job placed can be what an earlier one waits for */
        GpuJob **best=nullptr;
        unsigned on=NotYet;
        /* The desktop's, then what needs a ring, the program that has had the least first, and only then more for the rings that have
         * work, for one that always got more would never be free. A program's queues take turns. */
        const auto sooner=[&](const GpuJob *job,unsigned ring) {
            if(!best)return true;
            const GpuJob *const than=*best;
            const auto kind=[](unsigned to) {return to==FreeRing?1:to==A830Rings::Desktop?0:2;};
            if(kind(ring)!=kind(on))return kind(ring)<kind(on);
            if(ring==FreeRing && job->owner!=than->owner)return used(job)<used(than);
            return job->queue->served<than->queue->served;
        };
        for(GpuJob **at=&pending_.first;*at;at=&(*at)->next)
            if(const unsigned ring=ringFor(*at);ring!=NotYet && sooner(*at,ring)) {best=at;on=ring;}
        if(!best)break;
        GpuJob *const job=*best,*const next=job->next;
        if(on==FreeRing) {
            if((on=freeRing())==NotYet)break;
            rings_->enter(on,used(job));
        }
        if((status=emit(job,on)))break;
        *best=next;
        if(!next)pending_.last=best;
        *placed=true;
    }
    complete();                                        /* a short one may have passed before it was on the list */
    return status==kIOReturnBusy?kIOReturnSuccess:status;   /* a full ring: its next completion places more */
}

/* Under completion_. */
void GpuScheduler::finish(GpuJob *job,unsigned ring)
{
    GpuTimeline &queue=*job->queue;
    if(job->skipped && queue.faults.slots)queue.faults.slots->store(queue.faults.slot,job->value);
    if(rings_->used(ring)>used(job))__atomic_store_n(&job->owner->used,rings_->used(ring),__ATOMIC_RELAXED);
    queue.run={job->seq,lanes_[ring].busy_since,a830Now()};
    queue.advance(job->value);
    for(unsigned i=0;i<job->signals;++i)job->signal()[i].timeline->advance(job->signal()[i].value);
    __atomic_fetch_sub(&lanes_[ring].jobs,1,__ATOMIC_RELAXED);
    done_.add(job);
}

bool GpuScheduler::complete()
{
    rings_->look();
    GpuHeld held(completion_);
    bool any=false;
    for(unsigned ring=0;ring<A830Rings::Count;++ring) {
        Lane &lane=lanes_[ring];
        const uint32_t fence=(*rings_)[ring].completed();
#ifndef ADRENO830_HOST_TEST
        if(fence!=lane.seen)ERHAI_TRACE(&erhai_trace_gpu,kErhaiTraceGpuRetire,fence,lane.seen,0);
#endif
        lane.seen=fence;
        for(;lane.running.first && passed(fence,lane.running.first->seq);any=true)finish(lane.running.pop(),ring);
    }
    return any;
}

bool GpuScheduler::ran(const GpuMoment &moment,GpuRun *run)
{
    GpuHeld held(completion_);
    if(moment.timeline->value!=moment.value)return false;
    *run=moment.timeline->run;
    return true;
}

GpuJob *GpuScheduler::takeDone()
{
    GpuHeld held(completion_);
    return done_.take();
}

bool GpuScheduler::tick()
{
    if(halted_)return true;
    const unsigned current=rings_->current();
    {
        GpuHeld held(completion_);
        bool alone=true;
        for(unsigned ring=0;ring<A830Rings::Count;++ring) {
            Lane &lane=lanes_[ring];
            const GpuJob *const job=lane.running.first;
            alone&=ring==current?job && job->seq==lane.ticked:!job;
            lane.ticked=job?job->seq:0;
        }
        if(!alone)return true;
        halted_=lanes_[current].running.first->skipped;
    }
    if(halted_)return false;
    uint32_t nop[2]={},seq;
    AdrenoPM4Type7(A8XX_PM4_CP_NOP,1,nop);
    return !(*rings_)[current==A830Rings::Desktop].submitFramed(nop,2,&seq);
}

GpuJob *GpuScheduler::rewind(bool blame,Replay &replay)
{
    complete();
    GpuJob *skipped=nullptr,*rest;
    {
        GpuHeld held(completion_);
        const unsigned current=rings_->current();
        GpuJobList back;
        if(GpuJob *first=lanes_[current].running.first;first && (blame || first->stood)) {
            skipped=lanes_[current].running.pop();
            skipped->skipped=true;
            finish(skipped,current);
        } else if(first)first->stood=true;
        for(Lane &lane:lanes_) {back.add(lane.running);lane.jobs=0;}
        rest=back.first;
    }
    replay={};
    if(skipped)for(unsigned i=0;i<skipped->signals;++i)skipped->signal()[i].timeline->forget();
    GpuJob **last=&rest;
    for(GpuJob *job=rest;job;job=job->next) {
        if(!job->skipped) {
            if(!skipped || job->owner!=skipped->owner)++replay.others;
            else if(job->queue!=skipped->queue)++replay.siblings;
        }
        last=&job->next;
        job->queue->forget();
        for(unsigned i=0;i<job->signals;++i)job->signal()[i].timeline->forget();
    }
    if(rest) {
        *last=pending_.first;
        if(!pending_.first)pending_.last=last;
        pending_.first=rest;
    }
    return skipped;
}
