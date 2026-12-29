// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Policy's portable part: the laptop-class policy of piano (cover, keyboard, power key, power profile) as a pure state machine,
// host-tested (tests/policy_host.cpp). Sm8750Policy.cpp gathers the inputs from the other drivers' published state and carries out
// the actions; docs/policy.md is the page (signals, the table, what each driver adds).
//
// Inputs: the cover's hall sensor and attach bit (ErhaiKeyboard), the power source (Sm8750Power's AppleSmartBattery), the display
// power (NativeGopDisplay, a message per change: no polling), macOS Low Power Mode (machdep.sm8750_policy_lpm, which erhai-thermald mirrors), whether system sleep
// exists (k27 0062: machdep.sm8750_sleep "on") with its wake mask, Sm8750Thermal's protection state.
// Outputs: IOPMrootDomain power notifications (the clamshell, clamshell sleep allowed or not, the AC adaptor), user-active
// requests (display wake), sleep now (the power key), Sm8750Thermal's profile, Sm8750Gpu's GPU ceiling (client 1 of its slots).
//
// The rules (Ubuntu's, docs/ubuntu-history/device.md 2.2-2.3 and kernel.md 2.3/2.9, as behaviour):
//   cover closed                     -> macOS's clamshell rule, only with system sleep on, the cover-open wake armed
//                                       (sm8750-sleep-wake bit 2) and the cover seen open since boot; else lock only (no sleep).
//                                       The rule is a Mac's: sleep, but not on external power with an external display (powerd
//                                       holds the clamshell off then, and WindowServer turns only the panel off)
//   cover opened                     -> clamshell open and a user-active request (the display wakes; from a suspend 0062 wakes)
//   keyboard status (gpio95) rising  -> display wake, only while the display is off, the cover open and attached, and the display
//                                       has been off for the hold-off (1 s); never gpio97 (not an input here at all)
//   power key short press            -> display on (or not known): sleep now; display off: display wake; no system sleep, a long
//                                       press, level 1: macOS's own power key (ErhaiButtons's HID usage, as today)
//   Low Power Mode                   -> Power Saver (Sm8750Thermal's Low Power Mode CPU ceiling, the GPU ceiling); without it -> Balanced
#ifndef SM8750_POLICY_POLICY_H
#define SM8750_POLICY_POLICY_H

#include <stdint.h>

