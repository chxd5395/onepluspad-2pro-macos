// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for ErhaiPower -> Sm8750UsbHost event-driven UCSI wakeups, and ErhaiPower's USB-C presence word for Sm8750Dwc3.
#include <cstdio>
#include "ChargeContract.h"
#include "UsbcWake.h"

namespace {

using namespace erhaipower;

static int gFailures = 0;

static void check(bool cond, const char *msg)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++gFailures;
    }
}

static void testUcsiWakeTracker()
{
    UsbcWakeTracker tracker;
    UsbcWakeKey k{};
    k.ready = true;
    k.valid = true;
    k.pd = 1;
    k.generation = 1;
    k.ucsiVersion = 0x0200;
    k.connector = 1;
    k.statusBytes = 9;
    k.status[2] = 0x01;  // connected

    check(tracker.observe(k), "first UCSI observation triggers wake");
    check(!tracker.observe(k), "steady-state identical observation does not trigger wake");

    // Periodic contractRefresh refreshes timestamps/seq in ErhaiPower without changing status bytes;
    // UsbcWakeKey omits updated_ms so steady state stays quiet.
    check(!tracker.observe(k), "identical status after refresh stays quiet");

    k.status[2] = 0x00;  // unplugged
    check(tracker.observe(k), "unplug status change triggers immediate wake");
    check(!tracker.observe(k), "steady-state unplugged stays quiet");

    k.status[4] = 0x10;  // RDO / power role change
    check(tracker.observe(k), "status byte transition triggers immediate wake");

    k.valid = false;
    check(tracker.observe(k), "fresh-to-stale or quarantine transition triggers wake");

    k.generation = 2;
    check(tracker.observe(k), "DSP generation change triggers wake");

    k.ready = false;
    check(tracker.observe(k), "channel down triggers wake");
}

static void testUsbcWakeSlot()
{
    UsbcWakeSlot slot;
    int wakeCount = 0;
    auto cb = [](void *ctx) { ++(*static_cast<int *>(ctx)); };

    slot.notify();
    check(wakeCount == 0, "notify before attach is a no-op");

    check(!slot.attach(nullptr, &wakeCount), "null wake callback rejected");
    check(slot.attach(cb, &wakeCount), "first CAS attach succeeds");
    check(!slot.attach(cb, &wakeCount), "second CAS attach refused");

    slot.notify();
    slot.notify();
    check(wakeCount == 2, "notify invokes callback with attached context");
}

// The worker's word after each UCSI frame (ErhaiPower publishPresence), against the contract that commits the statuses.
static void testPresence()
{
    Sm8750ChargeContract c;
    sm8750_contract_init(&c);
    uint32_t word = 0;
    const auto sample = [&] { word = UsbcPresence::next(word, c.status_valid, c.connected, c.status_raw[3] >> 5); };
    const auto relink = [&] {
        sm8750_contract_link(&c, 1);
        c.initialized = 1;
        sample();
    };
    const auto frame = [&](uint32_t opcode, uint32_t cci, uint32_t flags, bool inFlight) {
        uint8_t f[64] = {};
        sm8750_contract_put32(f, SM8750_CONTRACT_OWNER);
        sm8750_contract_put32(f + 4, 1);
        sm8750_contract_put32(f + 8, opcode);
        f[13] = 1;  // UCSI 1.0
        sm8750_contract_put32(f + 16, cci);
        sm8750_contract_put32(f + 28, flags);
        if (inFlight) c.in_flight = SM8750_CONTRACT_READ;
        sm8750_contract_receive(&c, 1, f, opcode == SM8750_CONTRACT_NOTIFY ? 24 : sizeof f);
        sample();
    };
    const auto status = [&](uint32_t flags) {  // GET_CONNECTOR_STATUS, then the ACK that commits it
        c.stage = Sm8750ContractStatus;
        frame(SM8750_CONTRACT_READ, (1u << 31) | (9u << 8), flags, true);
        frame(SM8750_CONTRACT_READ, 1u << 29, 0, true);
    };
    const auto is = [&](uint32_t state, uint32_t detaches) {
        return (word & 3u) == state && UsbcPresence::detaches(word) == detaches;
    };
    constexpr uint32_t partner = 1u << 19 | 1u << 29;  // connected to a DFP, not PD (committed without a source list)
    constexpr uint32_t device = 1u << 19 | 2u << 29, hub = 1u << 19 | 4u << 29;  // a UFP, a UFP behind a powered cable

    relink();
    check(is(UsbcPresence::kUnknown, 0), "no status yet: nothing known");
    status(partner);
    check(is(UsbcPresence::kHost, 0), "a partner");
    status(partner);
    check(is(UsbcPresence::kHost, 0), "a refresh with the partner changes nothing");
    status(0);
    check(is(UsbcPresence::kEmpty, 1), "the port empty: one detach");
    status(0);
    check(is(UsbcPresence::kEmpty, 1), "a refresh of the empty port is no detach");
    frame(SM8750_CONTRACT_READ, 1u << 29, 0, false);
    check(is(UsbcPresence::kEmpty, 1), "a repeated reply, nothing in flight, is no detach");
    frame(SM8750_CONTRACT_NOTIFY, 0, 0, false);
    check(is(UsbcPresence::kEmpty, 1), "a notification leaves the status standing");
    sm8750_contract_link(&c, 0);
    sample();
    check(is(UsbcPresence::kUnknown, 1), "UCSI lost: nothing known, the detaches kept");
    relink();
    status(0);
    check(is(UsbcPresence::kEmpty, 2), "empty again after not knowing: a detach");
    sm8750_contract_timeout(&c, 1);
    sample();
    check(is(UsbcPresence::kUnknown, 2), "a quarantined link: nothing known");
    relink();
    status(partner);
    status(0);
    check(is(UsbcPresence::kEmpty, 3), "a partner, then empty: a detach");
    status(device);
    check(is(UsbcPresence::kPeripheral, 3), "a UFP is a peripheral");
    status(hub);
    check(is(UsbcPresence::kPeripheral, 3), "so is one behind a powered cable");
}

}  // namespace

int main()
{
    testUcsiWakeTracker();
    testUsbcWakeSlot();
    testPresence();
    if (gFailures) return 1;
    std::printf("usb-host-lpm-ucsi: ok\n");
    return 0;
}
