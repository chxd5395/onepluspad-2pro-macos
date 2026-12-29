// SPDX-License-Identifier: BSD-2-Clause-Patent
// Who has the controller (PortRole.h PortSession): ErhaiPower's contract commits the UCSI statuses and publishes the observation and
// the presence word as its worker does after each pass. A status in flight leaves the session; a detach UCSI confirmed ends it; the
// next plug enters host mode again. Then every short run of events, against the rules themselves.
#include <cstdio>
#include <initializer_list>
#include "ChargeContract.h"
#include "UsbcObservation.h"
#include "PortRole.h"
#include "Sm8750UsbcContract.h"

namespace {

using namespace sm8750usbhost;
using erhaipower::UsbcPresence;

int gFailures = 0;

void check(bool cond, const char *msg)
{
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++gFailures;
  }
}

constexpr uint32_t kUfp = 1u << 19 | 1u << 20 | 2u << 29;   // connected, we source VBUS, the partner a UFP (an OTG drive)
constexpr uint32_t kDfp = 1u << 19 | 1u << 29;              // connected, we sink, the partner a DFP (a computer)

// ErhaiPower's side: the UCSI contract, and after each frame the word and the observation its worker publishes.
struct Power {
  Sm8750ChargeContract c;
  uint32_t word = 0;
  uint64_t now = 1000;
  Power() { sm8750_contract_init(&c); }
  void sample() { word = UsbcPresence::next(word, c.status_valid, c.connected, c.status_raw[3] >> 5); }
  Sm8750UsbcObservation observation() const { return sm8750_usbc_observe(&c, 1, 1, now); }
  void link(bool up)
  {
    sm8750_contract_link(&c, up);
    c.initialized = up;
    sample();
  }
  void frame(uint32_t opcode, uint32_t cci, uint32_t flags, bool inFlight)
  {
    uint8_t f[64] = {};
    sm8750_contract_put32(f, SM8750_CONTRACT_OWNER);
    sm8750_contract_put32(f + 4, 1);
    sm8750_contract_put32(f + 8, opcode);
    f[13] = 1;  // UCSI 1.0
    sm8750_contract_put32(f + 16, cci);
    sm8750_contract_put32(f + 28, flags);
    if (inFlight) c.in_flight = SM8750_CONTRACT_READ;
    sm8750_contract_receive(&c, now, f, opcode == SM8750_CONTRACT_NOTIFY ? 24 : sizeof f);
    sample();
  }
  void status(uint32_t flags)  // GET_CONNECTOR_STATUS, then the ACK that commits it
  {
    c.stage = Sm8750ContractStatus;
    frame(SM8750_CONTRACT_READ, 1u << 31 | 9u << 8, flags, true);
    frame(SM8750_CONTRACT_READ, 1u << 29, 0, true);
  }
  void notify() { frame(SM8750_CONTRACT_NOTIFY, 0, 0, false); }
  void commandComplete()  // the notification read: a command's completion, then its ACK
  {
    frame(SM8750_CONTRACT_READ, 1u << 31, 0, true);
    frame(SM8750_CONTRACT_READ, 1u << 29, 0, true);
  }
  void connectorChange() { frame(SM8750_CONTRACT_READ, 1u << 1, 0, true); }  // the notification read: connector 1 changed
};

// The port's thread, one pass; the hardware's part succeeds unless told otherwise.
using Step = PortSession::Step;
struct Manager {
  PortSession session;
  bool fresh = false, startOk = true, returnOk = true;
  Step pass(const Sm8750UsbcObservation &o, const uint32_t *presence, uint64_t now)
  {
    const sm8750ucsi::ConnectorStatus status = sm8750ucsi::decodeStatus(o.status, o.status_bytes);
    fresh = sm8750_usbc_observation_fresh(&o, now);
    const Step step = session.step(fresh ? &status : nullptr, presence, now);
    if (step != Step::none) session.done(step, step == Step::start ? startOk : returnOk);
    return step;
  }
  Step pass(const Power &p) { return pass(p.observation(), &p.word, p.now); }
  bool hosting() const { return session.hosting && !session.barred; }
};

// A UFP plugged in: host mode after the debounce.
void enter(Power &p, Manager &m, const char *what)
{
  m.pass(p);
  p.now += PortSession::kDebounceMs;
  check(m.pass(p) == Step::start && m.hosting(), what);
}

