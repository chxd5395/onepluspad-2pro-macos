// SPDX-License-Identifier: BSD-2-Clause-Patent
// ErhaiButtons: the three physical keys (power, vol-, vol+), read from the PMICs over SPMI (Buttons.h, SpmiObserver.h) and published
// as a HID Consumer Control (HidReports.h); IOHIDEventDriver turns them into Power / Volume Increment / Volume Decrement.
// The HID class (provenance: UPSTREAM) is the one IOHIDDevice subclass proven against this kernel collection's vtable. A kernel
// thread sleeps until a key's PMIC interrupt, then samples every 10 ms until the keys are up and settled.
//
// erhai-buttons=1 publishes the device; 2 also logs every key edge and report.
// The power key with Sm8750Policy (PowerKey.h): while a Sm8750Policy service is there, a press still down after 1.5 s is a long press
// (the HID Power usage down then, up at the release); released before, Sm8750Policy is asked and either takes it or macOS gets the
// HID Power usage down and up at once. System sleep parks the thread between two samples, gives the interrupts back to the kernel
// (which wakes on the power key) and reads the keys afresh on wake.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <LogLine.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/libkern.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include "Sm8750SpmiObserver.h"
#include "Buttons.h"
#include "HidReports.h"
#include "KeyCombo.h"
#include "PowerKey.h"
#include "Sm8750DisplayFollow.h"
#include "Sm8750PmicIrq.h"
#include "TouchRotation.h"
#include "../../../common/privilege/CallerPrivilege.h"
#include <Sm8750PowerContract.h>

using namespace erhaibuttons;
using namespace sm8750spmi;

extern "C" {
// Post-mortem breadcrumb (also in the console log): the last start stage reached, negative when it failed there.
volatile int32_t erhai_buttons_stage = 0;
}

namespace {

constexpr const char *kButtonsRotation = "erhai-buttons-rotation";
constexpr const char *kScreenshots = "erhai-buttons-screenshots";   // a count, and the one property change this service messages

struct Args {
  uint32_t level;   // erhai-buttons
};
Args gArgs;

uint32_t bootArg(const char *name, uint32_t fallback)
{
  uint32_t v = fallback;
  if (!PE_parse_boot_argn(name, &v, sizeof v)) v = fallback;
  return v;
}

void readArgs()
{
  gArgs.level = bootArg("erhai-buttons", 0);
}

// Explicit ldr/str, as Sm8750Dwc3 does: every store from a general register.
inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}
inline void wr32(uintptr_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]" ::"r"(v), "r"(a) : "memory"); }

struct Region {
  IOMemoryMap *map;
  uintptr_t va;
};

bool mapRegion(Region &r, uint64_t pa, uint64_t bytes)
{
  if (r.va) return true;
  const uint64_t base = pa & ~0xfffull, length = ((pa + bytes + 0xfff) & ~0xfffull) - base;
  IODeviceMemory *m = IODeviceMemory::withRange(base, length);
  r.map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  r.va = r.map ? uintptr_t(r.map->getVirtualAddress()) + uintptr_t(pa - base) : 0;
  return r.va != 0;
}

void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  erhai_log::vlogf("ErhaiButtons: ", fmt, ap);
  va_end(ap);
}

void stage(int32_t value, const char *what)
{
  erhai_buttons_stage = value;
  note("%s %d: %s", value < 0 ? "FAILED at stage" : "stage", value < 0 ? -value : value, what);
}

uint64_t nowMs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000;
}

// The SPMI arbiter's three windows, and SpmiObserver.h's Io over them.
Region gCore, gCnfg, gObsv;

uintptr_t windowBase(Window w) { return w == Window::core ? gCore.va : w == Window::cnfg ? gCnfg.va : gObsv.va; }
uint32_t ioRd(void *, Window w, uint32_t offset) { return rd32(windowBase(w) + offset); }
void ioWr(void *, Window w, uint32_t offset, uint32_t value) { wr32(windowBase(w) + offset, value); }
void ioDelay(void *, unsigned us) { IODelay(us); }
const Io gIo = {nullptr, ioRd, ioWr, ioDelay};

// The keys' two peripherals as Sm8750PmicIrq.h's Bus: 0 PON, 1 the GPIO.
enum : unsigned { kPon = 0, kGpio = 1, kPeripherals = 2 };
constexpr uint8_t kKeyBits[kPeripherals] = {kPonKeys, kGpioKeys};
struct Peripherals {
  int apid[kPeripherals];
  Region channel[kPeripherals];

