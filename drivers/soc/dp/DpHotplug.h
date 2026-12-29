// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hotplug of one routed SST sink. Events are serialized.
#pragma once
#include "DpExternalModes.h"

namespace sm8750dp {

enum class DpHotplugStatus : uint8_t {
  Disconnected, Active, InvalidPinLanes, EdidAuxError, BadEdid, TrainFailed, NoMode, StreamFailed,
  NoSink,
};

constexpr uint32_t kDpDscSupport = 0x060, kDpFecCapability = 0x090, kDpSinkCount = 0x200;
constexpr size_t kDpSinkStatusBytes = 8;   // DPCD 0x200-0x207
constexpr size_t kDpEdidAuxChunk = 16;
static_assert(kEdidBlockBytes % kDpEdidAuxChunk == 0);
// A dock pulses and drops its lock while its own output changes mode, on an SM8550 for over 1.5 s with an HDMI one (measured by
// zus12873, UniXNU-sheng#288): what it says in that time is neither an unplug nor another display. A sink that is there and stays
// unlocked is trained again sooner.
constexpr unsigned kDpSettleStepMs = 100, kDpRelockMs = 200, kDpGoneMs = 1500;

constexpr unsigned dpSinkCount(uint8_t byte, uint8_t revision)
{
  return (byte & 0x3f) | (revision >= 0x12 ? (byte & 0x80) >> 1 : 0);
}

// Io supplies the trainDpLink callbacks plus readEdid(offset, bytes, size), compress(config), before the link is trained for a
// compressed stream, startStream(link, timing), teardown() and wanted(), false once the port moved on. readEdid maps a linear EDID
// offset to a complete I2C-over-AUX read; Ack promises the full chunk. teardown clears
// adapter state after any attempted plug, including failed AUX probes and partially started streams.
class DpHotplug {
 public:
  DpHotplug() = default;
  DpHotplug(const DpHotplug &) = delete;
  DpHotplug &operator=(const DpHotplug &) = delete;

  DpHotplugStatus status() const { return status_; }
  DpLink link() const { return link_; }
  const DpExternalModes &modes() const { return modes_; }
  size_t mode() const { return mode_; }   // the one streaming, an index of modes()
  const EdidInfo &edid() const { return edid_; }
  // What the sink said after the last pulse, DPCD 0x200 on.
  const uint8_t (&sinkStatus() const)[kDpSinkStatusBytes] { return sinkStatus_; }

  template <typename Io>
  DpHotplugStatus hpd(Io &io, bool high, bool irq, unsigned pinLanes)
  {
    if (!high) {
      disconnect(io);
      chosen_ = wish_ = {};
      refusals_ = 0;
      return status_;
    }
    const bool active = status_ == DpHotplugStatus::Active;
    const bool stands = pinLanes_ == pinLanes && (!irq || (active && settled(io)));
    if (status_ == DpHotplugStatus::Disconnected || !stands || (active && pick(modes_) != mode_)) {
      restart(io, pinLanes, active && stands);
      if (status_ != DpHotplugStatus::Active && wish_.width && io.wanted()) {
        const Sm8750DpuTiming wish = wish_;
        wish_ = {};
        restart(io, pinLanes, true);
        if (status_ == DpHotplugStatus::Active && refusals_ < DpExternalModes::kMaxModes) refused_[refusals_++] = wish;
      }
    }
    if (status_ != DpHotplugStatus::Active && !io.wanted()) return status_;   // cut short: the wish is for the next hpd()
    if (status_ == DpHotplugStatus::Active && dpuTiming(modes_.modes[mode_]) == wish_) chosen_ = wish_;
    wish_ = {};
    return status_;
  }

  // The mode the next hpd() streams. When the sink comes up in it, later ones stream it too for as long as the sink stays and offers it;
  // when it does not, the mode before runs on.
  void choose(const Sm8750DpuTiming &timing) { wish_ = timing; }
  // Whether the sink, still the same, did not come up in the mode and did in the one before.
  bool refused(const Sm8750DpuTiming &timing) const
  {
    for (size_t i = 0; i < refusals_; ++i)
      if (refused_[i] == timing) return true;
    return false;
  }