void testPartner()
{
  using namespace sm8750ucsi;
  for (unsigned type = 0; type < 8; ++type)
    for (const bool connected : {false, true})
      for (const bool provider : {false, true}) {
        const uint32_t flags = type << 29 | uint32_t(connected) << 19 | uint32_t(provider) << 20 | 1u << 21 | 3u << 16;
        const uint8_t bytes[9] = {uint8_t(flags), uint8_t(flags >> 8), uint8_t(flags >> 16), uint8_t(flags >> 24)};
        const ConnectorStatus s = decodeStatus(bytes, sizeof bytes);
        check(s.partnerType == type && s.connected == connected && s.provider == provider && s.partnerFlags == kPartnerFlagUsb &&
                  s.powerMode == kModePd,
              "the status decoded");
        check(s.peripheral() == (connected && (type == kPartnerUfp || type == kPartnerCableUfp)),
              "a peripheral by the partner's type alone, whichever way VBUS flows");
      }
}

void testStatusInFlight()
{
  Power p;
  Manager m;
  p.link(true);
  m.pass(p);
  p.status(kUfp);
  enter(p, m, "a UFP: host mode");
  check(!m.session.deadline(), "hosting: nothing to wait for");

  p.now += 100;
  p.notify();
  check(m.pass(p) == Step::none && !m.fresh && m.hosting(), "a notification pending, the snapshot not fresh: the session goes on");
  p.now += 100;
  p.commandComplete();
  check(m.pass(p) == Step::none && m.fresh && m.hosting(), "the notification a command's completion: the session goes on");

  p.now += 5000;
  p.notify();
  m.pass(p);
  p.status(kUfp);
  check(m.pass(p) == Step::none && m.hosting(), "the 5 s refresh's notification and status: the session goes on");

  p.now += SM8750_CONTRACT_FRESH_MS + 1;
  check(m.pass(p) == Step::none && !m.fresh && m.hosting(), "a snapshot past its age: the session goes on");

  p.link(false);
  check(m.pass(p) == Step::none && m.hosting(), "UCSI lost: the session goes on");
  p.link(true);
  p.status(kUfp);
  check(m.pass(p) == Step::none && m.hosting() && UsbcPresence::detaches(p.word) == 0, "UCSI back with the UFP: no detach, the session goes on");
}

void testDetach()
{
  Power p;
  Manager m;
  p.link(true);
  p.status(kUfp);
  enter(p, m, "a UFP: host mode");

  p.notify();
  p.connectorChange();
  check(m.pass(p) == Step::none && m.hosting(), "a connector change, its status not read yet: the session goes on");
  p.status(0);
  check(UsbcPresence::detaches(p.word) == 1, "the port read empty: one detach");
  check(m.pass(p) == Step::stop && m.session.ended && !m.session.hosting && !m.session.barred && !m.session.deadline(),
        "the detach ends the session, nothing held against the next connection");

  p.now += 3000;
  p.status(kUfp);
  enter(p, m, "the next plug: host mode again");

  p.status(0);
  p.status(kUfp);
  check(m.pass(p) == Step::stop && m.session.ended, "unplugged and plugged in again within one status read: the detach ends the session");
  check(m.pass(p) == Step::none && m.session.deadline() == p.now + PortSession::kDebounceMs, "the new connection waits its own debounce");
  p.now += PortSession::kDebounceMs;
  check(m.pass(p) == Step::start && m.hosting(), "the new connection: host mode again");

  p.link(false);
  m.pass(p);
  p.link(true);
  p.status(0);
  check(m.pass(p) == Step::stop && m.session.ended, "unplugged while UCSI was away: the detach counted on its return ends the session");
}

void testRole()
{
  Power p;
  Manager m;
  p.link(true);
  p.status(kUfp);
  enter(p, m, "a UFP: host mode");

  p.status(kDfp);
  check(m.pass(p) == Step::stop && !m.session.ended && !m.session.barred && !m.session.deadline(), "the partner a DFP by a committed status: device mode");
  p.status(kUfp);
  enter(p, m, "swapped back on the same connection: host mode after the debounce");

  // A dock: a DFP first, then a UFP, flapping: the debounce runs from the last swap.
  p.status(0);
  m.pass(p);
  for (const uint32_t partner : {kUfp, kDfp, kUfp}) {
    p.status(partner);
    check(m.pass(p) == Step::none, "the role still settling");
    p.now += PortSession::kDebounceMs - 1;
  }
  check(m.pass(p) == Step::none && m.session.deadline() == p.now + 1, "not before the debounce's end");
  m.session.later(p.now + 2000);
  check(m.pass(p) == Step::none && m.session.deadline() == p.now + 2000, "the device side not ready: asked again then");
  p.now += 2000;
  check(m.pass(p) == Step::start && m.hosting(), "and started");

  // What failed is not tried again on the same connection, and leaves no deadline behind.
  for (const bool start : {true, false}) {
    p.status(0);
    m.pass(p);
    m.startOk = !start;
    m.returnOk = start;
    p.status(kUfp);
    m.pass(p);
    p.now += PortSession::kDebounceMs;
    check(m.pass(p) == Step::start, "a start");
    if (!start) {
      p.status(kDfp);
      check(m.pass(p) == Step::stop, "a return that fails");
      p.status(kUfp);
    }
    m.startOk = m.returnOk = true;
    for (int i = 0; i < 3; ++i, p.now += PortSession::kDebounceMs)
      check(m.pass(p) == Step::none && !m.session.hosting && !m.session.deadline(), "barred on this connection");
    p.status(0);
    m.pass(p);
    p.status(kUfp);
    enter(p, m, "the next plug: host mode");
  }
}