  uint32_t arbiter(unsigned i, uint32_t offset) { return rd32(channel[i].va + offset); }
  void arbiterWrite(unsigned i, uint32_t offset, uint32_t value)
  {
    wr32(channel[i].va + offset, value);
    __asm__ volatile("dsb sy" ::: "memory");
  }
  bool read(unsigned i, uint8_t reg, uint8_t *v, unsigned n) { return spmiRead(gIo, apid[i], reg, v, n) == ReadResult::ok; }
  bool write(unsigned i, uint8_t reg, const uint8_t *v, unsigned n)
  {
    const uintptr_t ch = channel[i].va;
    for (unsigned tries = 0; tries <= kRetries; ++tries) {   // each of these registers may be written twice with the same value
      if (tries) IODelay(kRetryGapUs);
      if (sm8750spmi::write([ch](uint32_t o) { return rd32(ch + o); }, [ch](uint32_t o, uint32_t value) { wr32(ch + o, value); },
                            [](unsigned us) { IODelay(us); }, reg, v, n) == Result::ok)
        return true;
    }
    return false;
  }
};
Peripherals gKeys;

// The arbiter's line on its way to the GIC (Linux drivers/irqchip/qcom-pdc.c, pdc_v3_2): PDC pin 1 as level-high and enabled, its
// SPI level. The kernel's suspend turns the pin off again when it is done with it.
bool routeLine()
{
  using namespace sm8750irq;
  static Region pdc, spiCfg;
  const uint32_t spi = uint32_t(pdcSpi(kPdcSpmiArbiter));
  if (!mapRegion(pdc, kPdc, 0x1000) || !mapRegion(spiCfg, kPdcSpiCfg, kPdcSpiCfgBytes)) return false;
  const uintptr_t pin = pdc.va + pdcIrqCfg(kPdcSpmiArbiter), level = spiCfg.va + 4 * (spi / 32);
  wr32(level, rd32(level) | 1u << (spi % 32));
  wr32(pin, (rd32(pin) & ~7u) | 4u | 1u << 3);
  __asm__ volatile("dsb sy" ::: "memory");
  return true;
}

}  // namespace

// ------------------------------------------------------------------------------------------------------ the HID device
// An IOHIDDevice subclass (UPSTREAM) with what a device says about itself taken from HidReports.h's DeviceInfo.
class ErhaiButtonsHID : public IOHIDDevice {
  OSDeclareDefaultStructors(ErhaiButtonsHID)

public:
  Kind fKind = Kind::buttons;

  IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override;
  OSString *newTransportString() const override { return OSString::withCString("SPMI"); }
  OSString *newManufacturerString() const override { return OSString::withCString("UniXNU"); }
  OSString *newProductString() const override { return OSString::withCString(deviceInfo(fKind).product); }
  OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(kVendorId, 32); }
  OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(deviceInfo(fKind).productId, 32); }
  OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(0x50490000u | unsigned(fKind), 32); }
  OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(deviceInfo(fKind).usagePage, 32); }
  OSNumber *newPrimaryUsageNumber() const override { return OSNumber::withNumber(deviceInfo(fKind).usage, 32); }
};

OSDefineMetaClassAndStructors(ErhaiButtonsHID, IOHIDDevice)

IOReturn ErhaiButtonsHID::newReportDescriptor(IOMemoryDescriptor **descriptor) const
{
  const DeviceInfo &info = deviceInfo(fKind);
  *descriptor = IOBufferMemoryDescriptor::withBytes(info.descriptor, info.descriptorBytes, kIODirectionNone);
  return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
}

// ------------------------------------------------------------------------------------------------------------ the service
class ErhaiButtons : public IOService {
  OSDeclareDefaultStructors(ErhaiButtons)

