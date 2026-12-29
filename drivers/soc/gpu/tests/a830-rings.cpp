/* SPDX-License-Identifier: MIT */
/* What the kernel core gets from the Adreno 830's rings beyond what every GPU owes it (TurnipMetal's tests/kernel/gpu-device.cpp, which runs on
 * them as well): when the CP goes from ring to ring, and when it counts as stuck. */
#include "GpuRig.h"
#include "A830Clock.h"
#include "AdrenoPM4.h"
#include <list>

using Tags=std::vector<uint32_t>;
static uint64_t now() {return GpuNow();}
static bool stuck(Rig &rig) {return rig.rings.overdue(now()+A830Rings::SwitchNs);}

/* Long jobs of several programs share the GPU's time. One that comes back does not make up for the time it did not want, and one that wants
 * little, again and again, pays for the switches it causes. */
static void shares()
{
    Rig rig;
    Client a(rig,"a"),b(rig,"b"),c(rig,"c");
    const auto aq=a.queue(),bq=b.queue(),cq=c.queue();
    const auto during=[&](uint64_t ms) {const unsigned before=rig.changes;rig.work(ms*1000000);return rig.changes-before;};
    rig.lasts[10]=rig.lasts[20]=100000000;
    rig.lasts[1]=200000000;
    a.submit(aq.handle,{{a.ib(1)}});
    rig.work();                                        /* a alone, for long */
    a.submit(aq.handle,{{a.ib(10)}});
    b.submit(bq.handle,{{b.ib(20)}});
    during(60);
    const uint64_t in_a=rig.rings.used(1),in_b=rig.rings.used(2);
    CHECK(rig.onRing(1)==1 && rig.onRing(2)==1);
    CHECK((in_a>in_b?in_a-in_b:in_b-in_a)<=4*A830Rings::AheadNs);
    rig.work();
    CHECK(rig.ran.size()==3);

    rig.lasts[30]=60000000;
    a.submit(aq.handle,{{a.ib(30)}});
    const unsigned before=rig.changes;
    unsigned small=0;
    rig.settle();
    for(const uint64_t end=now()+UINT64_C(20000000000);rig.onRing(1)+rig.onRing(2)+rig.onRing(3) && now()<end;) {
        if(rig.ran.back()!=30 && c.slot(cq.value_slot)==small)c.submit(cq.handle,{{c.ib(1000+small++)}});
        if(rig.step())rig.interrupt();else rig.settle();
    }
    CHECK(small>=10 && rig.changes-before<=3*(60000000/A830Rings::InterruptNs+8));
}

/* While the desktop never pauses, the others still get their turns. */
static void desktop()
{
    Rig rig;
    Client server(rig,"server",true);
    const auto sq=server.queue();
    std::list<Client> clients;
    for(uint32_t i=0;i<4;++i) {
        Client &c=clients.emplace_back(rig);
        rig.lasts[100+i]=3000000;
        c.submit(c.queue().handle,{{c.ib(100+i)}});
    }
    const uint64_t end=now()+UINT64_C(20000000000);
    while(rig.onRing(1)+rig.onRing(2)+rig.onRing(3) && now()<end) {
        while(rig.onRing(A830Rings::Desktop)<2)server.submit(sq.handle,{{server.ib(3)}});
        if(rig.step())rig.interrupt();else rig.settle();
    }
    for(uint32_t i=0;i<4;++i)CHECK(std::count(rig.ran.begin(),rig.ran.end(),100+i)==1);
}

/* The CP does not get to the desktop's ring: from a job that stands, or from a ring without one. */
static void stuckSwitches()
{
    enum : unsigned {High=A830Rings::Desktop,Low=1};
    Rig rig;
    Client bad(rig,"bad"),good(rig,"good"),server(rig,"server",true);
    const auto bq=bad.queue(),gq=good.queue(),sq=server.queue();
    bad.submit(bq.handle,{{bad.ib(10)}});
    good.submit(gq.handle,{{good.ib(20)}});
    rig.hang_at=10;
    rig.run();
    server.submit(sq.handle,{{server.ib(1)}});
    CHECK(!rig.step() && stuck(rig));
    rig.recover(true);
    rig.run();
    CHECK((rig.ran==Tags{1,20}) && bad.slot(bq.fault_slot)==1);

    rig.slow_switch=true;
    server.submit(sq.handle,{{server.ib(2)}});
    CHECK(!rig.step() && !rig.onRing(Low) && rig.rings.current()==Low);
    rig.slow_switch=false;
    rig.recover(true);
    good.submit(gq.handle,{{good.ib(21)}});
    rig.run();
    CHECK((rig.ran==Tags{1,20,2,21}) && server.slot(sq.value_slot)==2 && !server.slot(sq.fault_slot) && !good.slot(gq.fault_slot));
}

