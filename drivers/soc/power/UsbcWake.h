// SPDX-License-Identifier: BSD-2-Clause-Patent
// Event-driven UCSI observation wake slot and change tracker shared between ErhaiPower and Sm8750UsbHost, and the USB-C presence
// word ErhaiPower publishes for Sm8750Dwc3.
#pragma once
#include <stdint.h>
#ifdef KERNEL
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <kern/sched_prim.h>
#endif

namespace erhaipower {

// The port as UCSI last confirmed it, in one word ErhaiPower's worker alone writes (UsbcPort, on IOResources as kResource): bits 1:0
// the state, bits 31:2 the detaches, each a port read empty after a partner or after not knowing. Known: a committed connector status
// stands (no failure, link change or change indication since). A refresh or a repeated status changes nothing.
struct UsbcPresence {
    static constexpr const char *kResource = "ErhaiUsbcPresence";
    static constexpr uint32_t kUnknown = 0, kEmpty = 1, kHost = 2, kPeripheral = 3;   // kHost: a computer or a charger

    // UCSI's connector partner type: 2 a UFP, 4 a powered cable and a UFP.
    static bool peripheral(unsigned partnerType) { return partnerType == 2 || partnerType == 4; }
    static uint32_t next(uint32_t word, bool known, bool connected, unsigned partnerType)
    {
        const uint32_t state = !known ? kUnknown : !connected ? kEmpty : peripheral(partnerType) ? kPeripheral : kHost;
        return ((word & ~3u) + (state == kEmpty && (word & 3u) != kEmpty ? 4u : 0u)) | state;
    }
    static uint32_t detaches(uint32_t word) { return word >> 2; }
};

// Sm8750Dwc3's VBUS/session override: on for a computer or a charger only. On an empty port the D+ pull-up it enables feeds an
// unpowered partner's VBUS past vSafe0V (0.8 V, USB Type-C), and the port never sees it as a sink. A status lost later leaves the
// override, as Linux leaves the role, but on a port that was empty: with no status for kWaitUs, at boot or later, there is no UCSI to
// see the computer that is plugged in, and the debug channel must not need one.
struct UsbcSession {
    static constexpr uint64_t kWaitUs = 15000000;   // UsbCold.h kWatchDefaultS
    uint32_t last = UsbcPresence::kUnknown;
    bool on = false;
    uint64_t until = 0;

    bool follow(uint32_t word, uint64_t nowUs)
    {
        const uint32_t state = word & 3u;
        if (state != UsbcPresence::kUnknown) {
            last = state;
            on = state == UsbcPresence::kHost;
            until = 0;
        } else if (!on && last != UsbcPresence::kPeripheral) {
            if (!until) until = nowUs + kWaitUs;
            on = nowUs >= until;
        }
        return on;
    }
    uint64_t dueUs() const { return on ? 0 : until; }   // when follow() changes by the clock alone; 0: never
};

struct UsbcPort {
    volatile uint32_t word;               // UsbcPresence
    volatile uint32_t *volatile waiter;   // Sm8750Dwc3's wake-up word: moved and woken after each change of `word`

#ifdef KERNEL
    // Published once ErhaiPower's worker runs, for the rest of the boot; null until then, and without ErhaiPower.
    static UsbcPort *find()
    {
        static UsbcPort *published;
        if (!published)
            if (OSData *d = OSDynamicCast(OSData, IOService::getResourceService()->getProperty(UsbcPresence::kResource)))
                if (d->getLength() == sizeof(UsbcPort))
                    published = static_cast<UsbcPort *>(const_cast<void *>(d->getBytesNoCopy()));
        return published;
    }
    uint32_t read() const { return __atomic_load_n(&word, __ATOMIC_ACQUIRE); }
    // The reader that sleeps: with its word registered before it reads, no change goes unseen.
    void follow(volatile uint32_t *wake) { __atomic_store_n(&waiter, wake, __ATOMIC_SEQ_CST); }
    void publish(uint32_t next)
    {
        if (next == word) return;
        __atomic_store_n(&word, next, __ATOMIC_SEQ_CST);
        if (volatile uint32_t *wake = __atomic_load_n(&waiter, __ATOMIC_SEQ_CST)) {
            __atomic_add_fetch(wake, 1, __ATOMIC_RELEASE);
            thread_wakeup((event_t)(uintptr_t)wake);
        }
    }
#endif
};

struct UsbcWakeKey {
    bool ready = false;
    bool valid = false;
    uint32_t pd = 0;
    uint32_t generation = 0;
    uint16_t ucsiVersion = 0;
    uint8_t connector = 0;
    uint8_t statusBytes = 0;
    uint8_t status[16] = {};

    bool operator==(const UsbcWakeKey &o) const
    {
        if (ready != o.ready || valid != o.valid || pd != o.pd || generation != o.generation ||
            ucsiVersion != o.ucsiVersion || connector != o.connector || statusBytes != o.statusBytes)
            return false;
        for (unsigned i = 0; i < 16; ++i)
            if (status[i] != o.status[i]) return false;
        return true;
    }
    bool operator!=(const UsbcWakeKey &o) const { return !(*this == o); }
};

struct UsbcWakeTracker {
    bool initialized = false;
    UsbcWakeKey last{};

    bool observe(const UsbcWakeKey &next)
    {
        if (!initialized || next != last) {
            initialized = true;
            last = next;
            return true;
        }
        return false;
    }
};

struct UsbcWakeSlot {
    uint32_t claimed = 0;
    void (*wake)(void *) = nullptr;
    void *ctx = nullptr;

    bool attach(void (*fn)(void *), void *arg)
    {
        if (!fn) return false;
        uint32_t expected = 0;
        if (!__atomic_compare_exchange_n(&claimed, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return false;
        ctx = arg;
        __atomic_store_n(&wake, fn, __ATOMIC_RELEASE);
        return true;
    }

    void notify()
    {
        void (*fn)(void *) = __atomic_load_n(&wake, __ATOMIC_ACQUIRE);
        if (fn) fn(ctx);
    }
};

}  // namespace erhaipower
