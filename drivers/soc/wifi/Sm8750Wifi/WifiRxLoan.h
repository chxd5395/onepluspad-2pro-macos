// SPDX-License-Identifier: BSD-2-Clause-Patent
// A private L3 subtree after the arena, never covered by a block descriptor.
// The ladder owns every mapping. External mbufs can only release a ticket.
#pragma once
#include "WifiDp.h"
#include "WifiSmmuWindow.h"

namespace sm8750wifi {
struct RxPages {
  static constexpr uint32_t page = 4096, slots = kRxRefillEntries - 1, loans = 512, count = slots + loans;
  static constexpr uint32_t tables = (count + iova::kL2Entries - 1) / iova::kL2Entries;
  static_assert(kRxBufferBytes <= page && count <= UINT16_MAX && page * iova::kL2Entries == kIovaBlockBytes);
  struct Ticket {
    uint64_t *freeWord, bit;
    uint16_t id;
    const uint8_t *frame;
    uint32_t length, checksum;
    void giveBack() { __atomic_fetch_or(freeWord, bit, __ATOMIC_RELEASE); }
  };
  uint8_t *memory;
  uint64_t *pte, leaf[count], base;
  uint16_t active[slots];
  Ticket tickets[loans], *batch[kDpRxBudget];
  static_assert(loans % 64 == 0);
  uint64_t freeWords[loans / 64];
  uint32_t pending;
  bool disabled;

  template<class Physical>
  bool init(uint64_t *l2, uint64_t *l3, uint64_t tablePa, uint8_t *va, uint64_t start, Physical physical)
  {
    if (!va || !l2 || !l3 || !tablePa || (tablePa & (page - 1)) || !start ||
        start > (1ull << 30) - tables * kIovaBlockBytes || start % kIovaBlockBytes) return false;
    const auto first = start / kIovaBlockBytes;
    for (unsigned i = 0; i < tables; ++i)
      if (l2[first+i]) return false;
    memory = va;
    base = start;
    pte = l3;
    for (unsigned i = 0; i < tables * iova::kL2Entries; ++i) pte[i] = 0;
    for (unsigned i = 0; i < count; ++i) {
      const uint64_t pa = physical(i * page);
      if (!pa || pa >> 36 || pa % page) return false;
      leaf[i] = pa | iova::kLeafRwCoherent | iova::kDescTable;
      if (i < slots) {
        active[i] = uint16_t(i);
        pte[i] = leaf[i];
      } else {
        const unsigned index = i - slots;
        Ticket &t = tickets[index];
        t.id = uint16_t(i);
        t.freeWord = &freeWords[index / 64];
        t.bit = 1ull << (index % 64);
        *t.freeWord |= t.bit;
      }
    }
    for (unsigned i = 0; i < tables; ++i) l2[first+i] = iova::tableDesc(tablePa + i * page);
    return true;
  }

  // Reconstitute the ring after a radio reset from active IDs, never from
  // the original sequence: previously detached pages may still be in XNU.
  void bind(HttRx &rx, unsigned cookie) const
  {
    const uint32_t off = active[cookie] * page;
    rx.refillVa[cookie] = memory + off;
    rx.refillBus[cookie] = base + off;
  }

  bool stage(HttRx &rx, unsigned cookie, const uint8_t *frame, uint32_t len, uint32_t checksum)
  {
    if (disabled || pending >= kDpRxBudget || cookie >= slots || rx.held[cookie] ||
        len < 14 || len > SM8750_WIFI_NET_FRAME_MAX) return false;
    const unsigned old = active[cookie];
    const uint8_t *va = memory + old * page;
    const uintptr_t offset = uintptr_t(frame) - uintptr_t(va);
    if (rx.refillVa[cookie] != va || rx.refillBus[cookie] != base + old * page ||
        offset < kRxDescBytes || offset > kRxDescBytes + kRxDescL3PadMask || offset + len > kRxBufferBytes ||
        pte[old] != leaf[old]) return false;
    // Only the ladder removes bits. Concurrent final releases only add them.
    for (unsigned i = 0; i < loans / 64; ++i) {
      const uint64_t available = __atomic_load_n(&freeWords[i], __ATOMIC_RELAXED);
      if (!available) continue;
      Ticket &t = tickets[i * 64 + __builtin_ctzll(available)];
      __atomic_fetch_and(t.freeWord, ~t.bit, __ATOMIC_ACQUIRE);
      // A returned page can contain network stack writes. Clear its entire
      // device-visible extent, including any headroom, before remapping.
      __builtin_memset(memory + t.id * page, 0, page);
      __atomic_store_n(pte + t.id, leaf[t.id], __ATOMIC_RELEASE);
      active[cookie] = t.id;
      bind(rx, cookie);
      t.id = uint16_t(old);
      t.frame = frame;
      t.length = len;
      t.checksum = checksum;
      batch[pending++] = &t;
      return true;
    }
    return false;
  }

  template<class Sync, class Input>
  void drain(Sync sync, Input input)
  {
    if (!pending) return;
    for (unsigned i = 0; i < pending; ++i)
      __atomic_store_n(pte + batch[i]->id, 0ull, __ATOMIC_RELEASE);
    const bool isolated = sync();
    // An unconfirmed invalidation permanently quarantines THIS batch. Never
    // release its tickets or attach those pages. Earlier loans stay unmapped.
    if (!isolated) disabled = true;
    for (unsigned i = 0; i < pending; ++i) input(*batch[i], isolated);
    pending = 0;
  }
};
}  // namespace sm8750wifi