/* With nobody else at work a tick asks for the switch: a long job makes room and goes on, one that hung does not, nor does the desktop's own. */
static void ticks()
{
    Rig rig;
    Client a(rig,"a"),server(rig,"server",true);
    const auto aq=a.queue(),sq=server.queue();
    const auto ticks=[&](unsigned n) {while(n--) {rig.device.tick();rig.settle();}};
    rig.lasts[1]=20000000;
    a.submit(aq.handle,{{a.ib(1)}});
    CHECK(!rig.step());
    ticks(2);
    CHECK(rig.onRing(A830Rings::Desktop)==1 && stuck(rig));
    rig.work();
    CHECK(rig.ran==Tags{1} && rig.changes==3 && !rig.rings.overdue(UINT64_MAX) && !rig.ring_failures);

    rig.hang_at=2;
    a.submit(aq.handle,{{a.ib(2)}});
    rig.run();
    ticks(2);
    CHECK(!rig.step() && stuck(rig));
    rig.recover(true);

    rig.hang_at=3;
    server.submit(sq.handle,{{server.ib(3)}});
    rig.run();
    ticks(2);
    for(const uint64_t end=now()+UINT64_C(5000000000);!stuck(rig) && now()<end;)rig.settle();
    CHECK(!rig.step() && stuck(rig));
}

/* The GPU sleeps with another ring than the desktop's loaded. Nobody touches either before it runs again, and then it begins with the desktop's. */
static void asleep()
{
    Rig rig;
    Client a(rig);
    const auto q=a.queue();
    a.submit(q.handle,{{a.ib(1)}});
    rig.run();
    CHECK(rig.rings.current()==1 && rig.rings.retired()==rig.rings.submitted());
    rig.asleep=true;
    rig.interrupt();
    CHECK(!rig.rings.failed());
    rig.asleep=false;
    rig.restart();
    a.submit(q.handle,{{a.ib(2)}});
    rig.run();
    CHECK((rig.ran==Tags{1,2}) && !rig.rings.failed());
}

/* The GMU took GX while the CP was idle on one ring, and the next job is on another. */
static void collapsed()
{
    Rig rig;
    Client a(rig,"a"),server(rig,"server",true);
    const auto aq=a.queue(),sq=server.queue();
    rig.collapse();
    a.submit(aq.handle,{{a.ib(1)}});
    rig.run();
    CHECK(rig.ran==Tags{1} && rig.changes==1);
    rig.collapse();
    server.submit(sq.handle,{{server.ib(2)}});
    rig.run();
    CHECK((rig.ran==Tags{1,2}) && rig.changes==2 && !rig.rings.failed());
}

/* What the CP writes, 10 s ahead of the CPU, against the moment it wrote it. */
static void clocks()
{
    Rig rig;
    Client a(rig);
    rig.cp_ahead=UINT64_C(192000000);
    const uint64_t iova=a.bo().iova;
    auto *slot=reinterpret_cast<volatile uint64_t *>(rig.cpu(iova,true));
    A830ClockPair pair{};
    unsigned looks=0;
    const uint64_t before=now();
    const auto look=[&] {
        if(++looks%3==0)rig.step();                    /* the CP answers a while after it was asked */
        return now();
    };
    CHECK(!a830PairClocks(rig.rings[A830Rings::Desktop],slot,iova,1000000000,look,&pair));
    CHECK(pair.cpu>=before && pair.cpu<=now());
    const int64_t off=int64_t(GpuTicksToNs(pair.gpu)-GpuTicksToNs(rig.counter(pair.cpu)));
    CHECK(off<1000000 && off>-1000000);
    CHECK(a830PairClocks(rig.rings[A830Rings::Desktop],slot,iova,1000,now,&pair)==kIOReturnTimeout);   /* a CP that stands still */
}

