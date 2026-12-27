/* SPDX-License-Identifier: MIT */
#include "Adreno830Start.h"
#include "Adreno830Status.h"
#include "AppleARMIODevice.h"
#include "GpuUserClient.h"
#include "NativeAdrenoPciIdentity.h"
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSData.h>

/* What the accelerator (AGXAccelerator, the board's) matches on. An Apple GPU is an AppleARMIODevice of the type "sgx", and
 * Unreal Engine looks for one as that. */
class NativeAdrenoGpuPublished final : public AppleARMIODevice {
    OSDeclareFinalStructors(NativeAdrenoGpuPublished)
public:
    IOReturn newUserClient(task_t task,void *security,UInt32 type,OSDictionary *properties,IOUserClient **handler) APPLE_KEXT_OVERRIDE
    {return GpuNewUserClient(this,task,security,type,properties,handler);}
};
OSDefineMetaClassAndFinalStructors(NativeAdrenoGpuPublished,AppleARMIODevice)

static IOService *gService;
static void setBytes(IOService *service,const char *key,const void *bytes,unsigned count)
{
    if(OSData *data=OSData::withBytes(bytes,count)) {service->setProperty(key,data);data->release();}
}
IOReturn GpuPublish(GpuDevice *device,const GpuDeviceConfig &config)
{
    auto *service=new NativeAdrenoGpuPublished;
    if(!service || !service->init() || !service->attach(IOService::getPlatform())) {OSSafeReleaseNULL(service);return kIOReturnNoMemory;}
    service->setName("NativeAdrenoGpu");
    if(const IOReturn status=GpuStart(device,service,config)) {service->detach(IOService::getPlatform());service->release();return status;}
    const NativeAdrenoPciBytes vendor=NativeAdrenoPciLe32(NativeAdrenoPciVendorQualcomm),chip=NativeAdrenoPciLe32(config.info.chip_id);
    setBytes(service,NativeAdrenoPciVendorKey,vendor.b,sizeof vendor.b);
    setBytes(service,NativeAdrenoPciDeviceKey,chip.b,sizeof chip.b);
    setBytes(service,"device_type","sgx",sizeof "sgx");
    __atomic_store_n(&gService,service,__ATOMIC_RELEASE);
    service->registerService();
    return kIOReturnSuccess;
}
extern "C" void adreno830_board_status(const Adreno830Status *status)
{
    if(IOService *const service=__atomic_load_n(&gService,__ATOMIC_ACQUIRE))setBytes(service,"Adreno830Status",status,sizeof *status);
}
