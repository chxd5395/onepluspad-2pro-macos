/* SPDX-License-Identifier: MIT */
/* The DRAM votes against a recorded RPMh and a clock that the test moves. */
#include "GpuHost.h"
#include "Sm8750BandwidthVotes.h"
#include "Sm8750RpmhVote.h"
#include <atomic>
#include <thread>

static int failures;
#define CHECK(x) do {if(!(x)) {std::printf("%s:%d: %s\n",__FILE__,__LINE__,#x);++failures;}} while(0)
using Rate=Sm8750BandwidthRate;
enum : uint32_t {Lowest=Sm8750BandwidthVotes::LowestPeak,Window=Sm8750BandwidthVotes::WindowMs,Hold=Sm8750BandwidthVotes::HoldMs};

/* ---- the kernel */

static std::atomic<uint64_t> clock_ns=1000000000;
struct GpuCall {GpuCallFn function;void *self;std::atomic<bool> pending=false;std::atomic<uint64_t> deadline=0;std::atomic<unsigned> entered=0;};
static GpuCall *calls[2];                             /* at once, later */
static unsigned made;
static std::atomic<unsigned> woken;                    /* times a thread ran */
uint64_t GpuNow(void) {return clock_ns;}
uint64_t GpuNsToAbs(uint64_t ns) {return ns;}
GpuCall *GpuCallAllocate(GpuCallFn function,void *self) {return calls[made++%2]=new GpuCall{function,self};}
bool GpuCallEnter(GpuCall *c) {c->deadline=0;++c->entered;return c->pending.exchange(true);}
bool GpuCallEnterDelayed(GpuCall *c,uint64_t deadline) {c->deadline=deadline;++c->entered;return c->pending.exchange(true);}
bool GpuCallCancel(GpuCall *c) {return c->pending.exchange(false);}
static void run()
{
    for(GpuCall *c:calls)if(c->pending && c->deadline<=clock_ns) {c->pending=false;++woken;c->function(c->self,nullptr);}
}
static void pass(unsigned ms) {for(;ms;--ms) {clock_ns+=1000000;run();}}

static std::vector<std::array<uint32_t,3>> sent;       /* SH0, MC0, ACV */
static int refusal;
extern "C" int sm8750_rpmh_write_batch(uint32_t state,const sm8750_rpmh_cmd *c,unsigned count)
{
    CHECK(!state && count==3);
    if(refusal)return refusal;
    sent.push_back({c[0].data,c[1].data,c[2].data});
    return 0;
}
static uint32_t x(const std::array<uint32_t,3> &vote,unsigned bcm) {return vote[bcm]>>14&0x3fff;}
static uint32_t y(const std::array<uint32_t,3> &vote,unsigned bcm) {return vote[bcm]&0x3fff;}

/* An SM8750's cmd-db: 4800000 Hz a unit, SH0 64 and MC0 16 bytes wide. */
static Sm8750RpmhResources resources()
{
    Sm8750RpmhResources r{};
    r.sh0={0x50008,4800000,64,1,1,8};r.mc0={0x50004,4800000,16,0,1,8};r.acv={0x50000,0,0,0,1,8};
    return r;
}
static const Sm8750RpmhResources res=resources();
static const Sm8750RpmhIo io={nullptr,[](void *,uint32_t) {return 0u;},[](void *,uint32_t,uint32_t) {},[](void *,unsigned) {}};

/* Both clusters at their lowest and the panel at 120 Hz, and the votes there. */
static constexpr Rate Panel={5193179,800000};
struct Quiet {
    Sm8750BandwidthVotes votes;
    Quiet()
    {
        votes.need(SM8750_BANDWIDTH_DISPLAY,Panel);
        CHECK(!votes.start(&io,&res));
        votes.need(SM8750_BANDWIDTH_CPU0,{0,Lowest});votes.need(SM8750_BANDWIDTH_CPU1,{0,Lowest});
        run();pass(Hold);
        CHECK((votes.report().sent==Rate{Panel.average,Lowest}));
        sent.clear();calls[0]->entered=calls[1]->entered=0;woken=0;
    }
};