void testNoUcsi()
{
  for (const bool published : {false, true}) {
    Power p;
    Manager m;
    for (int i = 0; i < 3; ++i, p.now += 2000)
      check(m.pass(Sm8750UsbcObservation{}, published ? &p.word : nullptr, p.now) == Step::none && !m.session.hosting && !m.session.deadline(),
            "UCSI never up: device mode");
  }
}

// Every run of seven events: the controller is a host only for a peripheral of this very connection, a second after it came; it is
// given back in the first pass that knows better; a failure is not repeated on the same connection; a deadline is never past.
void testEveryRun()
{
  enum { kPeripheral, kComputer, kEmpty, kUnplugReplug, kAway, kSecond, kFails, kEvents };
  constexpr unsigned kLength = 7;
  unsigned runs = 1;
  for (unsigned i = 0; i < kLength; ++i) runs *= kEvents;
  for (unsigned run = 0; run < runs; ++run) {
    Manager m;
    uint32_t word = 0;
    uint64_t now = 1000, since = 0;   // since: when the peripheral of this connection was first seen
    bool failed = false;              // on this connection
    unsigned code = run;
    for (unsigned i = 0; i < kLength; ++i, code /= kEvents) {
      const unsigned event = code % kEvents;
      Sm8750UsbcObservation o{};
      o.version = SM8750_USBC_OBSERVATION_VERSION;
      o.owned = o.ready = o.valid = o.connector = 1;
      o.status_bytes = 9;
      o.updated_ms = now;
      o.expires_ms = now + 1;
      const uint32_t flags = event == kPeripheral || event == kUnplugReplug ? kUfp : event == kComputer ? kDfp : 0;
      for (unsigned b = 0; b < 4; ++b) o.status[b] = uint8_t(flags >> 8 * b);
      const bool known = event <= kUnplugReplug;
      if (!known) o.valid = 0;
      bool ends = false;
      if (known) {
        const uint32_t was = UsbcPresence::detaches(word);
        if (event == kUnplugReplug) word = UsbcPresence::next(word, true, false, 0);
        word = UsbcPresence::next(word, true, event != kEmpty, flags >> 29);
        ends = event == kEmpty || (i && UsbcPresence::detaches(word) != was);
        if (ends) failed = false;
        if (flags != kUfp) since = 0;
        else if (!since || ends) since = now;
      } else if (event == kAway) {
        word = UsbcPresence::next(word, false, false, 0);
      } else if (event == kSecond) {
        now += PortSession::kDebounceMs;
      } else {
        m.startOk = m.returnOk = !m.startOk;
      }
      const bool was = m.session.hosting, ok = m.startOk;
      const Step step = m.pass(o, &word, now);
      const bool may = since && now - since >= PortSession::kDebounceMs && !failed;
      const Step right = was ? (since && !ends ? Step::none : Step::stop) : may ? Step::start : Step::none;
      if (step != right) {
        std::fprintf(stderr, "FAIL: run %u, event %u\n", run, i);
        ++gFailures;
        return;
      }
      if (step != Step::none && !ok && !ends) failed = true;
      check(!m.session.deadline() || m.session.deadline() > now, "a deadline past");
      check(m.session.hosting == (was ? step == Step::none : step == Step::start && ok), "who has the controller");
    }
  }
}

}  // namespace

int main()
{
  testPartner();
  testStatusInFlight();
  testDetach();
  testRole();
  testNoUcsi();
  testEveryRun();
  if (gFailures) return 1;
  std::printf("usb-host-session: ok\n");
  return 0;
}