/* The CP between its two rings, without a scheduler: the machine checks who writes what and when. */
static void switching()
{
    enum : unsigned {High=A830Rings::Desktop,Low=1};
    Rig rig;
    Client a(rig);
    A830Rings &rings=rig.rings;
    std::map<uint32_t,GpuIb> ibs;
    const auto put=[&](unsigned ring,uint32_t tag) {
        const GpuIb ib=ibs.try_emplace(tag,ibs.count(tag)?ibs[tag]:a.ib(tag)).first->second;
        uint32_t words[4]={0,uint32_t(ib.iova),uint32_t(ib.iova>>32),ib.dwords},seq;
        CHECK(AdrenoPM4Type7(A8XX_PM4_CP_INDIRECT_BUFFER,3,words)==AdrenoPM4Success);
        return rings[ring].submitFramed(words,4,&seq);
    };
    const auto done=[&](Tags tags) {
        const bool same=rig.ran==tags && !rig.onRing() && rings.retired()==rings.submitted();
        rig.ran.clear();
        return same;
    };
    CHECK(!put(High,1) && !put(Low,2) && rings.current()==High);
    rig.run();
    CHECK(done({1,2}) && rings.current()==Low && rig.changes==1);

    /* High's jobs go in the middle of Low's. What comes during the switch waits for its end, and the GPU counts as busy until then. */
    rig.pause_at=3;
    CHECK(!put(Low,3) && !put(Low,4));
    rig.run();
    rig.slow_switch=true;
    CHECK(!put(High,5) && !put(High,6) && !put(Low,7) && !rig.step());
    rings.look();
    CHECK(rig.ran.empty() && rings.current()==Low && rings.submitted()-rings.retired()==6);
    rig.slow_switch=false;
    rig.run();
    CHECK(done({5,6,3,4,7}) && rig.changes==3);

    /* A job ends while the CP is on its way out: nothing of it is lost. */
    CHECK(!put(Low,8) && rig.step() && !put(High,9));
    rig.run();
    CHECK(done({8,9}));

    /* High's jobs are never left in the middle, nor for Low before it has waited long enough. Its turn ends by itself, in the middle, too. */
    rig.pause_at=10;
    CHECK(!put(High,10));
    rig.run();
    CHECK(!put(Low,20) && !put(Low,21));
    const unsigned changes=rig.changes;
    const uint64_t began=now(),end=began+UINT64_C(10000000000);
    while(rig.onRing(Low) && now()<end) {
        if(rig.onRing(High)<2)CHECK(!put(High,11));
        if(rig.changes<changes+2)rig.pause_at=20;     /* it takes longer than its turn */
        if(rig.step())rig.interrupt();else rig.settle();
    }
    const auto at20=std::find(rig.ran.begin(),rig.ran.end(),20u);
    CHECK(now()-began>=2*A830Rings::PatienceNs+A830Rings::TurnNs && rig.ran[0]==10 && at20[1]==21 && rig.changes>=changes+3);
    rig.run();
    CHECK(rings.current()==High && rig.ran.back()==11);
    rig.ran.clear();

    /* After Low finishes a turn early, an uncontested return to Low must not inherit the old TurnNs window. */
    CHECK(!put(Low,22) && !put(High,23));
    rig.run();
    CHECK(done({23,22}) && !rings.failed() && rig.faults.empty());

    /* The applications' rings take turns, however long their jobs are. */
    const unsigned alone=rig.changes;
    rig.lasts[24]=rig.lasts[25]=30000000;
    CHECK(!put(1,24) && !put(2,25));
    rig.work();
    CHECK(rig.changes-alone>=4 && rig.ran.size()==2);
    rig.ran.clear();

    /* Writes the GMU's fence dropped are given again. */
    CHECK(!put(Low,29));
    rig.run();
    CHECK(done({29}) && rings.current()==Low);
    rig.drops=3;
    CHECK(!put(High,30));
    rig.drops=3;
    rig.run();
    CHECK(done({30}) && !rings.failed());

    /* A switch that never ends, then a write that never arrives: only a recovery helps, and it starts with High. */
    rig.slow_switch=true;
    CHECK(!put(Low,40) && !rig.step() && !rings.overdue(now()) && rings.overdue(now()+A830Rings::SwitchNs) && !rings.failed());
    rig.slow_switch=false;
    rig.recover(false);
    CHECK(rings.current()==High && !rings.overdue(UINT64_MAX) && !put(High,41));
    rig.drops=~0u;
    CHECK(put(High,42) && rings.failed());
    rig.drops=0;
    rig.recover(false);
    rig.ran.clear();
    CHECK(!put(Low,43) && !put(High,44));
    rig.run();
    CHECK(done({44,43}) && !rings.failed() && rig.faults.empty());
}

int main()
{
    std::setvbuf(stdout,nullptr,_IONBF,0);
    shares();desktop();stuckSwitches();ticks();asleep();collapsed();clocks();switching();
    HostShutdown();
    if(!failures)std::puts("a830 rings: ok");
    return failures!=0;
}
