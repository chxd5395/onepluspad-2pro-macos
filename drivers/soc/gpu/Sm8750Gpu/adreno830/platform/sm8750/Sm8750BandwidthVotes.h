/* SPDX-License-Identifier: MIT */
#ifndef SM8750_BANDWIDTH_VOTES_H
#define SM8750_BANDWIDTH_VOTES_H
#include "GpuPlatform.h"
#include "Sm8750Bandwidth.h"
#include "Sm8750Rpmh.h"

struct Sm8750BandwidthRate {
    uint32_t average=0,peak=0;                         /* kB/s: of all channels, of each */
    bool operator==(const Sm8750BandwidthRate &) const=default;
};

/* This processor's vote for the DRAM (Sm8750Bandwidth.h). Until start() it is the boot's. */
class Sm8750BandwidthVotes final {
public:
    enum : uint32_t {
        Channels=Sm8750RpmhDdrChannels,
        LowestPeak=547*4000,                           /* sun.dtsi ddr-freq-table: 547 MHz, 4 bytes wide */
        HighestPeak=4761*4000,
        /* A cluster's rise counts after this: memlat.c dev_data->sample_ms, which this tablet's stock memlat.ko has too. */
        WindowMs=8,
        HoldMs=64,                                     /* Linux icc-bwmon.c: lower after 16 windows of 4 ms below the threshold */
    };
    IOReturn start(const Sm8750RpmhIo *,const Sm8750RpmhResources *);
    void need(unsigned user,Sm8750BandwidthRate);
    int settle();
    /* A system sleep. Only what the display scans stays, and with nothing scanned the keepalive votes alone. */
    int park(bool scanning);
    int unpark();
    Sm8750BandwidthRate needOf(unsigned user) const;
    struct Report {Sm8750BandwidthRate sent;uint32_t raised,lowered,failed;bool parked;};
    Report report();

private:
    enum State : uint8_t {Boot,Running,Parked};
    /* average<<32 | peak. A cluster's is the most it can need until its driver speaks. */
    uint64_t needs_[SM8750_BANDWIDTH_USERS]={0,0,0,HighestPeak,HighestPeak};
    State state_=Boot;
    GpuMutex sending_;                                 /* one vote at a time */
    GpuSpin lock_;                                     /* of what follows */
    Sm8750BandwidthRate heard_[SM8750_BANDWIDTH_USERS],counted_[SM8750_BANDWIDTH_USERS];
    uint64_t rose_[SM8750_BANDWIDTH_USERS]={};         /* since when heard_ is more than counted_; 0: it is not */
    Sm8750BandwidthRate vote_,parked_,high_;           /* high_: the most needed since low_since_ */
    bool low_=false,sent_valid_=false;                 /* low_: less than vote_ is needed */
    uint64_t low_since_=0,window_=0,hold_=0;
    uint64_t retry_=UINT64_MAX,armed_=UINT64_MAX;      /* when a vote that failed is tried again; when later_ comes */
    Report report_{};
    Sm8750RpmhHost host_{};
    GpuCall *now_=nullptr,*later_=nullptr;            /* two: a delayed entry takes the place of an immediate one still pending */

    Sm8750BandwidthRate wanted(const Sm8750BandwidthRate (&of)[SM8750_BANDWIDTH_USERS]) const;
    static Sm8750BandwidthRate most(Sm8750BandwidthRate a,Sm8750BandwidthRate b)
    {return {a.average>b.average?a.average:b.average,a.peak>b.peak?a.peak:b.peak};}
    bool nextLocked(uint64_t now,Sm8750BandwidthRate *send);
    void hearLocked(uint64_t now,unsigned user,Sm8750BandwidthRate);
    void lookLocked(uint64_t now);
    void armLocked();
    int change(State);
    static void call(void *self,void *) {static_cast<Sm8750BandwidthVotes *>(self)->settle();}
};
Sm8750BandwidthVotes &Sm8750Bandwidth();               /* the one behind sm8750_bandwidth() */
#endif
