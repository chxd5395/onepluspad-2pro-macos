// SPDX-License-Identifier: BSD-2-Clause-Patent
// Following the panel's display power without polling (docs/policy.md 5.6, docs/power.md "Idle wakeups by driver"):
// NativeGopDisplay publishes "sm8750-display-power" (boolean) on every power change call and messages
// kIOMessageServicePropertyChange (argument: the property's name) on each change; its "sm8750-display-power-messages" = true says so
// before it registers. A driver that wants the display's state keeps one sm8750display::Follow, calls start() once (thread context,
// after its own setup), and reads state() whenever it needs it (lock-free, any context); an optional callback runs on each change,
// and an optional PublishedCallback runs whenever a NativeGopDisplay instance is adopted (at start if already published, or later).
//
// Both callbacks run in the sender's / IOKit notification context (power changes inside NativeGopDisplay's gated work loop). They may
// only read properties or record (atomics, thread_wakeup, IOLockWakeup, or a short lock the driver never holds while calling
// NativeGopDisplay): never call back into NativeGopDisplay, never call registerService(), never wait on I/O, never print at length.
//
// The panel's instance is preferred: one with sm8750-display-power-messages replaces one without. Without the property (a NativeGopDisplay from before 2026-11-12)
// the messages still arrive if it sends them (from 2026-11-11); state() is then what the property says, read at each message and at
// start. Use it from one translation unit of a kext (its functions are inline).
//
// Follow(service, key) follows a boolean or number property of a board's own driver the same way: the driver sets it, then sends its
// name.
#ifndef SM8750_DISPLAY_FOLLOW_H
#define SM8750_DISPLAY_FOLLOW_H

#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <string.h>

namespace sm8750display {

enum : int { kUnknown = -1, kOff = 0, kOn = 1 };
constexpr const char *kPowerKey = "sm8750-display-power";
constexpr const char *kMessagesKey = "sm8750-display-power-messages";

// The property as a state: -1 absent (no NativeGopDisplay, or before WindowServer's first power call), 0 off, 1 on.
inline int
readState(IOService *display, const char *key = kPowerKey)
{
	if (display == nullptr) {
		return kUnknown;
	}
	OSObject *o = display->copyProperty(key);
	int r = kUnknown;
	if (OSBoolean *b = OSDynamicCast(OSBoolean, o)) {
		r = b->isTrue() ? kOn : kOff;
	} else if (OSNumber *n = OSDynamicCast(OSNumber, o)) {
		r = n->unsigned32BitValue() ? kOn : kOff;
	}
	OSSafeReleaseNULL(o);
	return r;
}

inline bool
marked(IOService *display)
{
	OSObject *o = display ? display->copyProperty(kMessagesKey) : nullptr;
	const bool m = OSDynamicCast(OSBoolean, o) && static_cast<OSBoolean *>(o)->isTrue();
	OSSafeReleaseNULL(o);
	return m;
}

class Follow {
public:
	using Callback = void (*)(void *context, int state);
	using PublishedCallback = void (*)(void *context, IOService *display);

	constexpr Follow() = default;
	// SERVICE: the name a driver gives its service (Sm8750BoardServices.h).
	constexpr Follow(const char *service, const char *key) : service_(service), key_(key) {}

	// Once, thread context. False when nothing could be set up (no lock, no notification): state() then stays unknown.
	bool
	start(Callback callback, void *context, PublishedCallback onPublished = nullptr)
	{
		if (lock_ != nullptr) {
			return true;
		}
		callback_ = callback;
		onPublished_ = onPublished;
		context_ = context;
		__atomic_store_n(&stopped_, 0u, __ATOMIC_RELEASE);
		lock_ = IOLockAlloc();
		if (lock_ == nullptr) {
			return false;
		}
		OSDictionary *match = service_ ? IOService::nameMatching(service_) : IOService::serviceMatching("NativeGopDisplay");
		if (match == nullptr) {
			callback_ = nullptr;
			onPublished_ = nullptr;
			context_ = nullptr;
			IOLockFree(lock_);
			lock_ = nullptr;
			return false;
		}
		notifier_ = IOService::addMatchingNotification(gIOPublishNotification, match, &Follow::published, this, nullptr);
		match->release();
		if (notifier_ == nullptr) {
			stop();
			return false;
		}
		return true;
	}

