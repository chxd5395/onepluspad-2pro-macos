/* SPDX-License-Identifier: MIT */
#include "Sm8750BandwidthVotes.h"

Sm8750BandwidthRate Sm8750BandwidthVotes::needOf(unsigned user) const
{
    const uint64_t need=__atomic_load_n(&needs_[user],__ATOMIC_SEQ_CST);
    return {uint32_t(need>>32),uint32_t(need)};
}
Sm8750BandwidthRate Sm8750BandwidthVotes::wanted(const Sm8750BandwidthRate (&of)[SM8750_BANDWIDTH_USERS]) const
{
    uint64_t average=0;
    uint32_t peak=LowestPeak;
    for(const Sm8750BandwidthRate &need:of) {
        average+=need.average;
        if(need.peak>peak)peak=need.peak;
    }
    return {average<UINT32_MAX?uint32_t(average):UINT32_MAX,peak};
}
IOReturn Sm8750BandwidthVotes::start(const Sm8750RpmhIo *drv2,const Sm8750RpmhResources *resources)
{
    if(!sending_.init() || !lock_.init() || !(now_=GpuCallAllocate(call,this)) || !(later_=GpuCallAllocate(call,this)))
        return kIOReturnNoMemory;
    Sm8750RpmhHostInit(&host_,drv2,resources);
    window_=GpuNsToAbs(uint64_t(WindowMs)*1000000);
    hold_=GpuNsToAbs(uint64_t(HoldMs)*1000000);
    return change(Running)?kIOReturnIOError:kIOReturnSuccess;
}

/* Under lock_: USER's new word. A cluster's burst that ends within the window never counted. */
void Sm8750BandwidthVotes::hearLocked(uint64_t now,unsigned user,Sm8750BandwidthRate rate)
{
    heard_[user]=rate;
    if(user<SM8750_BANDWIDTH_CPU0 || most(rate,counted_[user])==counted_[user]) {counted_[user]=rate;rose_[user]=0;}
    else if(!rose_[user])rose_[user]=now;
}
/* Under lock_: what counts by now against what is voted. More at once; less from when it began, by the most that counted since. */
void Sm8750BandwidthVotes::lookLocked(uint64_t now)
{
    for(unsigned user=0;user<SM8750_BANDWIDTH_USERS;++user)
        if(rose_[user] && now-rose_[user]>=window_) {counted_[user]=heard_[user];rose_[user]=0;}
    if(low_ && now-low_since_>=hold_) {vote_=high_;low_=false;}
    const Sm8750BandwidthRate want=wanted(counted_);
    vote_=most(vote_,want);
    if(want==vote_)low_=false;
    else if(low_)high_=most(high_,want);
    else {low_=true;low_since_=now;high_=want;}
}
/* Under lock_: later_ for whatever comes first, and not at all when nothing does. A rise that the vote covers waits for nothing. */
void Sm8750BandwidthVotes::armLocked()
{
    uint64_t at=retry_;
    if(state_==Running) {
        if(low_ && low_since_+hold_<at)at=low_since_+hold_;
        if(!(most(vote_,wanted(heard_))==vote_))
            for(uint64_t rose:rose_)if(rose && rose+window_<at)at=rose+window_;
    }
    if(at==armed_)return;
    armed_=at;
    if(at==UINT64_MAX)GpuCallCancel(later_);
    else GpuCallEnterDelayed(later_,at);
}
void Sm8750BandwidthVotes::need(unsigned user,Sm8750BandwidthRate rate)
{
    const uint64_t need=uint64_t(rate.average)<<32|rate.peak;
    if(user>=SM8750_BANDWIDTH_USERS || __atomic_load_n(&needs_[user],__ATOMIC_RELAXED)==need)return;
    __atomic_store_n(&needs_[user],need,__ATOMIC_SEQ_CST);
    /* change() counts it when it comes before that. */
    if(__atomic_load_n(&state_,__ATOMIC_SEQ_CST)!=Running)return;
    bool send;
    {
        GpuHeld held(lock_);
        const uint64_t now=GpuNow();
        const Sm8750BandwidthRate before=vote_;
        lookLocked(now);                               /* what lasted until now counts, although it ends */
        hearLocked(now,user,rate);
        lookLocked(now);
        armLocked();
        send=!(vote_==before);
    }
    if(send)GpuCallEnter(now_);
}

/* Under lock_. */
bool Sm8750BandwidthVotes::nextLocked(uint64_t now,Sm8750BandwidthRate *send)
{
    if(state_==Boot)return false;
    if(state_==Running)lookLocked(now);
    *send=state_==Parked?parked_:vote_;
    return !sent_valid_ || !(*send==report_.sent);
}
int Sm8750BandwidthVotes::settle()
{
    if(__atomic_load_n(&state_,__ATOMIC_ACQUIRE)==Boot)return Sm8750RpmhOk;
    GpuHeld sending(sending_);
    int status=Sm8750RpmhOk;
    for(Sm8750BandwidthRate rate;;) {
        {
            GpuHeld held(lock_);
            const uint64_t now=GpuNow();
            const bool send=nextLocked(now,&rate);
            if(!send || status) {
                retry_=send?now+hold_:UINT64_MAX;
                armLocked();
                return status;
            }
        }
        status=Sm8750RpmhHostDdr(&host_,rate.average,rate.peak);
        GpuHeld held(lock_);
        if(status)++report_.failed;
        else {
            if(sent_valid_)++(most(rate,report_.sent)==rate?report_.raised:report_.lowered);
            report_.sent=rate;
        }
        sent_valid_=!status;
    }
}

/* ---- the system's sleep */

int Sm8750BandwidthVotes::change(State state)
{
    {
        GpuHeld held(lock_);
        __atomic_store_n(&state_,state,__ATOMIC_SEQ_CST);
        if(state==Running) {
            for(unsigned user=0;user<SM8750_BANDWIDTH_USERS;++user) {heard_[user]=counted_[user]=needOf(user);rose_[user]=0;}
            vote_=wanted(counted_);low_=false;
        }
    }
    return settle();
}
int Sm8750BandwidthVotes::park(bool scanning)
{
    if(__atomic_load_n(&state_,__ATOMIC_ACQUIRE)==Boot)return Sm8750RpmhOk;
    {
        GpuHeld held(lock_);
        const Sm8750BandwidthRate scanned[SM8750_BANDWIDTH_USERS]={needOf(SM8750_BANDWIDTH_DISPLAY),needOf(SM8750_BANDWIDTH_EXTERNAL)};
        parked_=scanning?wanted(scanned):Sm8750BandwidthRate{};
    }
    return change(Parked);
}
int Sm8750BandwidthVotes::unpark()
{
    return __atomic_load_n(&state_,__ATOMIC_ACQUIRE)==Parked?change(Running):int(Sm8750RpmhOk);
}
Sm8750BandwidthVotes::Report Sm8750BandwidthVotes::report()
{
    if(__atomic_load_n(&state_,__ATOMIC_ACQUIRE)==Boot)return {};
    GpuHeld held(lock_);
    Report r=report_;
    r.parked=state_==Parked;
    return r;
}

/* Drivers may speak before the GPU runs and its constructors did. */
static constinit Sm8750BandwidthVotes votes;
Sm8750BandwidthVotes &Sm8750Bandwidth() {return votes;}
extern "C" void sm8750_bandwidth(unsigned user,uint32_t average_kbps,uint32_t peak_kbps) {votes.need(user,{average_kbps,peak_kbps});}
extern "C" int sm8750_bandwidth_settle(void) {return votes.settle();}