static void boot()
{
    Sm8750BandwidthVotes votes;
    votes.need(SM8750_BANDWIDTH_DISPLAY,Panel);
    CHECK(sent.empty() && !votes.settle() && sent.empty());
    CHECK(!votes.start(&io,&res) && sent.size()==1);
    /* What Linux votes for the same: 5193179 kB/s in units of 4800, and 4761 MHz of 4 bytes in each of 4 channels, also in units of 4800. */
    CHECK(x(sent[0],0)==1081 && x(sent[0],1)==1081 && y(sent[0],0)==15870 && y(sent[0],1)==15870 && sent[0][2]==0x60000001);
    /* A cluster nobody speaks for may need the most. */
    votes.need(SM8750_BANDWIDTH_CPU0,{0,Lowest});
    pass(2*Hold);
    CHECK(sent.size()==1);
    votes.need(SM8750_BANDWIDTH_CPU1,{0,Lowest});
    pass(Hold-1);
    CHECK(sent.size()==1);
    pass(1);
    CHECK(sent.size()==2 && x(sent[1],1)==1081 && y(sent[1],1)==1823);
    pass(10*Hold);
    CHECK(sent.size()==2);
}
static void moreOnceItLasts()
{
    Quiet q;
    q.votes.need(SM8750_BANDWIDTH_CPU1,{0,3187*4000});
    pass(Window-1);
    CHECK(sent.empty() && !q.votes.settle() && sent.empty());
    pass(1);
    CHECK(sent.size()==1 && (q.votes.report().sent==Rate{Panel.average,3187*4000}) && q.votes.report().raised==1);
    /* Dips shorter than the wait, and the same step again, wake and send nothing. */
    woken=0;
    for(unsigned i=0;i<50;++i) {
        q.votes.need(SM8750_BANDWIDTH_CPU1,{0,Lowest});pass(8);
        q.votes.need(SM8750_BANDWIDTH_CPU1,{0,3187*4000});q.votes.need(SM8750_BANDWIDTH_CPU1,{0,3187*4000});pass(8);
    }
    CHECK(sent.size()==1 && !woken);
    /* Less, by the most that lasted while waiting; then the rest. */
    q.votes.need(SM8750_BANDWIDTH_CPU1,{0,Lowest});pass(Hold/2);
    q.votes.need(SM8750_BANDWIDTH_CPU0,{0,2092*4000});pass(Window);
    q.votes.need(SM8750_BANDWIDTH_CPU0,{0,3686*4000});pass(1);
    q.votes.need(SM8750_BANDWIDTH_CPU0,{0,Lowest});pass(Hold/2);
    CHECK(sent.size()==2 && q.votes.report().sent.peak==2092*4000);
    pass(Hold+1);
    CHECK(sent.size()==3 && q.votes.report().sent.peak==Lowest && q.votes.report().lowered>=2);
}
/* An idle desktop: a cluster is fast for 2 ms at a time. */
static void bursts()
{
    Quiet q;
    for(unsigned i=0;i<100;++i) {
        q.votes.need(SM8750_BANDWIDTH_CPU0,{0,3187*4000});pass(2);
        q.votes.need(SM8750_BANDWIDTH_CPU0,{0,Lowest});pass(98);
    }
    CHECK(sent.empty() && !woken);
    q.votes.need(SM8750_BANDWIDTH_CPU0,{0,3187*4000});pass(20);
    CHECK(sent.size()==1 && q.votes.report().sent.peak==3187*4000 && woken==1);
    /* Nor do they keep a vote up. */
    for(unsigned i=0;i<Hold/10+1;++i) {
        q.votes.need(SM8750_BANDWIDTH_CPU0,{0,Lowest});pass(8);
        q.votes.need(SM8750_BANDWIDTH_CPU0,{0,3187*4000});pass(2);
    }
    CHECK(sent.size()==2 && q.votes.report().sent.peak==Lowest);
}
/* A drop right after a rise that lasted does not put the rise off. */
static void riseThenDrop()
{
    Quiet q;
    q.votes.need(SM8750_BANDWIDTH_CPU0,{0,3686*4000});clock_ns+=Window*1000000;q.votes.need(SM8750_BANDWIDTH_CPU0,{0,Lowest});
    run();
    CHECK(sent.size()==1 && q.votes.report().sent.peak==3686*4000);
    pass(Hold);
    CHECK(sent.size()==2 && q.votes.report().sent.peak==Lowest);
}
static void sums()
{
    Quiet q;
    q.votes.need(SM8750_BANDWIDTH_CPU0,{1000000,1353*4000});q.votes.need(SM8750_BANDWIDTH_CPU1,{2000000,1555*4000});
    pass(Window);
    CHECK((q.votes.report().sent==Rate{Panel.average+3000000,1555*4000}));
    /* A faster mode has its bandwidth before the switch, without waiting for the thread. */
    q.votes.need(SM8750_BANDWIDTH_DISPLAY,{6232000,800000});
    CHECK(!q.votes.settle() && q.votes.report().sent.average==6232000+3000000);
    q.votes.need(SM8750_BANDWIDTH_EXTERNAL,{2458000,800000});      /* a second display adds its own, at once too */
    CHECK(!q.votes.settle() && q.votes.report().sent.average==6232000+2458000+3000000);
    CHECK(!q.votes.park(true) && q.votes.report().sent.average==6232000+2458000 && !q.votes.unpark());
    q.votes.need(SM8750_BANDWIDTH_EXTERNAL,{});
    pass(Hold);
    q.votes.need(9,{0,UINT32_MAX});
    CHECK(q.votes.settle()==0 && q.votes.report().sent.peak==1555*4000);
}
/* Commands to the storage have their DRAM at once, keep it between commands, and none in a sleep. */
static void storage()
{
    Quiet q;
    q.votes.need(SM8750_BANDWIDTH_STORAGE,{0,5836800});run();
    CHECK(sent.size()==1 && (q.votes.report().sent==Rate{Panel.average,5836800}));
    for(unsigned i=0;i<10;++i) {
        q.votes.need(SM8750_BANDWIDTH_STORAGE,{});pass(Hold-1);
        q.votes.need(SM8750_BANDWIDTH_STORAGE,{0,5836800});run();
    }
    CHECK(sent.size()==1);
    CHECK(!q.votes.park(true) && (q.votes.report().sent==Rate{Panel.average,Lowest}) && !q.votes.unpark());
    q.votes.need(SM8750_BANDWIDTH_STORAGE,{});pass(Hold);
    CHECK(q.votes.report().sent.peak==Lowest);
}
static void refused()
{
    Quiet q;
    refusal=49;                                        /* KERN_OPERATION_TIMED_OUT */
    q.votes.need(SM8750_BANDWIDTH_CPU0,{0,2092*4000});
    pass(Window);
    CHECK(sent.empty() && q.votes.report().failed==1 && q.votes.settle()==Sm8750RpmhTimeout);
    refusal=0;
    q.votes.need(SM8750_BANDWIDTH_CPU1,{0,1353*4000});     /* a word that changes nothing leaves that to come */
    pass(Hold);
    CHECK(sent.size()==1 && q.votes.report().sent.peak==2092*4000);
}
static void sleep()
{
    Quiet q;
    q.votes.need(SM8750_BANDWIDTH_CPU1,{0,4761*4000});
    CHECK(!q.votes.park(true) && (q.votes.report().sent==Rate{Panel.average,Lowest}));
    q.votes.need(SM8750_BANDWIDTH_DISPLAY,{});
    CHECK(!q.votes.park(false) && q.votes.report().parked);
    CHECK(sent.back()[0]==0x60004001 && sent.back()[1]==0x20004001 && sent.back()[2]==0x40000000);   /* keepalive, as Linux idles them */
    const size_t before=sent.size();
    q.votes.need(SM8750_BANDWIDTH_CPU1,{0,Lowest});q.votes.need(SM8750_BANDWIDTH_CPU0,{0,1353*4000});
    pass(3*Hold);
    CHECK(sent.size()==before);
    CHECK(!q.votes.unpark() && (q.votes.report().sent==Rate{0,1353*4000}) && !q.votes.report().parked);
    q.votes.need(SM8750_BANDWIDTH_DISPLAY,Panel);
    CHECK(!q.votes.settle() && (q.votes.report().sent==Rate{Panel.average,1353*4000}));
}
/* However the reports and the sender meet, the vote covers the last need once it lasted, and is that need in the end. */
static void together()
{
    Quiet q;
    std::atomic<bool> over=false;
    std::thread sender([&] {while(!over)run();});
    std::thread cluster[2];
    for(unsigned round=0;round<200;++round) {
        for(unsigned d=0;d<2;++d)cluster[d]=std::thread([&,d] {
            for(unsigned i=0;i<200;++i)q.votes.need(SM8750_BANDWIDTH_CPU0+d,{0,(547+(i*(d+3)+round)%7*600)*4000});
        });
        for(auto &t:cluster)t.join();
        const uint32_t a=q.votes.needOf(SM8750_BANDWIDTH_CPU0).peak,b=q.votes.needOf(SM8750_BANDWIDTH_CPU1).peak;
        clock_ns+=Window*1000000;
        CHECK(!q.votes.settle() && q.votes.report().sent.peak>=std::max(a,b));
        clock_ns+=uint64_t(Hold)*2000000;
        CHECK(!q.votes.settle() && q.votes.report().sent.peak>=std::max(a,b));
        clock_ns+=uint64_t(Hold)*2000000;
        CHECK(!q.votes.settle() && q.votes.report().sent.peak==std::max(a,b));
    }
    over=true;sender.join();
}

int main()
{
    boot();moreOnceItLasts();bursts();riseThenDrop();sums();storage();refused();sleep();together();
    if(!failures)std::puts("bandwidth votes: ok");
    return failures!=0;
}
