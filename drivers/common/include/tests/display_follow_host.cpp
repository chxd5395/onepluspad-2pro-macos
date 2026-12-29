// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for sm8750display::Follow: publish notification callback, panel preference,
// power-state delivery, interest reporting, and stop()/cleanup without leaks.
#include "Sm8750DisplayFollow.h"
#include <cstdio>

namespace {

struct Harness {
	sm8750display::Follow *follow = nullptr;
	int powerCalls = 0;
	int lastState = sm8750display::kUnknown;
	int publishCalls = 0;
	int stateAtPublish = sm8750display::kUnknown;
	IOService *lastDisplay = nullptr;
	std::string lastUuid;

	static void onPower(void *ctx, int state)
	{
		auto *h = static_cast<Harness *>(ctx);
		++h->powerCalls;
		h->lastState = state;
	}

	static void onPublish(void *ctx, IOService *display)
	{
		auto *h = static_cast<Harness *>(ctx);
		++h->publishCalls;
		h->lastDisplay = display;
		h->stateAtPublish = h->follow ? h->follow->state() : sm8750display::kUnknown;
		OSObject *o = display ? display->copyProperty("IOMFBUUID") : nullptr;
		if (OSString *s = OSDynamicCast(OSString, o)) {
			h->lastUuid = s->getCStringNoCopy();
		} else {
			h->lastUuid.clear();
		}
		OSSafeReleaseNULL(o);
	}
};

IOService *
makeDisplay(bool marked, const char *uuid, int initialPower)
{
	auto *d = new IOService("NativeGopDisplay");
	if (marked) {
		d->setProp(sm8750display::kMessagesKey, new OSBoolean(true));
	}
	if (uuid != nullptr) {
		d->setProp("IOMFBUUID", new OSString(uuid));
	}
	if (initialPower >= 0) {
		d->setProp(sm8750display::kPowerKey, new OSBoolean(initialPower != 0));
	}
	return d;
}

void
testAlreadyPublishedBeforePower()
{
	host_iokit::reset();
	IOService *panel = makeDisplay(true, "4E474F50-4449-5350-0000-000000008750", -1);
	host_iokit::publishService(panel);

	Harness h;
	sm8750display::Follow follow;
	h.follow = &follow;
	assert(follow.start(&Harness::onPower, &h, &Harness::onPublish));
	assert(follow.found());
	assert(follow.interested());
	assert(follow.evented());
	assert(follow.state() == sm8750display::kUnknown);
	// Publish callback fires synchronously even before sm8750-display-power is set.
	assert(h.publishCalls == 1);
	assert(h.lastDisplay == panel);
	assert(h.lastUuid == "4E474F50-4449-5350-0000-000000008750");
	assert(h.stateAtPublish == sm8750display::kUnknown);
	assert(h.powerCalls == 0);

	// Unrelated property changes and non-property-change messages do not alter state.
	panel->messagePropertyChange("other-key");
	assert(h.powerCalls == 0 && follow.changes() == 0);
	assert(panel->message(0xe0000001u, sm8750display::kPowerKey) == kIOReturnUnsupported);
	assert(h.powerCalls == 0 && follow.changes() == 0);

	panel->setProp(sm8750display::kPowerKey, new OSBoolean(true));
	panel->messagePropertyChange(sm8750display::kPowerKey);
	assert(follow.state() == sm8750display::kOn && !follow.dark());
	assert(h.powerCalls == 1 && h.lastState == sm8750display::kOn && follow.changes() == 1);

	panel->setProp(sm8750display::kPowerKey, new OSBoolean(false));
	panel->messagePropertyChange(sm8750display::kPowerKey);
	assert(follow.state() == sm8750display::kOff && follow.dark());
	assert(h.powerCalls == 2 && h.lastState == sm8750display::kOff && follow.changes() == 2);

	follow.stop();
	follow.stop(); // idempotent
	assert(panel->interestCount() == 0);
	assert(panel->retainCount() == 1);
	panel->release();
	assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
}

// The keyboard cover's hall sensor: a number of a service found by its name, 0 with the cover closed.
void
testNamedService()
{
	host_iokit::reset();
	const char *const key = "erhai-keyboard-hall";
	IOService *display = makeDisplay(true, nullptr, 0);
	host_iokit::publishService(display);
	Harness h;
	sm8750display::Follow follow{"sm8750-keyboard", key};
	assert(follow.start(&Harness::onPower, &h));
	assert(!follow.found() && !follow.dark() && h.powerCalls == 0);

	// Not read yet: not closed.
	auto *keyboard = new IOService("sm8750-keyboard");
	host_iokit::publishService(keyboard);
	assert(follow.found() && follow.state() == sm8750display::kUnknown && !follow.dark() && h.powerCalls == 0);

	keyboard->setProp(key, new OSNumber(0));
	keyboard->messagePropertyChange(sm8750display::kPowerKey);
	assert(!follow.dark());
	keyboard->messagePropertyChange(key);
	assert(follow.dark() && h.powerCalls == 1 && h.lastState == sm8750display::kOff);
	keyboard->setProp(key, new OSNumber(1));
	keyboard->messagePropertyChange(key);
	assert(!follow.dark() && h.powerCalls == 2 && h.lastState == sm8750display::kOn);

	follow.stop();
	assert(keyboard->interestCount() == 0);
	keyboard->release();
	display->release();
	assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
}

void
testLatePublishAndPanelPreference()
{
	host_iokit::reset();
	Harness h;
	sm8750display::Follow follow;
	h.follow = &follow;
	assert(follow.start(&Harness::onPower, &h, &Harness::onPublish));
	assert(!follow.found() && !follow.interested() && h.publishCalls == 0);

	// Unmarked instance arrives first without UUID.
	IOService *unmarked = makeDisplay(false, nullptr, -1);
	host_iokit::publishService(unmarked);
	assert(follow.found() && follow.interested() && !follow.evented());
	assert(h.publishCalls == 1 && h.lastDisplay == unmarked && h.lastUuid.empty());
	assert(unmarked->interestCount() == 1 && unmarked->retainCount() == 2);

	// Marked panel instance replaces the unmarked one, releases its interest and ref, updates state BEFORE onPublish, and delivers IOMFBUUID.
	IOService *panel = makeDisplay(true, "4E474F50-4449-5350-0000-000000008750", 0);
	host_iokit::publishService(panel);
	assert(unmarked->interestCount() == 0 && unmarked->retainCount() == 1);
	assert(panel->interestCount() == 1 && panel->retainCount() == 2);
	assert(h.publishCalls == 2 && h.lastDisplay == panel);
	assert(h.lastUuid == "4E474F50-4449-5350-0000-000000008750");
	assert(h.stateAtPublish == sm8750display::kOff);
	assert(h.powerCalls == 1 && h.lastState == sm8750display::kOff);

	// Subsequent NativeGopDisplay instances (marked or unmarked) do not replace the panel or re-fire publish.
	IOService *extra = makeDisplay(true, "00000000-0000-0000-0000-000000000002", 1);
	host_iokit::publishService(extra);
	assert(extra->interestCount() == 0 && extra->retainCount() == 1);
	assert(h.publishCalls == 2 && h.lastDisplay == panel && follow.state() == sm8750display::kOff);

	follow.stop();
	assert(panel->interestCount() == 0 && panel->retainCount() == 1);
	unmarked->release();
	panel->release();
	extra->release();
	assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
}

void
testSupersededAdoptAndStopRace()
{
	// 1. Concurrent adopt(panel) overtakes adopt(unmarked) before unmarked finishes readState():
	//    unmarked must see gen_ advanced and must not overwrite panel's state or publish callback.
	{
		host_iokit::reset();
		Harness h;
		sm8750display::Follow follow;
		h.follow = &follow;
		assert(follow.start(&Harness::onPower, &h, &Harness::onPublish));

		IOService *unmarked = makeDisplay(false, "00000000-0000-0000-0000-000000000001", 1);
		static IOService *panel = nullptr;
		panel = makeDisplay(true, "4E474F50-4449-5350-0000-000000008750", 0);
		host_iokit::onPowerCopy = []() { host_iokit::publishService(panel); };
		host_iokit::publishService(unmarked);

		assert(h.publishCalls == 1 && h.lastDisplay == panel);
		assert(h.lastUuid == "4E474F50-4449-5350-0000-000000008750");
		assert(h.stateAtPublish == sm8750display::kOff);
		assert(follow.state() == sm8750display::kOff && follow.dark());
		assert(unmarked->interestCount() == 0 && unmarked->retainCount() == 1);
		assert(panel->interestCount() == 1 && panel->retainCount() == 2);

		follow.stop();
		unmarked->release();
		panel->release();
		panel = nullptr;
		assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
	}

	// 2. stop() races during oldInterest->remove() on replacement: no callbacks fire after stop().
	{
		host_iokit::reset();
		Harness h;
		sm8750display::Follow follow;
		h.follow = &follow;
		assert(follow.start(&Harness::onPower, &h, &Harness::onPublish));

		IOService *firstUnmarked = makeDisplay(false, "00000000-0000-0000-0000-000000000001", 1);
		host_iokit::publishService(firstUnmarked);
		assert(h.publishCalls == 1 && follow.state() == sm8750display::kOn);

		IOService *secondPanel = makeDisplay(true, "4E474F50-4449-5350-0000-000000008750", 0);
		static sm8750display::Follow *racingFollow = nullptr;
		racingFollow = &follow;
		host_iokit::onInterestRemove = []() { racingFollow->stop(); };
		host_iokit::publishService(secondPanel);

		assert(h.publishCalls == 1);
		assert(!follow.found() && follow.state() == sm8750display::kUnknown);
		firstUnmarked->release();
		secondPanel->release();
		assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
	}
}

void
testTwoArgCompatibilityAndFailureCleanup()
{
	host_iokit::reset();
	Harness h;
	sm8750display::Follow follow;
	h.follow = &follow;

	// If addMatchingNotification fails, start() cleans up its lock and can be retried cleanly.
	host_iokit::failMatching = true;
	assert(!follow.start(&Harness::onPower, &h));
	assert(host_iokit::liveLocks == 0);
	host_iokit::failMatching = false;

	// Two-argument callers (DpuSlices, Sm8750Gpu) keep working unchanged even when registerInterest fails.
	host_iokit::failInterest = true;
	IOService *panel = makeDisplay(true, "4E474F50-4449-5350-0000-000000008750", 0);
	host_iokit::publishService(panel);
	assert(follow.start(&Harness::onPower, &h));
	assert(follow.found() && !follow.interested() && follow.dark());
	assert(h.powerCalls == 1 && h.lastState == sm8750display::kOff);

	follow.stop();

	// Three-argument caller also receives onPublish when registerInterest fails, with interested() == false.
	Harness h2;
	h2.follow = &follow;
	assert(follow.start(&Harness::onPower, &h2, &Harness::onPublish));
	assert(follow.found() && !follow.interested() && h2.publishCalls == 1 && h2.stateAtPublish == sm8750display::kOff);

	follow.stop();
	panel->release();
	assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
}

} // namespace

int
main()
{
	testAlreadyPublishedBeforePower();
	testNamedService();
	testLatePublishAndPanelPreference();
	testSupersededAdoptAndStopRace();
	testTwoArgCompatibilityAndFailureCleanup();
	std::printf("PASS display_follow_host\n");
	return 0;
}