  // The stream ends with the sink still there: the next hpd() starts it again.
  template <typename Io>
  void suspend(Io &io)
  {
    disconnect(io);
  }

 private:
  DpHotplugStatus status_ = DpHotplugStatus::Disconnected;
  unsigned pinLanes_ = 0;
  DpLink link_{};
  DpExternalModes modes_{};
  size_t mode_ = 0;
  Sm8750DpuTiming wish_{}, chosen_{}, refused_[DpExternalModes::kMaxModes]{};
  size_t refusals_ = 0;
  EdidInfo edid_{};   // of the sink last read
  DpReceiverCaps caps_{};
  uint8_t sinkStatus_[kDpSinkStatusBytes]{};

  template <typename Io>
  void disconnect(Io &io)
  {
    const bool wasActive = status_ == DpHotplugStatus::Active;
    link_ = {};
    modes_ = {};
    mode_ = 0;
    caps_ = {};
    for (uint8_t &byte : sinkStatus_) byte = 0;
    status_ = DpHotplugStatus::Disconnected;
    pinLanes_ = 0;
    if (wasActive) io.teardown();
  }

  size_t pick(const DpExternalModes &modes) const
  {
    const Sm8750DpuTiming *const wanted[] = {&wish_, &chosen_};
    for (const Sm8750DpuTiming *timing : wanted)
      for (size_t i = 0; i < modes.count; ++i)
        if (dpuTiming(modes.modes[i]) == *timing) return i;
    return modes.preferred;
  }

  template <typename Io>
  DpHotplugStatus restart(Io &io, unsigned pinLanes, bool sameSink)
  {
    disconnect(io);
    if (!sameSink) edid_ = {};   // else only the mode changes: a dock that is busy with its output may not answer for it now
    pinLanes_ = pinLanes;
    if (!validDpLaneCount(pinLanes)) return status_ = DpHotplugStatus::InvalidPinLanes;
    status_ = activate(io);
    if (status_ != DpHotplugStatus::Active) io.teardown();
    return status_;
  }

  // After a pulse: whether the stream stands.
  template <typename Io>
  bool settled(Io &io)
  {
    bool changed = false;   // a downstream port; reading it clears it
    for (unsigned ms = 0;; ms += kDpSettleStepMs) {
      const bool answered = io.auxRead(kDpSinkCount, sinkStatus_, sizeof sinkStatus_) == DpAuxStatus::Ack;
      const bool present = answered && (!caps_.hasSinkCount() || dpSinkCount(sinkStatus_[0], caps_.revision));
      changed |= answered && caps_.hasSinkCount() && (sinkStatus_[4] & 0x40);
      if (present && dp_train_detail::linkEqualized(sinkStatus_ + 2, link_.lanes)) {
        EdidInfo now;
        return !changed || readDisplay(io, now) != DpHotplugStatus::Active || now == edid_;   // unread is not another display
      }
      if (ms >= (present ? kDpRelockMs : kDpGoneMs) || !io.wanted()) return false;
      io.delayUs(kDpSettleStepMs * 1000);
    }
  }

  template <typename Io>
  DpHotplugStatus readDisplay(Io &io, EdidInfo &edid)
  {
    uint8_t bytes[kEdidMaxBytes]{};
    size_t length = kEdidBlockBytes;
    for (size_t offset = 0; offset < length; offset += kDpEdidAuxChunk) {
      if (io.readEdid(offset, bytes + offset, kDpEdidAuxChunk) != DpAuxStatus::Ack) return DpHotplugStatus::EdidAuxError;
      if (offset + kDpEdidAuxChunk == kEdidBlockBytes) {
        if (!edid_detail::edidHeaderOk(bytes) || !edid_detail::edidChecksumOk(bytes)) return DpHotplugStatus::BadEdid;
        for (; bytes[126] >= kEdidMaxBlocks; ++bytes[127]) --bytes[126];
        length = (size_t(bytes[126]) + 1) * kEdidBlockBytes;
      }
    }
    return parseEdid(bytes, length, edid) == EdidStatus::Ok ? DpHotplugStatus::Active : DpHotplugStatus::BadEdid;
  }

