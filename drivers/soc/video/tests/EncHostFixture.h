// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 OnePlus Pad 2 Pro macOS Port Contributors.
// Minimal host-only IOKit/XNU shims for compiling and running vt/Sm8750VideoVTEncHost.cpp and vt/Sm8750VideoVTHost.cpp
// under ASan+UBSan in tests/vt_enc_host_session.cpp and tests/vt_dec_host_session.cpp.
#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

using IOReturn = int32_t;
using kern_return_t = int32_t;
using wait_result_t = int;
using IOOptionBits = uint32_t;
using task_t = void *;
using thread_t = void *;
using thread_continue_t = void (*)(void *, wait_result_t);
using boolean_t = int;
using vm_offset_t = uintptr_t;
using vm_size_t = uintptr_t;
using addr64_t = uint64_t;
using IOByteCount = uint64_t;

constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnNotFound = -536870160;
constexpr kern_return_t KERN_SUCCESS = 0;
constexpr int THREAD_UNINT = 0;
constexpr IOOptionBits kIODirectionOut = 2;
constexpr IOOptionBits kIODirectionInOut = 3;
constexpr IOOptionBits kIOMapAnywhere = 1;
constexpr IOOptionBits kIOMemoryMapperNone = 0x800;

static void *const kernel_task = nullptr;

#ifdef __x86_64__
// The drivers' cache maintenance, for this assembler: CTR_EL0 with its 64-byte lines, and nothing to clean.
__asm__(".macro mrs to, from\n mov $0x84448004, \\to\n.endm\n.macro dc op, at\n.endm\n.macro dsb kind\n.endm\n");
#endif

struct IOLock {
  std::mutex mtx;
  std::condition_variable cv;
};

inline IOLock *IOLockAlloc() { return new IOLock(); }
inline void IOLockFree(IOLock *l) { delete l; }
inline void IOLockLock(IOLock *l) { l->mtx.lock(); }
inline void IOLockUnlock(IOLock *l) { l->mtx.unlock(); }
inline void IOLockSleep(IOLock *l, void *, int)
{
  std::unique_lock<std::mutex> ul(l->mtx, std::adopt_lock);
  l->cv.wait_for(ul, std::chrono::milliseconds(5));
  ul.release();
}
inline void IOLockWakeup(IOLock *l, void *, bool) { l->cv.notify_all(); }
inline void IOSleep(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
inline void IOLog(const char *, ...) {}
inline void *IOMalloc(size_t n) { return std::malloc(n); }
inline void *IOMallocZero(size_t n) { return std::calloc(1, n); }
inline void IOFree(void *p, size_t) { std::free(p); }
inline bool PE_parse_boot_argn(const char *, void *v, int sz)
{
  if (v && sz == 4) { uint32_t zero = 0; std::memcpy(v, &zero, 4); }
  return false;
}

inline void clock_get_uptime(uint64_t *t)
{
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count();
  *t = uint64_t(ns);
}
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
inline thread_t current_thread() { return nullptr; }
inline void thread_set_thread_name(thread_t, const char *) {}
inline void thread_terminate(thread_t) {}
inline void thread_deallocate(thread_t) {}
inline kern_return_t kernel_thread_start(thread_continue_t fn, void *arg, thread_t *out)
{
  std::thread([fn, arg]() { fn(arg, 0); }).detach();
  if (out) *out = reinterpret_cast<thread_t>(1);
  return KERN_SUCCESS;
}

struct OSObject {
  virtual ~OSObject() = default;
  void retain() {}
  void release() { delete this; }
};
struct OSDictionary : OSObject {};

#define OSSafeReleaseNULL(p) do { if (p) { (p)->release(); (p) = nullptr; } } while (0)
#define OSDynamicCast(T, obj) dynamic_cast<T *>(obj)

struct IOMemoryMap : OSObject {
  void *addr = nullptr;
  uint64_t len = 0;
  uintptr_t getVirtualAddress() const { return reinterpret_cast<uintptr_t>(addr); }
  uint64_t getLength() const { return len; }
};

class IOMemoryDescriptor : public OSObject {
public:
  void *addr = nullptr;
  uint64_t len = 0;
  uint64_t getLength() const { return len; }
  IOReturn prepare(IOOptionBits = 0) { return kIOReturnSuccess; }
  IOReturn complete(IOOptionBits = 0) { return kIOReturnSuccess; }
  addr64_t getPhysicalSegment(IOByteCount, IOByteCount *, IOOptionBits) { return 0; }
  IOMemoryMap *createMappingInTask(task_t, uint64_t, IOOptionBits, uint64_t off = 0, uint64_t mapLen = 0)
  {
    auto *m = new IOMemoryMap();
    m->addr = static_cast<uint8_t *>(addr) + off;
    m->len = mapLen ? mapLen : len - off;
    return m;
  }
};

// IOService's matching, as Sm8750VideoVTCallerSurface.h uses it to find IOSurfaceRoot; the test defines
// IOSurface's members it calls (rootLookupSurface and the accessors).
struct IOService : OSObject {
  static OSDictionary *nameMatching(const char *) { return new OSDictionary(); }
  static IOService *copyMatchingService(OSDictionary *) { return new IOService(); }
  const void *metaCast(const char *name) const { return std::strcmp(name, "IOSurfaceRoot") ? nullptr : this; }
};