namespace sm8750policy {

enum class Lid : uint8_t { unknown, open, closed };
enum class Power : uint8_t { unknown, battery, external };
enum class Screen : uint8_t { unknown, on, off };
enum class Profile : uint8_t { saver, balanced };
enum class Close : uint8_t { none, sleep, lock };        // what closing the cover does (none: the cover part is off)
enum class Thermal : int8_t { unknown = -1, normal = 0, warm = 1, passive = 2, critical = 3 };   // Sm8750Thermal's Policy.h State
enum class Key : uint8_t { passThrough, sleep, wakeDisplay };   // the power key's short press

// k27 0062's wake sources (sm8750-sleep-wake).
constexpr uint32_t kWakePowerKey = 1, kWakeLid = 2, kWakeUsb = 4, kWakeVolumeDown = 8, kWakeKeyboard = 16;

// IOPMrootDomain::receivePowerNotification messages (IOKit/pwr_mgt/IOPM.h, IOPMPrivate.h; Sm8750Policy.cpp checks the values).
constexpr uint32_t kSleepNow = 1u << 0, kClamshellClosed = 1u << 4, kDisableClamshell = 1u << 6, kEnableClamshell = 1u << 7,
                   kClamshellOpened = 1u << 10, kSetValue = 1u << 16, kSetAcAdaptorConnected = 1u << 18;

// Sm8750Thermal's profile call ("sm8750-thermal-profile"): 0 nothing sent yet (no ceiling at boot), 1 Power Saver, 2 Balanced.
constexpr uint32_t kThermalAuto = 0, kThermalSaver = 1, kThermalBalanced = 2;
// Sm8750Gpu's ceiling slots (docs/policy.md 5.3, package/Sm8750Gpu/board/Sm8750GpuCeiling.h): a Sm8750Gpu that publishes
// sm8750-gpu-ceiling-clients >= 2 keeps one slot per caller and runs the GPU at the lowest; the power profile's is client 1, so
// Sm8750Thermal's passive ceiling (client 0) stays in force whatever is written here: no breadcrumb read, no tick, no put-back.
// Without the property (a Sm8750Gpu from before the slots): the one shared slot and the interim arbitration (Engine::gpu).
constexpr uint32_t kGpuClientShared = 0, kGpuClientPolicy = 1;
inline bool gpuOwnSlot(uint32_t clients) { return clients >= 2; }
// NativeGopDisplay's capability (docs/policy.md 5.6): published true on the panel's service before it registers, it says that each
// change of sm8750-display-power is messaged (kIOMessageServicePropertyChange, the property's name). Without it (an older KC) a
// message seen proves the same; else the display is polled by the tick (Engine::tickWhy).
constexpr const char *kDisplayMessagesKey = "sm8750-display-power-messages";
inline bool displayEvents(bool marked, uint32_t messagesSeen) { return marked || messagesSeen > 0; }
// Thresholds of the power key (ErhaiButtons measures the press).
constexpr uint32_t kLongPressMs = 1500;

// Power Saver's GPU ceiling: the lowest level that draws the whole desktop, about 4 million cycles, within a 120 Hz refresh.
// Sm8750Gpu applies the lowest of its ceiling slots.
constexpr uint32_t kPowerSaverGpuKhz = 607000;

struct Config {
  bool act = false;              // sm8750-policy=2 (1: decisions logged, nothing sent)
  bool lid = false;              // sm8750-policy-lid=1: act on the cover (only once the hall polarity is verified)
  bool lidConflict = false;      // erhai-keyboard-lid != 0: ErhaiKeyboard already tells IOPMrootDomain the clamshell
  bool thermalOwnsGpu = false;   // Sm8750Thermal at level 2: it writes the same single GPU ceiling slot at its passive trip
  uint32_t thermalGpuKhz = 160000;   // sm8750-thermal-gpu-mhz: the ceiling Sm8750Thermal sets at passive (put back after a race)
  bool powerKey = true;          // sm8750-policy-powerkey
  bool keyboard = true;          // sm8750-policy-kbd: gpio95 rising wakes the display
  uint32_t holdoffMs = 1000;     // sm8750-policy-kbd-holdoff: the display off at least this long before gpio95 counts
  bool displayTick = false;      // sm8750-policy-display-tick=1: the 5 s tick of before 2026-11-12 even with display messages
};

struct Inputs {
  Lid lid = Lid::unknown;        // ErhaiKeyboard erhai-keyboard-hall (1 open, 0 closed); unknown without the service or the hall
  bool attached = false;         // erhai-keyboard-attached
  Power power = Power::unknown;  // IOPMPowerSource ExternalConnected
  Screen screen = Screen::unknown;   // NativeGopDisplay sm8750-display-power (always since 2026-11-11; before: erhai-backlight=2)
  bool displayEvents = false;    // the display found messages each change of it (its sm8750-display-power-messages, or one seen)
  bool lpm = false;              // machdep.sm8750_policy_lpm
  bool lidSleepArmed = true;    // explicit runtime safety gate while physical polarity awaits observation
  bool sleepOn = false;          // machdep.sm8750_sleep begins with "on" (k27 0062 and sm8750-sleep=1)
  uint32_t wakeMask = 0;         // its "wake mask"
  Thermal thermal = Thermal::unknown;   // Sm8750Thermal's sm8750_thermal_state (with thermalOwnsGpu, only while the slot is shared)
  uint32_t gpuClients = 0;       // Sm8750Gpu's sm8750-gpu-ceiling-clients (0: no Sm8750Gpu seen yet, or one without the slots)
};

// What one set of inputs means (no history but whether the cover was ever seen open).
struct View {
  Close close = Close::none;
  const char *closeWhy = "";
  Profile profile = Profile::saver;
  const char *profileWhy = "";
  uint32_t gpuKhz = 0;           // the ceiling wanted (0: none)
  bool keyboardWake = false;     // gpio95 may wake the display now
  bool keyboardLatch = false;    // a key of the cover may end a system sleep (0062 bit 16): ErhaiKeyboard keeps its supply on
};

inline View view(const Config &c, const Inputs &in, bool seenOpen)
{
  View v;
  if (!c.lid) {
    v.closeWhy = "sm8750-policy-lid=0: the cover is not acted on";
  } else if (c.lidConflict) {
    v.closeWhy = "erhai-keyboard-lid is set: ErhaiKeyboard tells IOPMrootDomain the clamshell";
  } else if (in.lid == Lid::unknown) {
    v.closeWhy = "no hall reading (ErhaiKeyboard absent or erhai-keyboard-hall=0)";
  } else {
    v.close = Close::lock;
    if (in.power == Power::unknown) v.closeWhy = "power source unknown (sm8750-power-ps=1 publishes it): lock only";
    else if (!in.lidSleepArmed) v.closeWhy = "lid sleep not armed: physical observation pending";
    else if (!in.sleepOn) v.closeWhy = "no system sleep (k27 0062 with sm8750-sleep=1): lock only";
    else if (!(in.wakeMask & kWakeLid)) v.closeWhy = "the cover-open wake is not armed (sm8750-sleep-wake lacks 2): lock only";
    else if (!seenOpen) v.closeWhy = "the cover has not been seen open since boot: lock only";
    else {
      v.close = Close::sleep;
      v.closeWhy = "macOS's clamshell rule";
    }
  }
  // Power Saver is the user's choice (macOS Low Power Mode), not the power source: Ubuntu's tuned-ppd on this tablet maps the same
  // profile on battery as on AC (erhai-ppd.conf [battery]).
  if (in.lpm) {
    v.profile = Profile::saver;
    v.profileWhy = "Low Power Mode";
  } else {
    v.profile = Profile::balanced;
    v.profileWhy = "Low Power Mode off";
  }
  v.gpuKhz = v.profile == Profile::saver ? kPowerSaverGpuKhz : 0;
  v.keyboardWake = c.keyboard && in.screen == Screen::off && in.lid == Lid::open && in.attached;
  v.keyboardLatch = in.lid == Lid::open && in.attached && in.sleepOn && (in.wakeMask & kWakeKeyboard);
  return v;
}

enum class Kind : uint8_t { root, userActive, thermalProfile, gpuCeiling };
struct Action {
  Kind kind;
  uint32_t value;      // root: the message; thermalProfile: the mode; gpuCeiling: kHz (0 clears); userActive: unused
  const char *why;
  uint32_t client;     // gpuCeiling: Sm8750Gpu's slot (kGpuClientShared: param2 null, kGpuClientPolicy: its own)
};
struct Actions {
  static constexpr unsigned kMax = 8;
  Action a[kMax];
  unsigned n = 0;
  void add(Kind k, uint32_t v, const char *why, uint32_t client = kGpuClientShared)
  {
    if (n < kMax) a[n++] = Action{k, v, why, client};
  }
};

// What the shell reports back for a call to another driver.
enum class Result : uint8_t { taken, absent, unsupported };

class Engine {
 public:
  explicit Engine(const Config &c) : c_(c) {}
  const Config &config() const { return c_; }
  bool seenOpen() const { return seenOpen_; }
  uint32_t gpuWritten() const { return gpuWritten_; }
  bool gpuHeld() const { return gpuHeld_; }
  // Sm8750Gpu keeps a slot for us (seen in an input or in the slot a write went to); once seen, for the rest of the boot.
  bool gpuOwnSlot() const { return ownSlot_; }
  bool profileUnsupported() const { return profileUnsupported_; }

