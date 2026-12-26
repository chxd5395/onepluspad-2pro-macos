// SPDX-License-Identifier: BSD-2-Clause-Patent
// What a command-mode panel is told over DCS: which one answers, its refresh rate, its brightness, off and on. The commands and delays
// are the board's ([display.panel]); every transfer goes through DpuPanel.h's sendPacket while no picture is on the link.
//
// Portable (tests/dpu_command_host.cpp): Io is DpuSlices.h's. Link is the picture's side, DpuCommand.h behind the flips' lock:
//   bool stop()       no picture on the link from here to resume() or dark(); false: one does not end, and nothing changed
//   void resume()     pictures again
//   void dark()       none until show()
//   bool show()       one whole picture in the panel's memory, then as after stop()
//   void setTeCount(uint32_t)   the read pointer's line time
// Every call returns nullptr, or why it did not happen.
#pragma once
#include <stdint.h>
#include "DpuPanel.h"

namespace sm8750dpu {
namespace panel {

constexpr uint32_t kDcsMaxReturnSize = 0x37, kDcsRead = 0x06;   // MIPI DSI data types
constexpr uint32_t kHeaderLast = 1u << 31, kHeaderReply = 1u << 29;   // dsi_host.c dsi_cmd_dma_add
constexpr uint32_t kReplyOneByte = 0x21;   // MIPI_DSI_RX_DCS_SHORT_READ_RESPONSE_1BYTE
// From the read's DMA-done to its bytes in RDBK_DATA0: EriDeLee/hackios-oneplus-13 at 35e6b20ac7a6, on a PJZ110.
constexpr uint32_t kReplyUs = 200;

// Several DCS writes, each a length byte and its bytes, as one DMA transfer: the last header alone has the last-packet flag.
inline bool transaction(const uint8_t *commands, unsigned count, Packet *out)
{
  Packet all;
  for (; count; commands += 1 + commands[0], --count) {
    Packet one;
    if (!dcsWrite(commands + 1, commands[0], &one) || all.bytes + one.bytes > 4 * Packet::kMaxWords) return false;
    if (count > 1) one.words[0] &= ~kHeaderLast;
    for (unsigned w = 0; w < one.bytes / 4; ++w) all.words[all.bytes / 4 + w] = one.words[w];
    all.bytes += one.bytes;
  }
  all.count = (all.bytes / 4 + 1) & ~1u;   // the FIFO takes words in pairs
  *out = all;
  return all.bytes != 0;
}

// Straight lines between the board's points, and never dark: nobody finds the slider again on a black screen.
constexpr unsigned kLuminanceCount = sizeof kLuminance / sizeof kLuminance[0];
constexpr uint32_t luminanceLine(uint32_t x, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
  return uint32_t(y0 + (uint64_t(x - x0) * (y1 - y0) + (x1 - x0) / 2) / (x1 - x0));
}
constexpr uint32_t levelOf(uint32_t nits)
{
  if (nits <= kLuminance[0].nits) return kLuminance[0].level;
  for (unsigned i = 1; i < kLuminanceCount; ++i)
    if (nits <= kLuminance[i].nits)
      return luminanceLine(nits, kLuminance[i - 1].nits, kLuminance[i].nits, kLuminance[i - 1].level, kLuminance[i].level);
  return kLuminance[kLuminanceCount - 1].level;
}
constexpr uint32_t nitsOf(uint32_t level)
{
  if (level < kLuminance[0].level) return 0;
  for (unsigned i = 1; i < kLuminanceCount; ++i)
    if (level <= kLuminance[i].level)
      return luminanceLine(level, kLuminance[i - 1].level, kLuminance[i].level, kLuminance[i - 1].nits, kLuminance[i].nits);
  return kLuminance[kLuminanceCount - 1].nits;
}

template <class Io, class Link>
class CommandPanel {
 public:
  constexpr CommandPanel(Io &i, Link &l) : io(i), link(l) {}