  ErhaiButtonsHID *fButtons = nullptr;
  IONotifier *fPublished = nullptr;
  sm8750irq::SpiLine fLine{};
  sm8750irq::Waiter fWake{};
  volatile uint32_t fTaken = 0;   // the peripherals whose interrupt came since the thread last cleared their latches
  bool fInterrupt = false;        // both peripherals' interrupts arrive
  Debounce fFilter;
  VolumeKeys fVolume;
  uint8_t fDown = 0, fSent = 0, fPon = 0, fGpio = 0;
  uint64_t fSamples = 0, fStartMs = 0;
  uint32_t fReadErrors = 0, fEdges = 0, fReports = 0, fSendErrors = 0;
  KeyCombo fCombo;
  uint32_t fScreenshots = 0;
  sm8750display::Follow fDisplay;
  // the power key with Sm8750Policy (PowerKey.h)
  PowerKey fPower;
  IOService *fPolicy = nullptr;   // Sm8750Policy, looked up until found, then kept
  uint32_t fPolicyTaken = 0, fPolicyPassed = 0;
  // system sleep: the thread parks between kOff and kOn
  IOLock *fLock = nullptr;
  bool fRunning = false, fSleepWanted = false, fParked = false, fWentOff = false;
  uint32_t fSleeps = 0;

  bool probeKeys();
  bool publishButtons();
  bool arm();
  void disarm();
  static void interrupt(void *self);
  bool sample();
  void send(uint8_t keys);
  IOService *policy();
  void askPolicy(uint32_t heldMs, uint8_t report);
  bool park();
  void describe(uint64_t seconds);
  static void keyThread(void *self, wait_result_t);
  static bool eventServicePublished(void *target, void *refCon, IOService *service, IONotifier *notifier);

public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  bool start(IOService *provider) override;
  IOReturn setProperties(OSObject *properties) override;
  IOReturn setPowerState(unsigned long state, IOService *device) override;
};

OSDefineMetaClassAndStructors(ErhaiButtons, IOService)

IOService *ErhaiButtons::probe(IOService *provider, SInt32 *score)
{
  readArgs();
  if (!gArgs.level || !OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
  return IOService::probe(provider, score);
}

bool ErhaiButtons::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  note("start: erhai-buttons=%u: power, vol-, vol+ over SPMI, on the PMIC's interrupts, debounce %u ms", gArgs.level, kDebounceMs);
  setProperty("erhai-buttons", gArgs.level, 32);
  if (!probeKeys() || !publishButtons()) {
    setProperty("erhai-buttons-stage", uint64_t(uint32_t(erhai_buttons_stage)), 32);
    return true;   // stays attached and does nothing more
  }
  stage(5, "key thread");
  fStartMs = nowMs();
  fLock = IOLockAlloc();
  (void)fDisplay.start(nullptr, nullptr);
  thread_t thread = nullptr;
  if (!fLock || kernel_thread_start(keyThread, this, &thread) != KERN_SUCCESS) {
    stage(-5, "key thread: kernel_thread_start");
    return true;
  }
  thread_deallocate(thread);
  fRunning = true;
  registerService();
  stage(6, "running: the keys go to macOS as consumer usages Power 0x30, Volume Increment 0xE9, Volume Decrement 0xEA");
  setProperty("erhai-buttons-stage", uint64_t(uint32_t(erhai_buttons_stage)), 32);
  note("power key: held back for Sm8750Policy while its service is there (a press under 1.5 s goes to it on the release, a longer "
       "one to macOS), else reported as it happens; system sleep: the key thread parks while suspended (power tree joined: %#x)",
       sm8750power::join(this));
  return true;
}

