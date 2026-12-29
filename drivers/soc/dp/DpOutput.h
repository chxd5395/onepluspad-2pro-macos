// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the port, the client and the system ask of the external display, made so: power, link, stream and scanout come up in that
// order and go down in the reverse one, after the client let go of the display. One thread; no allocation.
#pragma once
#include <Sm8750DpClient.h>
#include <Sm8750UsbcPort.h>
#include "DpHotplug.h"
#include "DpSource.h"
#include "DpTestSink.h"

namespace sm8750dp {

struct DpDemand {
  Sm8750PortDisplay port{};
  bool client = false;     // one to show the display to
  bool on = true;          // the client's display does not sleep
  Sm8750DpuTiming mode{};  // one it asks for since the last pass
  uint32_t asked = 0;      // and how many times it asked so far
};

// Host supplies DpSource's Hw and
//   hold()                                        the display subsystem's power; false: not yet, another pass comes for it
//   scanout(Sm8750DpuOutputOp, timing or null, compression)   the DPU's start, stop and release; false: it did not
//   power(on)                                     the controller's
//   plugged(display), unplugged()                 the client
//   served(asked, timing)                         a pass ended: what the client's display runs in, or will once awake; {}: it has none
//   sound(Sm8750DpSound, display), soundAsked()   the client of its sound
template <class Host>
class DpOutput {
 public:
  explicit DpOutput(Host &host) : host_(host), source_(host) {}
  DpOutput(const DpOutput &) = delete;
  DpOutput &operator=(const DpOutput &) = delete;

  bool test = false;   // DpTestSink.h's display answers in place of the one on the port

  DpHotplugStatus status() const { return status_; }
  DpLink link() const { return hotplug_.link(); }
  const DpSource<Host> &source() const { return source_; }
  const Sm8750DpDisplay &display() const { return shown_; }
  Sm8750DpSound sound() const { return sound_; }
  const uint8_t (&sinkStatus() const)[kDpSinkStatusBytes] { return hotplug_.sinkStatus(); }
  // A new client knows no display.
  void clientChanged() { announced_ = false; }
  void soundClientChanged() { sound_ = kSm8750DpSoundNone; }

  // One pass. Whichever way it ends, whoever waits for the mode it took hears of it here.
  void reconcile(const DpDemand &demand)
  {
    pass(demand);
    host_.served(demand.asked, announced_ ? shown_.modes[shown_.current].timing : Sm8750DpuTiming{});
  }

  void pass(const DpDemand &demand)
  {
    const Sm8750PortDisplay &port = demand.port;
    bool on = demand.on;
    Sm8750DpuTiming mode = demand.mode;
    if (!port.hpd || port.plugs != plugs_ || port.orientation != orientation_ || port.lanes != lanes_) {
      // The sink of the unplug notification may return the old scanout to its producer.
      // Stop sound on the live clock and stop the stream before delivering it.
      soundIs(kSm8750DpSoundNone);
      down();
      withdraw();
      hotplug_.hpd(*this, false, false, 0);
      failed_ = false;
      on = true;
      mode = {};
    }
    plugs_ = port.plugs;
    orientation_ = port.orientation;
    lanes_ = port.lanes;
    const bool irq = port.irqs != irqs_;
    irqs_ = port.irqs;
    if (!port.hpd) return;
    if (mode.width) hotplug_.choose(mode);
    if (!on || !demand.client || !port.awake) {
      failed_ = false;
      return resting(mode);
    }
    if (!up_) {
      if (failed_ && !irq) return;
      if (!host_.hold()) return withdraw();   // not the sink's failure
      if (!up()) {
        withdraw();
        down();
        failed_ = host_.wanted();
        return;
      }
    }
    status_ = hotplug_.hpd(*this, true, irq, lanes_);
    if (status_ == DpHotplugStatus::Active) {
      announce();
      if (!shown_.audio) return;
      const bool asked = host_.soundAsked();
      asked ? source_.audioOn() : source_.audioOff();
      return soundIs(asked ? kSm8750DpSoundOn : kSm8750DpSoundReady);
    }
    if (!host_.wanted()) return resting(mode);   // cut short, which says nothing of the display: the next pass begins anew
    withdraw();
  }

  // What DpHotplug asks.
  DpAuxStatus auxRead(uint32_t address, uint8_t *bytes, size_t size)
  {
    if (!test) return source_.auxRead(address, bytes, size);
    for (size_t i = 0; i < size; ++i) bytes[i] = dpTestDpcd(address + uint32_t(i));
    return DpAuxStatus::Ack;
  }
  DpAuxStatus auxWrite(uint32_t address, const uint8_t *bytes, size_t size)
  {
    return test ? DpAuxStatus::Ack : source_.auxWrite(address, bytes, size);
  }
  DpAuxStatus readEdid(size_t offset, uint8_t *bytes, size_t size)
  {
    if (!test) return source_.readEdid(offset, bytes, size);
    for (size_t i = 0; i < size; ++i) bytes[i] = dpTestEdid(offset + i);
    return DpAuxStatus::Ack;
  }
  bool setPhy(uint32_t rateKhz, unsigned lanes, bool enhanced, unsigned swing, unsigned preemphasis)
  {
    return source_.setPhy(rateKhz, lanes, enhanced, swing, preemphasis);
  }
  void setPattern(DpTrainingPattern pattern) { source_.setPattern(pattern); }
  void delayUs(unsigned us) { source_.delayUs(us); }
  bool wanted() { return host_.wanted(); }
  bool compress(const Sm8750DpuDscConfig &dsc) { return source_.compress(dsc); }
  bool startStream(DpLink link, const DpExternalTiming &timing)
  {
    const Sm8750DpuTiming scanned = dpuTiming(timing);
    return black_ = scanning_ = source_.videoOn(link, timing) && host_.scanout(kSm8750DpuOutputStart, &scanned, source_.dsc());
  }
  // msm's order: the sound stopped while the link still takes it, the sink told, the DPU stopped at a frame's end, then the clocks it ran on.
  void teardown()
  {
    if (sound_ > kSm8750DpSoundSilent) soundIs(kSm8750DpSoundSilent);
    source_.audioOff();
    source_.videoIdle();
    if (scanning_) host_.scanout(kSm8750DpuOutputStop, nullptr);
    scanning_ = false;
    source_.linkOff();
  }