  bool isOff = false;   // the panel was told to turn off
  uint8_t identity[sizeof kPanelIdentity / sizeof kPanelIdentity[0]] = {};   // what it answered
  bool known = false;   // ... as the board says: the refresh rate's commands, a vendor's own, are this panel's

  const char *identify()
  {
    if (!link.stop()) return kBusy;
    const char *why = nullptr;
    known = true;
    for (unsigned i = 0; i < sizeof identity && !why; ++i) {
      why = read(kPanelIdentity[i].reg, &identity[i]);
      known = known && !why && identity[i] == kPanelIdentity[i].value;
    }
    link.resume();
    return why;
  }
  const char *setMode(unsigned m)
  {
    Packet pk;
    if (!known) return kUnknown;
    if (!transaction(kModeSwitch[m].commands, kModeSwitch[m].count, &pk)) return "the switch does not fit the command FIFO";
    if (!link.stop()) return kBusy;
    const char *why = send(pk, false);
    if (!why) link.setTeCount(command::teCount(kModes[m]));
    link.resume();
    return why;
  }
  const char *setBrightness(uint32_t level)
  {
    const uint8_t bytes[] = {kBrightnessCommand, uint8_t(level >> 8), uint8_t(level)};
    Packet pk;
    if (!dcsWrite(bytes, sizeof bytes, &pk)) return "not a packet";
    if (!link.stop()) return kBusy;
    const char *why = send(pk, false);
    link.resume();
    return why;
  }
  // Not nullptr with isOff: the panel is off, but not asleep.
  const char *off()
  {
    if (!link.stop()) return kBusy;
    if (const char *why = send(dcsShort(kDcsDisplayOff), false)) {
      link.resume();
      return why;
    }
    link.dark();
    isOff = true;
    io.sleepMs(kPanelDisplayOffMs);
    const char *why = send(dcsShort(kDcsSleepIn), false);
    io.sleepMs(kPanelSleepInMs);
    return why;
  }
  // Every step is taken whatever became of the one before: a panel that missed one command is better lit than dark.
  const char *on()
  {
    const char *woke = send(dcsShort(kDcsSleepOut), true);
    io.sleepMs(kPanelSleepOutMs);
    const char *shown = link.show() ? nullptr : "no whole picture was sent";
    const char *lit = send(dcsShort(kDcsDisplayOn), true);
    link.resume();
    isOff = false;
    return woke ? woke : shown ? shown : lit;
  }

 private:
  Io &io;
  Link &link;
  static constexpr const char *kBusy = "the link is not free", *kUnknown = "not the board's panel";

  const char *send(const Packet &pk, bool lowPower)
  {
    Options o;
    o.lowPower = lowPower;
    const Sent s = sendPacket(io, pk, uint8_t(pk.words[0]), o, true);
    return s.ok ? nullptr : s.why;
  }
  // One DCS register, in low power (msm dsi_host.c msm_dsi_host_cmd_rx).
  const char *read(uint8_t reg, uint8_t *value)
  {
    Packet size, ask;
    size.words[0] = kHeaderLast | kDcsMaxReturnSize << 16 | 1;
    ask.words[0] = kHeaderLast | kHeaderReply | kDcsRead << 16 | reg;
    size.count = ask.count = 2;
    size.bytes = ask.bytes = 4;
    if (const char *why = send(size, true)) return why;
    io.wr(dsiReg(0, kDsiReadCtrl), 1);
    io.wr(dsiReg(0, kDsiReadCtrl), 0);
    if (const char *why = send(ask, true)) return why;
    io.delayUs(kReplyUs);
    const uint32_t reply = io.rd(dsiReg(0, kDsiReadData));
    if (reply >> 24 != kReplyOneByte) return "the panel did not answer a DCS read";
    *value = uint8_t(reply >> 16);
    return nullptr;
  }
};

}  // namespace panel
}  // namespace sm8750dpu