// Stages 1-3: the arbiter, the two key peripherals' APIDs, and their registers once (proof that the reads work).
bool ErhaiButtons::probeKeys()
{
  stage(1, "map the SPMI arbiter (core 0x0c400000, cnfg 0x0c42d000, obsv 0x0c440000)");
  if (!mapRegion(gCore, kSpmiCore, kSpmiCoreBytes) || !mapRegion(gCnfg, kSpmiCnfg, kSpmiCnfgBytes) ||
      !mapRegion(gObsv, kSpmiObsv, kSpmiObsvBytes)) {
    stage(-1, "cannot map the SPMI arbiter");
    return false;
  }
  stage(2, "SPMI arbiter v7 and the APIDs of PON (PPID 0x013) and PM8550 GPIO6 (PPID 0x18d)");
  const Arbiter arbiter = spmiArbiter(gIo);
  note("SPMI arbiter version %08x, %u peripherals%s", arbiter.version, arbiter.count, arbiter.v7 ? "" : ": not the v7 layout");
  if (!arbiter.v7) {
    stage(-2, "not an SPMI arbiter v7: nothing read");
    return false;
  }
  const Apid pon = spmiFindApid(gIo, arbiter, kPonPpid), gpio = spmiFindApid(gIo, arbiter, kGpioPpid);
  note("PON (SID 0 0x1300) APID %d owner EE %u; GPIO6 (SID 1 0x8d00) APID %d owner EE %u", pon.apid, pon.owner, gpio.apid, gpio.owner);
  if (pon.apid < 0 || gpio.apid < 0) {
    stage(-2, "a key peripheral is not in the APID map");
    return false;
  }
  gKeys.apid[kPon] = pon.apid;
  gKeys.apid[kGpio] = gpio.apid;
  for (unsigned i = 0; i < kPeripherals; ++i)
    if (!mapRegion(gKeys.channel[i], sm8750pmic::kChannels + uint64_t(sm8750pmic::kChannelBytes) * uint32_t(gKeys.apid[i]),
                   sm8750pmic::kChannelBytes)) {
      stage(-2, "cannot map a key peripheral's channel");
      return false;
    }

  stage(3, "raw key registers, read once");
  struct Raw {
    const char *what;
    int apid;
    uint8_t reg, value;
    ReadResult result;
    uint32_t status;
  } raw[] = {
    {"PON type", gKeys.apid[kPon], kRegType, 0, ReadResult::timeout, 0},
    {"PON subtype", gKeys.apid[kPon], kRegSubtype, 0, ReadResult::timeout, 0},
    {"PON rt", gKeys.apid[kPon], kRegRtStatus, 0, ReadResult::timeout, 0},
    {"GPIO6 type", gKeys.apid[kGpio], kRegType, 0, ReadResult::timeout, 0},
    {"GPIO6 subtype", gKeys.apid[kGpio], kRegSubtype, 0, ReadResult::timeout, 0},
    {"GPIO6 rt", gKeys.apid[kGpio], kRegRtStatus, 0, ReadResult::timeout, 0},
    {"GPIO6 mode", gKeys.apid[kGpio], kRegGpioMode, 0, ReadResult::timeout, 0},
    {"GPIO6 enable", gKeys.apid[kGpio], kRegGpioEnable, 0, ReadResult::timeout, 0},
  };
  char line[300];
  size_t used = 0;
  line[0] = 0;
  for (Raw &r : raw) {
    r.result = spmiRead8(gIo, r.apid, r.reg, &r.value, &r.status);
    if (used < sizeof line) {
      if (r.result == ReadResult::ok)
        used += size_t(snprintf(line + used, sizeof line - used, "%s%s [%02x] %02x", used ? ", " : "", r.what, r.reg, r.value));
      else
        used += size_t(snprintf(line + used, sizeof line - used, "%s%s [%02x] %s (status %08x)", used ? ", " : "", r.what, r.reg,
                                resultName(r.result), r.status));
    }
  }
  note("raw: %s", line);
  if (raw[2].result != ReadResult::ok || raw[5].result != ReadResult::ok) {
    stage(-3, "the key status registers (PON 0x1310, GPIO6 0x8d10) cannot be read");
    return false;
  }
  fPon = raw[2].value;
  fGpio = raw[5].value;
  const uint8_t keys = decodeKeys(fPon, fGpio);
  note("keys now: power %s, vol- %s, vol+ %s (PON [10] %02x bits 7/6, GPIO6 [10] %02x bit 0 active low)%s",
       keys & kKeyPower ? "DOWN" : "up", keys & kKeyVolumeDown ? "DOWN" : "up", keys & kKeyVolumeUp ? "DOWN" : "up", fPon, fGpio,
       keys ? "; a key down now is reported only after it has been up once" : "");
  return true;
}

// Stage 4: the buttons' IOHIDDevice under this service: OSTypeAlloc, init, attach, start (UPSTREAM).
bool ErhaiButtons::publishButtons()
{
  stage(4, "HID device: Consumer Control (Power, Volume Increment, Volume Decrement)");
  ErhaiButtonsHID *hid = OSTypeAlloc(ErhaiButtonsHID);
  if (hid) hid->fKind = Kind::buttons;
  if (!hid || !hid->init(nullptr)) {
    OSSafeReleaseNULL(hid);
    stage(-4, "HID device: init");
    return false;
  }
  hid->setProperty(kIOHIDBuiltInKey, true);
  if (!hid->attach(this)) {
    OSSafeReleaseNULL(hid);
    stage(-4, "HID device: attach");
    return false;
  }
  if (!hid->start(this)) {
    hid->detach(this);
    OSSafeReleaseNULL(hid);
    stage(-4, "HID device: IOHIDDevice::start");
    return false;
  }
  fButtons = hid;
  note("HID device %s: vendor %#x product %#x, usage %#x/%#x, %u-byte descriptor, registry ID %#llx", deviceInfo(Kind::buttons).product,
       kVendorId, kProductButtons, deviceInfo(Kind::buttons).usagePage, deviceInfo(Kind::buttons).usage,
       deviceInfo(Kind::buttons).descriptorBytes, hid->getRegistryEntryID());
  // IOHIDEventDriver on the device's IOHIDInterface is what turns the reports into key events: say when it is there.
  if (OSDictionary *matching = IOService::serviceMatching("IOHIDEventService")) {
    fPublished = IOService::addMatchingNotification(gIOFirstPublishNotification, matching, eventServicePublished, this, nullptr);
    matching->release();
  }
  return true;
}

