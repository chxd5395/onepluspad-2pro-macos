// SPDX-License-Identifier: BSD-2-Clause-Patent
// What a page fault locks: all it maps, and nothing past the 16 KiB page of the process that holds the address. Behind that may be
// another slot of guard objects, and to reach into it kills the process.
#include <assert.h>
#include <stdint.h>

#include "range.h"		// lock_end(vaddr, fault_page_mask), the expression in the kernel

int
main(void)
{
	const uint64_t slot = 0x140004000, user_page = 16384;

	for (uint64_t fault_page = 4096; fault_page <= user_page; fault_page *= 4) {
		for (uint64_t address = slot; address < slot + user_page; address += 1024) {
			const uint64_t vaddr = address & ~(fault_page - 1), end = lock_end(vaddr, fault_page - 1);
			assert(end >= vaddr + fault_page);
			assert(end <= slot + user_page);
		}
	}
	return 0;
}