  // After any input change (and on the tick): brings what IOPMrootDomain, Sm8750Thermal and Sm8750Gpu were told in line with the
  // inputs. Each action is sent (or, at level 1, logged) in order; then gpuDone / profileDone for the calls to other drivers.
  Actions step(const Inputs &in, uint64_t nowMs)
  {
    Actions out;
    if (in.lid == Lid::open) seenOpen_ = true;
    if (in.screen != screen_) {
      if (in.screen == Screen::off) screenOffMs_ = nowMs;
      else keyboardWoke_ = false;
      screen_ = in.screen;
    }
    const View v = view(c_, in, seenOpen_);
    if (sm8750policy::gpuOwnSlot(in.gpuClients)) ownSlotSeen();
    const bool allow = v.close == Close::sleep;
    if (!allow && (clamshell_ == 1 || (clamshell_ < 0 && v.close != Close::none))) {
      out.add(Kind::root, kDisableClamshell, v.closeWhy);
      clamshell_ = 0;
    }
    if (v.close != Close::none) {
      // Report a reopening before anything can re-evaluate the previously closed clamshell.
      if (lid_ == 1 && in.lid == Lid::open) {
        out.add(Kind::root, kClamshellOpened, "cover open");
        out.add(Kind::userActive, 0, "cover open");
        lid_ = 0;
      }
      // Disable before reporting AC connected, and report AC disconnected before enabling sleep.
      if (in.power != Power::unknown) {
        const int ac = in.power == Power::external ? 1 : 0;
        if (ac_ != ac) {
          out.add(Kind::root, kSetAcAdaptorConnected | (ac ? kSetValue : 0), ac ? "external power" : "on battery");
          ac_ = ac;
        }
      }
      if (allow && clamshell_ != 1) {
        out.add(Kind::root, kEnableClamshell, v.closeWhy);
        clamshell_ = 1;
      }
      const int closed = in.lid == Lid::closed ? 1 : 0;
      if (lid_ != closed) {
        out.add(Kind::root, closed ? kClamshellClosed : kClamshellOpened, closed ? v.closeWhy : "cover open");
        lid_ = closed;
      }
    }
    const uint32_t mode = in.lpm ? kThermalSaver : kThermalBalanced;
    if (!profileUnsupported_ && mode != profileSent_)
      out.add(Kind::thermalProfile, mode, in.lpm ? "Low Power Mode: Power Saver whatever the power source"
                                                  : "Low Power Mode off: Balanced whatever the power source");
    gpu(out, in, v.gpuKhz);
    return out;
  }