bool ErhaiButtons::eventServicePublished(void *, void *, IOService *service, IONotifier *)
{
  for (IOService *provider = service->getProvider(); provider; provider = provider->getProvider())
    if (OSDynamicCast(ErhaiButtonsHID, provider)) {
      IOService *interface = service->getProvider();
      note("event service %s published on %s of %s: macOS has the keys", service->getMetaClass()->getClassName(),
           interface ? interface->getMetaClass()->getClassName() : "-", deviceInfo(static_cast<ErhaiButtonsHID *>(provider)->fKind).product);
      break;
    }
  return true;
}

// Primary interrupt context: the arbiter's line released, the thread woken; it clears the latch in the PMIC.
void ErhaiButtons::interrupt(void *self)
{
  ErhaiButtons *input = static_cast<ErhaiButtons *>(self);
  uint32_t taken = 0;
  for (unsigned i = 0; i < kPeripherals; ++i)
    if (sm8750pmic::take(gKeys, i)) taken |= 1u << i;
  if (taken) __atomic_fetch_or(&input->fTaken, taken, __ATOMIC_RELEASE);
  if (taken || input->fLine.stray()) input->fWake.kick();
}

// Both edges of every key. First each peripheral triggers once on the level its keys have now, which proves the way from the PMIC to
// the handler: a power key nobody hears would leave the tablet dark. True: proven, and the edges are armed.
bool ErhaiButtons::arm()
{
  using namespace sm8750pmic;
  const uint32_t id = sm8750irq::intid(uint32_t(sm8750irq::pdcSpi(sm8750irq::kPdcSpmiArbiter)));
  if (!routeLine()) return false;
  if (fLine.up) fLine.enable();
  else if (fLine.attach(id, false, interrupt, this) != kIOReturnSuccess) {
    note("INTID %u (the PMIC arbiter) is not to be had (%#x): the keys are polled every %u ms", id, fLine.result, kIdlePollMs);
    return false;
  }
  uint32_t wanted = 0;
  bool ok = true;
  __atomic_store_n(&fTaken, 0u, __ATOMIC_RELEASE);
  for (unsigned i = 0; i < kPeripherals; ++i) {
    uint8_t level = 0;
    if (!kKeyBits[i]) continue;
    wanted |= 1u << i;
    ok = ok && gKeys.read(i, kRegRtStatus, &level, 1) && enable(gKeys, i, kKeyBits[i], [&](Trigger t) { return levelNow(t, kKeyBits[i], level); });
  }
  const uint64_t end = nowMs() + 20;
  uint32_t taken;
  for (;;) {
    const uint32_t seen = fWake.now();
    taken = __atomic_load_n(&fTaken, __ATOMIC_ACQUIRE);
    const uint64_t now = nowMs();
    if (taken == wanted || now >= end) break;
    fWake.wait(seen, uint32_t(end - now));
  }
  for (unsigned i = 0; i < kPeripherals; ++i)
    if (kKeyBits[i]) ok = enable(gKeys, i, kKeyBits[i], [&](Trigger t) { return bothEdges(t, kKeyBits[i]); }) && ok;
  if (!ok || taken != wanted || !fLine.live())
    note("the PMIC's interrupts are not proven (taken %#x of %#x, writes %s, INTID %u count %llu, strays %llu): the keys are polled every "
         "%u ms", taken, wanted, ok ? "ok" : "FAILED", id, (unsigned long long)fLine.count(), (unsigned long long)fLine.strays, kIdlePollMs);
  else note("the PMIC's interrupts arrive (INTID %u, APIDs %d and %d)", id, gKeys.apid[kPon], gKeys.apid[kGpio]);
  return ok && taken == wanted;
}

