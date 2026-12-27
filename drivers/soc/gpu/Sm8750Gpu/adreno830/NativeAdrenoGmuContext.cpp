/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoGmuContext.h"
#include <IOKit/IOLib.h>

unsigned NativeAdrenoSmmuOutputBits(uint32_t idr2)
{
    /* Stage-1 output size is ID2.OAS, as arm_smmu_init_domain_context uses smmu->ipa_size; tables and payloads must then lie
     * below it. 40 bits is this driver's own allocation ceiling (SM8750 reports 36). */
    static const uint8_t bits[6]={32,36,40,42,44,48};
    const unsigned code=(idr2>>4)&15;
    if(code>5)return 0;
    return bits[code]>40?40u:bits[code];
}
IOReturn NativeAdrenoGmuContext::bringUp(const NativeAdrenoGmuContextConfig &config,NativeAdrenoGmuContextReport *report)
{
    *report={};
    if(used_)return kIOReturnBusy;
    const NativeAdrenoSmmuProgrammer *programmer=config.programmer;
    if(!programmer || config.slot>127 || config.sid>0x7fff || !config.map)return kIOReturnBadArgument;
    used_=true;
    const unsigned bits=report->output_bits=NativeAdrenoSmmuOutputBits(programmer->id2);
    if(!bits)return report->status=kIOReturnUnsupported;
    /* The PREALLOC ranges (0x4000.., 0x100000.., 0x200000.., 0x300000..) and the persistent, log and HFI areas at 0x60000000
     * (ARCHITECTURE 4.7.2) all lie below 2 GiB. */
    uint64_t root=0;
    IOReturn status=kIOReturnSuccess;
    const auto run=[&](Step step,auto action) {if(!status) {report->step=step;status=action();}};
    run(Allocate,[&] {return space_.prepare({32,bits,GmuContextApertureBytes,0,0},&root);});
    run(Prepare,[&] {return smmu_.prepare(root,config.bank,config.asid,bits,32);});
    run(Program,[&] {
        const ArmSmmu4KStream route{config.slot,config.sid};
        const IOReturn programmed=smmu_.program(programmer,&route,1);
        report->program=*smmu_.programReport();
        return programmed;
    });
    run(Attach,[&] {return smmu_.attach();});
    run(VmAttach,[&] {return smmu_.walk(space_);});
    run(Map,[&] {return config.map(&space_);});
    if(!status)report->step=Ready;
    report->streams=uint32_t(smmu_.streamCount());
    return report->status=status;
}