  template <typename Io>
  DpDscSinkCaps readDsc(Io &io)
  {
    uint8_t fec = 0, dsc[16]{};
    if (io.auxRead(kDpFecCapability, &fec, 1) != DpAuxStatus::Ack || !(fec & 1)) return {};
    return io.auxRead(kDpDscSupport, dsc, sizeof dsc) == DpAuxStatus::Ack ? dpDscSinkCaps(dsc) : DpDscSinkCaps{};
  }

  // False: the sink did not take it, or the cable carries less.
  template <typename Io>
  bool startCompressed(Io &io, const DpReceiverCaps &caps, const DpDscSinkCaps &sink, const DpExternalTiming &timing, DpLink &link)
  {
    const uint32_t khz = timing.pixelHz / 1000;
    if (!io.compress(dpDscConfig(timing.horizontal.active, timing.vertical.active, khz, sink))) return false;
    const DpTrainResult training = dp_train_detail::trainWithCaps(io, pinLanes_, caps, khz, true);
    link = training.link;
    return training.status == DpTrainStatus::Trained && dpCarries(link, khz, true) && io.startStream(link, timing);
  }

  template <typename Io>
  DpHotplugStatus activate(Io &io, bool compressed = true)
  {
    DpReceiverCaps caps;
    DpAuxStatus aux;
    if (!dp_train_detail::readReceiverCaps(io, caps, aux)) return DpHotplugStatus::TrainFailed;
    if (caps.hasSinkCount()) {
      uint8_t count = 0;
      if (io.auxRead(kDpSinkCount, &count, 1) != DpAuxStatus::Ack) return DpHotplugStatus::TrainFailed;
      if (!dpSinkCount(count, caps.revision)) return DpHotplugStatus::NoSink;   // with several, the branch shows the one stream
    }

    if (!edid_.modeCount) {
      const DpHotplugStatus read = readDisplay(io, edid_);
      if (read != DpHotplugStatus::Active) return read;
    }
    // Offered is what the best link carries; the link runs as fast as the mode needs.
    const DpLink best = dp_train_detail::bestDpLink(pinLanes_, caps);
    DpExternalModes modes = buildDpExternalModes(edid_, best, DpPixelFormat::Rgb8);
    if (!modes.count) return DpHotplugStatus::NoMode;
    DpDscSinkCaps sink;
    DpExternalTiming beyond;
    for (size_t i = 0; compressed && caps.revision >= 0x14 && i < edid_.modeCount; ++i) {
      if (!dpNeedsDsc(edid_.modes[i], best, beyond)) continue;
      sink = readDsc(io);
      addCompressedModes(modes, edid_, best, sink);
      break;
    }
    size_t mode = pick(modes);
    DpLink link;
    if (modes.modes[mode].dsc) {
      if (!startCompressed(io, caps, sink, modes.modes[mode], link)) {
        io.teardown();
        return activate(io, false);
      }
    } else {
      const DpTrainResult training = dp_train_detail::trainWithCaps(io, pinLanes_, caps, modes.modes[mode].pixelHz / 1000);
      if (training.status != DpTrainStatus::Trained) return DpHotplugStatus::TrainFailed;
      if (!dpCarries(training.link, modes.modes[mode].pixelHz / 1000)) {
        modes = buildDpExternalModes(edid_, training.link, DpPixelFormat::Rgb8);
        if (!modes.count) return DpHotplugStatus::NoMode;
        mode = pick(modes);
      }
      if (!io.startStream(training.link, modes.modes[mode])) return DpHotplugStatus::StreamFailed;
      link = training.link;
    }
    link_ = link;
    modes_ = modes;
    mode_ = mode;
    caps_ = caps;
    return DpHotplugStatus::Active;
  }
};

} // namespace sm8750dp