void ErhaiButtons::disarm()
{
  for (unsigned i = 0; i < kPeripherals; ++i)
    if (kKeyBits[i]) (void)sm8750pmic::disable(gKeys, i, kKeyBits[i]);
  fLine.disable();
}

void ErhaiButtons::keyThread(void *self, wait_result_t)
{
  ErhaiButtons *input = static_cast<ErhaiButtons *>(self);
  uint64_t nextDescribe = 15000;
  sm8750irq::WakeStats wakes = sm8750irq::wakeStats(sm8750irq::wakeLogMs());
  input->fInterrupt = input->arm();
  for (;;) {
    const uint32_t seen = input->fWake.now();
    if (input->park()) {   // woken from a system sleep: the keys read afresh, as at start
      input->fFilter = Debounce();
      input->fCombo.reset();
      input->fPower.reset();
      input->fInterrupt = input->arm();
      note("wake %u: the keys are read afresh (a key down now is reported only after it has been up once)", input->fSleeps);
    }
    const uint32_t taken = __atomic_exchange_n(&input->fTaken, 0u, __ATOMIC_ACQ_REL);
    bool again = false;
    for (unsigned i = 0; i < kPeripherals; ++i)
      if (taken & (1u << i) && !sm8750pmic::rearm(gKeys, i, kKeyBits[i])) {
        __atomic_fetch_or(&input->fTaken, 1u << i, __ATOMIC_RELEASE);
        again = true;
      }
    if (!input->sample()) again = true;
    const uint64_t now = nowMs(), elapsed = now - input->fStartMs;
    if (elapsed >= nextDescribe) {
      input->describe(elapsed / 1000);
      nextDescribe = nextDescribe < 60000 ? 60000 : nextDescribe + 300000;
    }
    sm8750irq::WakeStats::Window w;
    if (wakes.due(now, &w))
      note("idle: %u wakeups in %u s, irq %u (timer %u; %s)", w.wakeups, w.seconds, w.irqs + w.kicks, w.timeouts,
           input->fInterrupt && input->fLine.live() ? "interrupt" : "polled");
    const bool woke = input->fWake.wait(seen, nextSampleMs(input->fFilter.busy(), again, input->fInterrupt && input->fLine.live()));
    wakes.count(woke ? sm8750irq::Woke::irq : sm8750irq::Woke::timeout);
  }
}

IOReturn ErhaiButtons::setProperties(OSObject *properties)
{
  auto *dict = OSDynamicCast(OSDictionary, properties);
  auto *value = dict ? dict->getObject(kButtonsRotation) : nullptr;
  if (!value) return IOService::setProperties(properties);
  auto *number = OSDynamicCast(OSNumber, value);
  if (!number || dict->getCount() != 1) return kIOReturnBadArgument;
  if (callerPrivilege(current_task()) == CallerPrivilege::None) return kIOReturnNotPrivileged;
  const uint64_t degrees = number->unsigned64BitValue();
  if (degrees > 270 || !pat_valid(uint32_t(degrees))) return kIOReturnBadArgument;
  return setProperty(kButtonsRotation, degrees, 32) ? kIOReturnSuccess : kIOReturnNoMemory;
}