	// Thread context, serialized with start(). Drains both notifiers before freeing the lock.
	void
	stop()
	{
		if (lock_ == nullptr) {
			return;
		}
		IOLockLock(lock_);
		__atomic_store_n(&stopped_, 1u, __ATOMIC_RELEASE);
		IONotifier *notifier = notifier_;
		notifier_ = nullptr;
		IOLockUnlock(lock_);
		if (notifier != nullptr) {
			notifier->remove();
		}
		IOLockLock(lock_);
		IONotifier *interest = interest_;
		IOService *display = display_;
		interest_ = nullptr;
		display_ = nullptr;
		IOLockUnlock(lock_);
		if (interest != nullptr) {
			interest->remove();
		}
		OSSafeReleaseNULL(display);
		__atomic_store_n(&state_, kUnknown, __ATOMIC_RELEASE);
		__atomic_store_n(&marked_, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&found_, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&interested_, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&messages_, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&gen_, 0u, __ATOMIC_RELEASE);
		callback_ = nullptr;
		onPublished_ = nullptr;
		context_ = nullptr;
		IOLock *lock = lock_;
		lock_ = nullptr;
		__atomic_store_n(&stopped_, 0u, __ATOMIC_RELEASE);
		IOLockFree(lock);
	}

	int state() const { return __atomic_load_n(&state_, __ATOMIC_ACQUIRE); }
	bool dark() const { return state() == kOff; }
	bool found() const { return __atomic_load_n(&found_, __ATOMIC_ACQUIRE) != 0; }
	bool interested() const { return __atomic_load_n(&interested_, __ATOMIC_ACQUIRE) != 0; }
	bool evented() const { return __atomic_load_n(&marked_, __ATOMIC_ACQUIRE) != 0 || changes() != 0; }
	uint32_t changes() const { return __atomic_load_n(&messages_, __ATOMIC_ACQUIRE); }

private:
	static bool
	published(void *target, void *, IOService *service, IONotifier *)
	{
		static_cast<Follow *>(target)->adopt(service);
		return true;
	}

	static IOReturn
	interest(void *target, void *, UInt32 type, IOService *provider, void *arg, vm_size_t)
	{
		if (type != kIOMessageServicePropertyChange) {
			return kIOReturnUnsupported;
		}
		const char *name = static_cast<const char *>(arg);
		Follow *self = static_cast<Follow *>(target);
		if (name == nullptr || strcmp(name, self->key_) != 0) {
			return kIOReturnSuccess;
		}
		if (__atomic_load_n(&self->stopped_, __ATOMIC_ACQUIRE) != 0) {
			return kIOReturnSuccess;
		}
		__atomic_add_fetch(&self->messages_, 1u, __ATOMIC_ACQ_REL);
		self->update(readState(provider, self->key_));
		return kIOReturnSuccess;
	}

	void
	update(int s)
	{
		const int before = __atomic_exchange_n(&state_, s, __ATOMIC_ACQ_REL);
		if (before != s && callback_ != nullptr) {
			callback_(context_, s);
		}
	}

	// The first NativeGopDisplay, or the panel's (marked) in place of an unmarked one. Interest first, then the first read.
	void
	adopt(IOService *service)
	{
		if (service == nullptr) {
			return;
		}
		const bool m = marked(service);
		IOLockLock(lock_);
		if (__atomic_load_n(&stopped_, __ATOMIC_ACQUIRE) != 0 || service == display_ || (display_ != nullptr && (marked_ || !m))) {
			IOLockUnlock(lock_);
			return;
		}
		IOService *old = display_;
		IONotifier *oldInterest = interest_;
		const uint32_t gen = __atomic_add_fetch(&gen_, 1u, __ATOMIC_ACQ_REL);
		service->retain();
		display_ = service;
		__atomic_store_n(&marked_, m ? 1u : 0u, __ATOMIC_RELEASE);
		interest_ = service->registerInterest(gIOGeneralInterest, &Follow::interest, this, nullptr);
		__atomic_store_n(&interested_, interest_ != nullptr ? 1u : 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&found_, 1u, __ATOMIC_RELEASE);
		IOLockUnlock(lock_);
		if (oldInterest != nullptr) {
			oldInterest->remove();
		}
		OSSafeReleaseNULL(old);
		const int s = readState(service, key_);
		if (__atomic_load_n(&stopped_, __ATOMIC_ACQUIRE) != 0 || __atomic_load_n(&gen_, __ATOMIC_ACQUIRE) != gen) {
			return;
		}
		update(s);
		if (__atomic_load_n(&stopped_, __ATOMIC_ACQUIRE) != 0 || __atomic_load_n(&gen_, __ATOMIC_ACQUIRE) != gen) {
			return;
		}
		if (onPublished_ != nullptr) {
			onPublished_(context_, service);
		}
	}

	const char *service_ = nullptr, *key_ = kPowerKey;
	IOLock *lock_ = nullptr;
	IONotifier *notifier_ = nullptr, *interest_ = nullptr;
	IOService *display_ = nullptr;
	Callback callback_ = nullptr;
	PublishedCallback onPublished_ = nullptr;
	void *context_ = nullptr;
	int state_ = kUnknown;
	uint32_t marked_ = 0, found_ = 0, interested_ = 0, messages_ = 0, gen_ = 0, stopped_ = 0;
};

} // namespace sm8750display

#endif
