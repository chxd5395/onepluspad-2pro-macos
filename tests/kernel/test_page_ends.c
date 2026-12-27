// SPDX-License-Identifier: BSD-2-Clause-Patent
// Programs have pages of 16 KiB and the kernel pages of 4 KiB. What the kernel does where the larger page ends: an object it
// shares, a file, and memory it takes out of a program.
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PAGE_SIZE 4096
#define PAGE_MASK 4095
#define PAGE_MAX_MASK 16383
#define round_page_64(x) (((uint64_t)(x) + PAGE_MASK) & ~(uint64_t)PAGE_MASK)
#define vm_map_trunc_page(x, mask) ((uint64_t)(x) & ~(uint64_t)(mask))
#define vm_map_round_page(x, mask) (((uint64_t)(x) + (mask)) & ~(uint64_t)(mask))

typedef uint64_t vm_object_offset_t, vm_object_size_t, vm_map_offset_t, vm_map_size_t;
typedef struct { int shift; } *vm_map_t;
#define VM_MAP_PAGE_SHIFT(map) ((map)->shift)
#define VM_MAP_PAGE_SIZE(map) (1ull << (map)->shift)
#define VM_MAP_PAGE_MASK(map) (VM_MAP_PAGE_SIZE(map) - 1)

typedef struct { uint64_t vo_size; int locked; } *vm_object_t;
static void vm_object_lock(vm_object_t o) { assert(!o->locked++); }
static void vm_object_unlock(vm_object_t o) { assert(o->locked--); }
static void vm_object_set_size(vm_object_t o, uint64_t outer, uint64_t inner) { assert(o->locked && inner <= outer); o->vo_size = round_page_64(outer); }

// The copy is one run of memory, from the start of the first page to the end of the last.
typedef struct { struct { uint16_t page_shift; } cpy_hdr; uint64_t offset, size, start, end; } *vm_map_copy_t;
#define VM_MAP_COPY_PAGE_MASK(copy) ((1ull << (copy)->cpy_hdr.page_shift) - 1)
static void
vm_map_copy_trim(vm_map_copy_t copy, uint16_t shift, uint64_t from, uint64_t to)
{
	const uint64_t mask = (1ull << shift) - 1;
	from += copy->start;
	to += copy->start;
	assert(!(from & mask) && !(to & mask) && from < to && to <= copy->end && (from == copy->start || to == copy->end));
	copy->size -= to - from;
	if (from == copy->start) {
		copy->start = to;
	} else {
		copy->end = from;
	}
}

// One page of a file's cache.
struct vnode { uint64_t size, grows_to; bool present, valid, busy; int zeroed, committed, aborted; };
typedef struct vnode *upl_t;
typedef struct vnode upl_page_info_t;
enum { UPL_UBC_PAGEIN = 1, UPL_RET_ONLY_ABSENT = 2, VM_KERN_MEMORY_FILE = 3, PAGER_ABSENT = 7, UPL_ABORT_FREE_ON_EMPTY = 1,
	   UPL_COMMIT_CLEAR_DIRTY = 1, UPL_COMMIT_FREE_ON_EMPTY = 2 };
static uint64_t ubc_getsize(struct vnode *vp) { return vp->size; }
static void
ubc_create_upl_kernel(struct vnode *vp, uint64_t offset, int size, upl_t *upl, upl_page_info_t **pl, int flags, int tag)
{
	assert(!(offset & PAGE_MASK) && size == PAGE_SIZE && flags == (UPL_UBC_PAGEIN | UPL_RET_ONLY_ABSENT) && tag == VM_KERN_MEMORY_FILE);
	vp->busy = true;
	vp->size = vp->grows_to ? vp->grows_to : vp->size;
	*pl = *upl = vp;
}
static void ubc_upl_range_needed(upl_t upl, int page, int count) { assert(upl->busy && page == 0 && count == 1); }
static bool upl_page_present(upl_page_info_t *pl, int page) { return pl[page].present; }
static bool upl_valid_page(upl_page_info_t *pl, int page) { return pl[page].valid; }
static void cluster_zero(upl_t upl, int offset, int size, void *bp) { assert(upl->busy && !offset && size == PAGE_SIZE && !bp); upl->zeroed++; }
static void ubc_upl_commit_range(upl_t upl, int offset, int size, int flags) { assert(!offset && size == PAGE_SIZE && flags == 3); upl->busy = false; upl->committed++; }
static void
ubc_upl_abort_range(upl_t upl, int offset, int size, int flags)
{
	assert(!offset && size == PAGE_SIZE && flags == UPL_ABORT_FREE_ON_EMPTY);
	upl->busy = false;
	upl->aborted++;
}

#include "ends.h"		// the kernel's three functions

static void
objects(void)
{
	__typeof__(*(vm_map_t)0) program = {14}, kernel = {12};
	for (uint64_t size = PAGE_SIZE; size <= 10 * PAGE_SIZE; size += PAGE_SIZE) {
		__typeof__(*(vm_object_t)0) object = {size, 0};
		vm_map_enter_fill_last_page(&program, &object, vm_map_round_page(size, PAGE_MAX_MASK));
		assert(object.vo_size == vm_map_round_page(size, PAGE_MAX_MASK) && !object.locked);
		// a mapping of whole pages past the object is not its last page
		vm_map_enter_fill_last_page(&program, &object, object.vo_size + PAGE_MAX_MASK + 1);
		vm_map_enter_fill_last_page(&kernel, &object, object.vo_size + PAGE_SIZE);
		assert(object.vo_size == vm_map_round_page(size, PAGE_MAX_MASK) && !object.locked);
	}
}

static void
files(void)
{
	for (uint64_t size = 0; size <= 9 * PAGE_SIZE; size += 1024) {
		for (uint64_t offset = 0; offset < 16 * PAGE_SIZE; offset += PAGE_SIZE) {
			const bool after = offset >= size && offset / (PAGE_MAX_MASK + 1) * (PAGE_MAX_MASK + 1) < size;
			int error = 0;
			struct vnode page = {.size = size, .present = true};
			assert(vnode_pagein_after_end(&page, offset, &error) == after && !error);
			assert(page.zeroed == after && page.committed == after && !page.aborted && !page.busy);
			if (!after) {
				continue;
			}
			struct vnode there = {.size = size, .present = true, .valid = true};
			assert(vnode_pagein_after_end(&there, offset, &error) && !there.zeroed && there.aborted == 1 && !error);
			struct vnode grown = {.size = size, .grows_to = offset + 1, .present = true};
			assert(vnode_pagein_after_end(&grown, offset, &error) && !grown.zeroed && grown.aborted == 1 && !grown.busy && !error);
		}
	}
}

static void
copies(void)
{
	__typeof__(*(vm_map_t)0) kernel = {12};
	for (uint64_t offset = 0; offset < 2 * (PAGE_MAX_MASK + 1); offset += 1024) {
		for (uint64_t size = 1; size < 3 * (PAGE_MAX_MASK + 1); size += 1023) {
			__typeof__(*(vm_map_copy_t)0) copy = {{14}, offset, size, vm_map_trunc_page(offset, PAGE_MAX_MASK), vm_map_round_page(offset + size, PAGE_MAX_MASK)};
			vm_map_copy_trim_to_target(&copy, &kernel);
			assert(copy.start == vm_map_trunc_page(offset, PAGE_MASK) && copy.end == vm_map_round_page(offset + size, PAGE_MASK));
			assert(copy.size == size && copy.offset == offset && copy.cpy_hdr.page_shift == 12);
		}
	}
}

int
main(void)
{
	objects();
	files();
	copies();
	return 0;
}