  // The shell's answer to a thermalProfile action.
  void profileDone(uint32_t mode, Result r)
  {
    if (r == Result::taken) profileSent_ = mode;
    else if (r == Result::unsupported) profileUnsupported_ = true;
  }

  // The shell's answer to a gpuCeiling action: CLIENT the slot the write went to (the shell asks the very Sm8750Gpu it calls for
  // sm8750-gpu-ceiling-clients, so a Sm8750Gpu published between the inputs and the call still gets client 1). In the shared slot,
  // with Sm8750Thermal's state read right after the write: a passive trip that came between the read before the write and the
  // write itself lost its ceiling to ours, so it is put back (a further action). In our own slot nothing is ever put back.
  Actions gpuDone(uint32_t khz, Result r, Thermal after, uint32_t client = kGpuClientShared)
  {
    Actions out;
    if (r != Result::taken) return out;
    if (client == kGpuClientPolicy) ownSlotSeen();
    gpuWritten_ = khz;
    if (ownSlot_) return out;
    if (c_.thermalOwnsGpu && after >= Thermal::passive && khz != c_.thermalGpuKhz) {
      out.add(Kind::gpuCeiling, c_.thermalGpuKhz, "Sm8750Thermal went passive during the write: its ceiling put back");
      gpuHeld_ = true;
    }
    return out;
  }
  void gpuRestored(uint32_t khz, Result r)
  {
    if (r == Result::taken) gpuWritten_ = khz;
  }

  // The power key's short press (ErhaiButtons's "sm8750-policy-power-key"): sleep now with the display on (or not known), a display
  // wake with it off; without system sleep, or at level 1, or for a long press, macOS's own power key (ErhaiButtons's HID usage).
  Key powerKey(const Inputs &in, uint32_t heldMs, Actions &out, const char **why) const
  {
    if (!c_.act) return *why = "sm8750-policy=1: decisions only", Key::passThrough;
    if (!c_.powerKey) return *why = "sm8750-policy-powerkey=0", Key::passThrough;
    if (heldMs >= kLongPressMs) return *why = "a long press is macOS's", Key::passThrough;
    if (!in.sleepOn) return *why = "no system sleep: macOS's own power key", Key::passThrough;
    if (in.screen == Screen::off) {
      out.add(Kind::userActive, 0, "power key");
      return *why = "the display is off: wake it", Key::wakeDisplay;
    }
    out.add(Kind::root, kSleepNow, "power key");
    return *why = in.screen == Screen::on ? "the display is on: sleep now" : "display state unknown: sleep now", Key::sleep;
  }

  // gpio95 went high (ErhaiKeyboard's erhai-keyboard-status 0 -> 1). One display wake per display-off period.
  bool keyboardRise(const Inputs &in, uint64_t nowMs, Actions &out, const char **why)
  {
    const View v = view(c_, in, seenOpen_);
    if (!c_.keyboard) return *why = "sm8750-policy-kbd=0", false;
    if (in.screen != Screen::off) return *why = in.screen == Screen::on ? "the display is on" : "display state unknown", false;
    if (in.lid != Lid::open) return *why = in.lid == Lid::closed ? "the cover is closed" : "no hall reading", false;
    if (!v.keyboardWake) return *why = "no cover attached", false;
    if (screen_ != Screen::off || nowMs - screenOffMs_ < c_.holdoffMs) return *why = "within the hold-off after the display went off", false;
    if (keyboardWoke_) return *why = "a wake was already asked for", false;
    keyboardWoke_ = true;
    out.add(Kind::userActive, 0, "keyboard");
    return *why = "display off, cover open: wake the display", true;
  }

