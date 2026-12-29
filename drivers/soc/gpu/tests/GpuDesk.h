// SPDX-License-Identifier: BSD-2-Clause-Patent
// A window server that draws a frame per refresh, a GPU that takes work / clock for it, and a 120 Hz panel that shows a frame at the first
// refresh after the GPU finished it, around a DCVS that sees what the driver tells it. Time goes in steps of 50 us.
#pragma once
#include "A830PowerFakes.h"
#include <deque>

struct Desk {
    static constexpr uint64_t Step=50000,Refresh=8333333,Margin=500000;
    struct Load {
        double kcycles;            // of a frame
        double fixedMs=0;          // of a frame, whatever the clock
        double startMs=0.5;        // after the refresh
        unsigned everyRefresh=1;
        unsigned ahead=2;          // frames drawn or waiting to be shown at most
    };
    struct Frame {double kcycles,fixedNs;uint64_t since=0,done=0;};
    A830Dcvs &dcvs;
    std::deque<Frame> gpu,shown;   // to be drawn, to be shown
    uint64_t tick=0,busySince=0,taken=0,due=0,refresh=0;
    unsigned frames=0;             // shown
    double khzNs=0,highNs=0,ns=0;  // clock over time, time at 900 MHz or more
    double busyTicks=0;
    bool fresh=true;

    explicit Desk(A830Dcvs &d):dcvs(d) {}
    void count() {frames=0;khzNs=highNs=ns=0;}
    double fps() const {return frames*1e9/ns;}
    double mhz() const {return khzNs/ns/1000;}
    double high() const {return highNs/ns;}

    void run(const Load *load,double ms)
    {
        const uint64_t end=gEnv.now+uint64_t(ms*1e6);
        for(;gEnv.now<end;gEnv.now+=Step) {
            const uint64_t now=gEnv.now;
            if(now/Refresh!=refresh) {
                refresh=now/Refresh;fresh=true;
                if(taken && !shown.empty() && shown.front().done && shown.front().done+Margin/2<=now) {
                    shown.pop_front();taken=0;++frames;
                }
            }
            if(load && fresh && refresh%load->everyRefresh==0 && now%Refresh>=uint64_t(load->startMs*1e6)) {
                fresh=false;
                if(shown.size()<load->ahead) {
                    if(gpu.empty())busySince=now;
                    gpu.push_back({load->kcycles,load->fixedMs*1e6});shown.push_back({});
                    ++gOps.lastSubmitted;dcvs.noteSubmit();tick=now;
                }
            }
            if(!taken && !shown.empty()) {
                taken=now;due=(now/Refresh+1)*Refresh-Margin;
                if(shown.front().done)dcvs.noteFrame(shown.front().since,shown.front().done,due,Refresh);
            }
            const double khz=dcvs.khz(dcvs.level());
            khzNs+=khz*Step;ns+=Step;
            if(khz>=900000)highNs+=Step;
            if(!gpu.empty()) {
                Frame &f=gpu.front();
                busyTicks+=double(A830_XO_HZ)*Step/1e9;gHw.busyTicks=uint64_t(busyTicks);
                if(f.fixedNs>0)f.fixedNs-=Step;
                else f.kcycles-=khz*Step/1e9;
                if(f.fixedNs<=0 && f.kcycles<=0) {
                    gpu.pop_front();++gOps.retired;
                    size_t at=shown.size()-gpu.size()-1;
                    shown[at].since=busySince;shown[at].done=now+Step;
                    if(at==0 && taken)dcvs.noteFrame(busySince,now+Step,due,Refresh);
                }
            }
            if(now>=tick)tick=dcvs.serviceTick(now);
        }
    }
    /* Work that is not shown and that the CPU waits for: it takes cpuMs to begin the next piece. How many a second. */
    double waited(double kcycles,double cpuMs,double ms)
    {
        unsigned pieces=0;
        double left=0;
        uint64_t next=gEnv.now;
        const uint64_t end=gEnv.now+uint64_t(ms*1e6);
        for(;gEnv.now<end;gEnv.now+=Step) {
            const uint64_t now=gEnv.now;
            if(left<=0 && now>=next) {left=kcycles;++gOps.lastSubmitted;dcvs.noteSubmit();tick=now;}
            const double khz=dcvs.khz(dcvs.level());
            khzNs+=khz*Step;ns+=Step;
            if(left>0) {
                busyTicks+=double(A830_XO_HZ)*Step/1e9;gHw.busyTicks=uint64_t(busyTicks);
                left-=khz*Step/1e9;
                if(left<=0) {++gOps.retired;++pieces;next=now+Step+uint64_t(cpuMs*1e6);}
            }
            if(now>=tick)tick=dcvs.serviceTick(now);
        }
        return pieces*1e3/ms;
    }
};