// One look at the keys. False: they could not be read, or a report did not get through.
bool ErhaiButtons::sample()
{
  uint8_t pon = 0, gpio = 0;
  uint32_t status = 0;
  ReadResult result = spmiRead8(gIo, gKeys.apid[kPon], kRegRtStatus, &pon, &status);
  const char *which = "PON 0x1310";
  if (result == ReadResult::ok) {
    result = spmiRead8(gIo, gKeys.apid[kGpio], kRegRtStatus, &gpio, &status);
    which = "GPIO6 0x8d10";
  }
  const bool valid = result == ReadResult::ok;
  ++fSamples;
  if (valid) {
    fPon = pon;
    fGpio = gpio;
  } else if (++fReadErrors <= 5 || fReadErrors % 1000 == 0) {
    note("read error %u: %s %s (status %08x); the keys stay as they were", fReadErrors, which, resultName(result), status);
  }
  const uint64_t at = nowMs();
  const uint8_t down = fFilter.update(valid, decodeKeys(pon, gpio), at);
  if (const uint8_t changed = down ^ fDown) {
    fVolume.latch(down, fDown, [this] {
      OSObject *value = copyProperty(kButtonsRotation);
      auto *angle = OSDynamicCast(OSNumber, value);
      // Before the first confirmed angle keep the board's original usages.
      const uint32_t degrees = angle ? angle->unsigned32BitValue() : UINT32_MAX;
      OSSafeReleaseNULL(value);
      return degrees;
    });
    fDown = down;
    for (uint8_t bit = 1; bit & kKeysAll; bit = uint8_t(bit << 1)) {
      if (!(changed & bit)) continue;
      ++fEdges;
      if (gArgs.level >= 2)
        note("key %s %s (PON [10] %02x, GPIO6 [10] %02x)", keyName(bit), down & bit ? "down" : "up", fPon, fGpio);
    }
  }
  // In the dark the power key turns the screen on, whatever is down with it.
  const ComboStep combo = fCombo.update(down, !fDisplay.dark() && policy(), at);
  if (combo.screenshot) {
    fPower.reset();
    setProperty(kScreenshots, uint64_t(++fScreenshots), 32);
    messageClients(kIOMessageServicePropertyChange, const_cast<char *>(kScreenshots));
    note("power and volume: screenshot %u", fScreenshots);
  }
  // The power key (PowerKey.h): with Sm8750Policy there at the press it is held back; a short press is Sm8750Policy's to take.
  const bool power = combo.keys & kKeyPower;
  const bool hold = fPower.starts(power) && policy();
  uint32_t heldMs = 0;
  const uint32_t longs = fPower.longPresses();
  const PowerStep step = fPower.update(power, hold, at, &heldMs);
  const uint8_t report = fPower.report(fVolume.map(combo.keys), kKeysAll);
  if (combo.pulseNear) send(uint8_t(report | fVolume.map(kKeyNearVolume)));
  if (step == PowerStep::ask) askPolicy(heldMs, report);
  else if (fPower.longPresses() != longs)
    note("power key: held %u ms: a long press, macOS's (HID Power usage down now, up at the release)", kLongPressMs);
  if (report != fSent) send(report);
  return valid && report == fSent;
}

// Sm8750Policy's service by class (no link dependency): looked up while a key is down until found, then kept (a kext of the
// collection never unloads). Absent (sm8750-policy=0: it does not probe), the power key is reported as it happens.
IOService *ErhaiButtons::policy()
{
  if (fPolicy) return fPolicy;
  OSDictionary *match = IOService::serviceMatching("Sm8750Policy");
  fPolicy = match ? IOService::copyMatchingService(match) : nullptr;
  OSSafeReleaseNULL(match);
  if (fPolicy) note("power key: Sm8750Policy found: a press under %u ms is asked of it on the release (docs/policy.md 5.1)", kLongPressMs);
  return fPolicy;
}

// A held-back short press ended: Sm8750Policy takes it (sleep now, or a display wake), else macOS gets the Power usage down and up now.
void ErhaiButtons::askPolicy(uint32_t heldMs, uint8_t report)
{
  const IOReturn r = fPolicy ? fPolicy->callPlatformFunction("sm8750-policy-power-key", false, reinterpret_cast<void *>(uintptr_t(heldMs)),
                                                             nullptr, nullptr, nullptr)
                             : kIOReturnUnsupported;
  if (r == kIOReturnSuccess) {
    ++fPolicyTaken;
    note("power key: short press %u ms: Sm8750Policy took it", heldMs);
    return;
  }
  ++fPolicyPassed;
  note("power key: short press %u ms: macOS's (HID Power usage)", heldMs);
  send(uint8_t(report | kKeyPower));
  send(report);
}

// setPowerState(kOff) asks the key thread to stop; it parks here, between two samples, until kOn. True after a park (a wake).
bool ErhaiButtons::park()
{
  if (!__atomic_load_n(&fSleepWanted, __ATOMIC_ACQUIRE)) return false;
  IOLockLock(fLock);
  const bool parking = fSleepWanted;
  if (parking) {
    disarm();   // from here to kOn the arbiter's line is the kernel's
    fParked = true;
    IOLockWakeup(fLock, &fParked, false);
    while (fSleepWanted) IOLockSleep(fLock, &fSleepWanted, THREAD_UNINT);
    fParked = false;
  }
  IOLockUnlock(fLock);
  return parking;
}