  // How often the shell must look again without an event, in ms (0: no tick), and why. The display state while a keyboard wake
  // could come, only where the display sends no message per change (a NativeGopDisplay from before docs/policy.md 5.6: no
  // sm8750-display-power-messages and no message seen) or sm8750-policy-display-tick=1 asks for the old tick: the hold-off is then timed from the turn that first saw the display off, so it is between holdoffMs and holdoffMs + kTickMs.
  // With the messages the display's change is an event itself: the hold-off is timed from the change, no tick. Sm8750Thermal's
  // state while a GPU ceiling of ours sits in the slot it shares (Sm8750Thermal clears the slot when it leaves passive: ours is
  // written again within kTickMs); with our own slot the GPU needs no tick.
  static constexpr uint32_t kTickMs = 5000;
  enum class Tick : uint8_t { none, displayPoll, gpuShared };
  Tick tickWhy(const Inputs &in) const
  {
    if (c_.keyboard && in.attached && in.lid == Lid::open && in.screen != Screen::unknown && (c_.displayTick || !in.displayEvents))
      return Tick::displayPoll;
    if (c_.thermalOwnsGpu && !ownSlot_ && (gpuWritten_ || gpuHeld_)) return Tick::gpuShared;
    return Tick::none;
  }
  uint32_t tickMs(const Inputs &in) const { return tickWhy(in) == Tick::none ? 0 : kTickMs; }

 private:
  void ownSlotSeen()
  {
    if (ownSlot_) return;
    ownSlot_ = true;
    // Whatever the shared path had noted is not our slot's: Sm8750Thermal's ceiling is in its own slot from now on, and ours is
    // written afresh (nothing can have been written to a Sm8750Gpu with slots through the shared path: it publishes the property
    // before it registers its service).
    gpuHeld_ = false;
    gpuWritten_ = 0;
  }
  void gpu(Actions &out, const Inputs &in, uint32_t want)
  {
    if (ownSlot_) {
      if (want != gpuWritten_)
        out.add(Kind::gpuCeiling, want, want ? "Power Saver's GPU ceiling" : "Balanced: no GPU ceiling", kGpuClientPolicy);
      return;
    }
    if (c_.thermalOwnsGpu && in.thermal >= Thermal::passive) {
      gpuHeld_ = true;   // Sm8750Thermal's ceiling is in the slot: never written over (nor cleared) while it holds it
      return;
    }
    if (gpuHeld_) {
      gpuHeld_ = false;
      gpuWritten_ = 0;   // Sm8750Thermal cleared the slot when it left passive
    }
    if (want != gpuWritten_) out.add(Kind::gpuCeiling, want, want ? "Power Saver's GPU ceiling" : "Balanced: no GPU ceiling");
  }