 private:
  static constexpr unsigned kCapsTries = 15, kCapsRetryMs = 150;   // dp_display.c DP_SINK_CAPS_RETRIES, _DELAY_MS
  static constexpr uint32_t kSetPower = 0x600;

  Host &host_;
  DpSource<Host> source_;
  DpHotplug hotplug_;
  DpHotplugStatus status_ = DpHotplugStatus::Disconnected;
  Sm8750DpDisplay shown_{};
  uint32_t plugs_ = 0, irqs_ = 0;
  uint8_t orientation_ = 0, lanes_ = 0;
  bool up_ = false, failed_ = false, scanning_ = false, announced_ = false;
  bool black_ = false;   // started, and the client does not know yet
  Sm8750DpSound sound_ = kSm8750DpSoundNone;   // as its client knows it

  // Everything AUX needs, and an answer on it.
  bool up()
  {
    up_ = true;
    if (!host_.power(true) || !source_.open(lanes_, orientation_ == 1)) return false;
    // msm_dp_display_process_hpd_high; msm_dp_aux_link_power_up.
    uint8_t revision = 0, power = 0;
    for (unsigned i = 0; auxRead(0, &revision, 1) != DpAuxStatus::Ack || !revision; ++i) {
      if (i == kCapsTries || !host_.wanted()) return false;
      host_.sleepMs(kCapsRetryMs);
    }
    if (revision >= 0x11 && auxRead(kSetPower, &power, 1) == DpAuxStatus::Ack) {
      power = uint8_t((power & ~7u) | 1);
      for (unsigned i = 0; i < 3; ++i) {
        const DpAuxStatus woke = auxWrite(kSetPower, &power, 1);
        host_.sleepMs(1);
        if (woke == DpAuxStatus::Ack) break;
      }
    }
    return true;
  }

  void down()
  {
    if (!up_) return;
    hotplug_.suspend(*this);
    status_ = DpHotplugStatus::Disconnected;
    source_.close();
    host_.power(false);
    host_.scanout(kSm8750DpuOutputRelease, nullptr);
    up_ = false;
  }

  // Down with the display still there: the next pass that runs it takes MODE, which its client has from here on.
  void resting(const Sm8750DpuTiming &mode)
  {
    down();
    for (uint32_t i = 0; announced_ && i < shown_.count; ++i) {
      if (!(shown_.modes[i].timing == mode)) continue;
      shown_.current = i;
      host_.plugged(shown_);
    }
  }

  void soundIs(Sm8750DpSound sound)
  {
    if (sound != sound_) host_.sound(sound, shown_);
    sound_ = sound;
  }

  void withdraw()
  {
    soundIs(kSm8750DpSoundNone);
    if (announced_) host_.unplugged();
    announced_ = false;
  }

  void announce()
  {
    Sm8750DpDisplay d{};
    const EdidInfo &e = hotplug_.edid();
    const DpExternalModes &m = hotplug_.modes();
    static_assert(sizeof d.vendor == sizeof e.manufacturer && sizeof d.name == sizeof e.name && DpExternalModes::kMaxModes == d.kModes);
    for (size_t i = 0; i < sizeof d.vendor; ++i) d.vendor[i] = e.manufacturer[i];
    for (size_t i = 0; i < sizeof d.name; ++i) d.name[i] = e.name[i];
    d.product = e.productCode;
    d.serial = e.serial;
    d.week = e.week;
    d.year = e.year;
    d.audio = e.audio;
    d.widthMm = e.widthMm;
    d.heightMm = e.heightMm;
    // NativeGopDisplay takes the native size from the first entry. Keep the EDID-order IDs and actual scanout. macOS drops the modes of
    // a display that refused one until it is plugged in again: without that mode this is another display, so it is.
    auto publish = [&](size_t i) {
      if (hotplug_.refused(dpuTiming(m.modes[i]))) return;
      if (i == hotplug_.mode()) d.current = d.count;
      d.modes[d.count++] = {dpuTiming(m.modes[i]), m.timingId(i), m.modes[i].refresh16_16};
    };
    publish(m.preferred);
    for (size_t i = 0; i < m.count; ++i)
      if (i != m.preferred) publish(i);
    shown_.current = d.current;
    const bool known = announced_ && d == shown_;
    if (known && !black_) return;
    if (!known) withdraw();
    black_ = false;
    shown_ = d;
    announced_ = true;
    host_.plugged(shown_);
  }
};

}  // namespace sm8750dp