// off = the key thread parked (the PMIC keys are the kernel's while suspended); on = the thread runs again.
IOReturn ErhaiButtons::setPowerState(unsigned long state, IOService *)
{
  if (!fRunning) return sm8750power::kAckNow;
  if (state == sm8750power::kOff) {
    IOLockLock(fLock);
    __atomic_store_n(&fSleepWanted, true, __ATOMIC_RELEASE);
    fWake.kick();
    uint64_t deadline = 0;
    clock_interval_to_deadline(500, kMillisecondScale, &deadline);
    while (!fParked && IOLockSleepDeadline(fLock, &fParked, deadline, THREAD_UNINT) != THREAD_TIMED_OUT) {
    }
    const bool parked = fParked;
    IOLockUnlock(fLock);
    fWentOff = true;
    note("sleep %u: %s; power key presses %u short (Sm8750Policy took %u, macOS %u), %u long", ++fSleeps,
         parked ? "the key thread is parked (the kernel reads the power key while suspended)"
                : "the key thread did not park within 500 ms (it parks at its next sample)",
         fPower.shortPresses(), fPolicyTaken, fPolicyPassed, fPower.longPresses());
    return sm8750power::kAckNow;
  }
  if (!fWentOff) return sm8750power::kAckNow;   // the power tree's first kOn (sm8750power::join)
  fWentOff = false;
  IOLockLock(fLock);
  __atomic_store_n(&fSleepWanted, false, __ATOMIC_RELEASE);
  IOLockWakeup(fLock, &fSleepWanted, false);
  IOLockUnlock(fLock);
  return sm8750power::kAckNow;
}

void ErhaiButtons::send(uint8_t keys)
{
  IOBufferMemoryDescriptor *report = IOBufferMemoryDescriptor::withBytes(&keys, kButtonsReportBytes, kIODirectionNone);
  const IOReturn rc = report ? fButtons->handleReport(report) : kIOReturnNoMemory;
  OSSafeReleaseNULL(report);
  ++fReports;
  if (rc == kIOReturnSuccess) fSent = keys;   // else the next sample tries again
  if (rc != kIOReturnSuccess && ++fSendErrors > 5 && fSendErrors % 1000) return;   // a failing report: the first 5, then every 1000th
  if (gArgs.level >= 2 || rc != kIOReturnSuccess)
    note("report %u: %02x (power %u, vol+ %u, vol- %u) handleReport %#x", fReports, keys, keys & kKeyPower ? 1 : 0,
         keys & kKeyVolumeUp ? 1 : 0, keys & kKeyVolumeDown ? 1 : 0, rc);
}

// Bring-up: is the thread alive, and who is attached to the buttons' IOHIDInterface (IOHIDEventDriver, and its user clients).
void ErhaiButtons::describe(uint64_t seconds)
{
  note("alive at %llu s: %llu samples, %u read errors, %u key edges, %u reports, keys %02x, PON [10] %02x, GPIO6 [10] %02x", seconds,
       fSamples, fReadErrors, fEdges, fReports, fDown, fPon, fGpio);
  char lockLine[300];   // the SPMI lock every kext shares (Sm8750Spmi.h): ours, then every kext's (two lines: ours are 320 bytes)
  sm8750spmi::format(lockLine, sizeof lockLine, Sm8750SpmiLineOurs);
  note("%s", lockLine);
  sm8750spmi::format(lockLine, sizeof lockLine, Sm8750SpmiLineAll);
  note("%s", lockLine);
  OSIterator *interfaces = fButtons->getChildIterator(gIOServicePlane);
  while (OSObject *object = interfaces ? interfaces->getNextObject() : nullptr) {
    IOService *interface = OSDynamicCast(IOService, object);
    if (!interface) continue;
    OSIterator *drivers = interface->getChildIterator(gIOServicePlane);
    unsigned n = 0;
    while (OSObject *child = drivers ? drivers->getNextObject() : nullptr) {
      IOService *driver = OSDynamicCast(IOService, child);
      unsigned users = 0;
      OSIterator *clients = driver ? driver->getClientIterator() : nullptr;
      while (OSObject *client = clients ? clients->getNextObject() : nullptr) users += OSDynamicCast(IOUserClient, client) != nullptr;
      OSSafeReleaseNULL(clients);
      note("buttons: %s -> %s, %u user client(s)", interface->getMetaClass()->getClassName(), child->getMetaClass()->getClassName(), users);
      ++n;
    }
    if (!n) note("buttons: %s has no client (no event driver: the keys go nowhere)", interface->getMetaClass()->getClassName());
    OSSafeReleaseNULL(drivers);
  }
  OSSafeReleaseNULL(interfaces);
}