  Config c_;
  bool seenOpen_ = false;
  int ac_ = -1, clamshell_ = -1, lid_ = -1;    // what IOPMrootDomain was told (-1 nothing yet)
  uint32_t profileSent_ = kThermalAuto;         // nothing sent yet
  bool profileUnsupported_ = false;
  uint32_t gpuWritten_ = 0;                     // no ceiling at boot
  bool gpuHeld_ = false;
  bool ownSlot_ = false;                        // Sm8750Gpu's slot 1 is ours (kGpuClientPolicy)
  Screen screen_ = Screen::unknown;
  uint64_t screenOffMs_ = 0;
  bool keyboardWoke_ = false;
};

// machdep.sm8750_sleep (k27 0062: "on; state 1, poll 100 ms, wake mask 0x13, ..."; "off; ..." without sm8750-sleep=1; absent before
// 0062): whether system sleep exists, and the kernel's wake mask.
inline void parseSleep(const char *s, bool *on, uint32_t *mask)
{
  *on = false;
  *mask = 0;
  if (!s) return;
  *on = s[0] == 'o' && s[1] == 'n' && s[2] == ';';
  static const char kKey[] = "wake mask ";
  for (const char *p = s; *p; ++p) {
    unsigned i = 0;
    while (kKey[i] && p[i] == kKey[i]) ++i;
    if (kKey[i]) continue;
    p += i;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    uint32_t v = 0;
    for (;; ++p) {
      const char ch = *p;
      const int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
      if (d < 0) break;
      if (v > UINT32_MAX / 16) return;
      v = v * 16 + uint32_t(d);
    }
    if (*p && *p != ',' && *p != ';' && *p != ' ' && *p != '\n') return;
    *mask = v;
    return;
  }
}

// Where the system sleep state came from (resolveSleep).
enum class SleepSource : uint8_t { kernel, bootArgs, absent, unreadable };
constexpr int kErrPerm = 1, kErrNoEnt = 2;   // EPERM, ENOENT (sys/errno.h; the kext checks them)

// machdep.sm8750_sleep's read resolved: kernel_sysctlbyname's error, the string it gave, and the two boot arguments k27 0062
// reads itself (sm8750-sleep, sm8750-sleep-wake, the latter's default the power key).
//   0       the kernel's string (parseSleep).
//   ENOENT  no such OID (the name lookup failed): a kernel before 0062, no system sleep.
//   EPERM   the OID exists (the name lookup, which is CTLFLAG_KERN, found it), but sysctl_root refuses an in-kernel read of an
//           OID without CTLFLAG_KERN: every 0062-0064 kernel built before 2026-11-12. The state is then the kernel's own rule from
//           the boot arguments: on with sm8750-sleep=1 (0062 also needs the SMC conduit, which every native boot has), the wake
//           mask sm8750-sleep-wake when on, the power key when off (0062 reads the mask only when on).
//   other   unreadable: taken as no system sleep.
inline SleepSource resolveSleep(int err, const char *s, uint32_t argSleep, uint32_t argWake, bool *on, uint32_t *mask)
{
  if (err == 0) {
    parseSleep(s, on, mask);
    return SleepSource::kernel;
  }
  parseSleep(nullptr, on, mask);
  if (err == kErrNoEnt) return SleepSource::absent;
  if (err != kErrPerm) return SleepSource::unreadable;
  *on = argSleep == 1;
  *mask = *on ? argWake : kWakePowerKey;
  return SleepSource::bootArgs;
}

// The second (UTC) of the root domain's wake-by-date setting; a year of 0 is none.
inline uint32_t wakeSecond(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute, uint32_t second)
{
  if (year < 1970 || month < 1 || month > 12) return 0;
  const uint32_t y = month <= 2 ? year - 1 : year, m = (month + 9) % 12;   // the year from March: a leap day is its last
  const uint32_t days = y * 365 + y / 4 - y / 100 + y / 400 + (m * 153 + 2) / 5 + day - 1 - 719468;
  return days * 86400 + hour * 3600 + minute * 60 + second;
}

inline const char *lidName(Lid l) { return l == Lid::open ? "open" : l == Lid::closed ? "closed" : "unknown"; }
inline const char *powerName(Power p) { return p == Power::external ? "external power" : p == Power::battery ? "battery" : "unknown"; }
inline const char *screenName(Screen s) { return s == Screen::on ? "on" : s == Screen::off ? "off" : "unknown"; }
inline const char *closeName(Close c) { return c == Close::sleep ? "sleep" : c == Close::lock ? "lock" : "none"; }
inline const char *profileName(Profile p) { return p == Profile::saver ? "Power Saver" : "Balanced"; }
inline const char *thermalName(Thermal t)
{
  return t == Thermal::normal ? "normal" : t == Thermal::warm ? "warm" : t == Thermal::passive ? "PASSIVE" : t == Thermal::critical ? "CRITICAL" : "unknown";
}
inline const char *rootName(uint32_t m)
{
  switch (m) {
    case kSleepNow: return "kIOPMSleepNow";
    case kClamshellClosed: return "kIOPMClamshellClosed";
    case kClamshellOpened: return "kIOPMClamshellOpened";
    case kDisableClamshell: return "kIOPMDisableClamshell";
    case kEnableClamshell: return "kIOPMEnableClamshell";
    case kSetAcAdaptorConnected: return "kIOPMSetACAdaptorConnected (none)";
    case kSetAcAdaptorConnected | kSetValue: return "kIOPMSetACAdaptorConnected (connected)";
    default: return "?";
  }
}

}  // namespace sm8750policy

#endif
