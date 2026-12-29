// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for the panic string kept across the reset (erhai_panic_record.h): the record's layout and CRC, the complemented
// copies and the vote that restores the record from copies a reset decayed, the retention figures the next boot reports, and the
// calls written behind the string.

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "erhai_panic_record.h"

static uint8_t area[ERHAI_PANIC_AREA];

// What a reset leaves of AREA's first N bytes: each 1 bit read as 0 with probability LOSS, each 0 bit read as 1 with GAIN
// (per cent; cells that decay toward 1 are the same with the two swapped).
static void
decay(size_t n, unsigned loss, unsigned gain)
{
	for (size_t i = 0; i < n * 8; i++) {
		const uint8_t bit = (uint8_t)(1u << (i % 8));
		if (area[i / 8] & bit ? (unsigned)(rand() % 100) < loss : (unsigned)(rand() % 100) < gain) {
			area[i / 8] ^= bit;
		}
	}
}

// The boot's clearing: a record of zeros and the canary.
static void
clear(void)
{
	const struct erhai_panic_record zero = {0};
	erhai_panic_record_store(area, &zero);
	for (uint32_t i = 0; i < ERHAI_PANIC_CANARY_BYTES; i++) {
		area[ERHAI_PANIC_CANARY_AT + i] = i < ERHAI_PANIC_CANARY_BYTES / 2 ? 0xff : 0x00;
	}
}

int
main(void)
{
	/* The CRC is zlib's, so a host reader checks a record with zlib.crc32. */
	assert(erhai_panic_crc32((const uint8_t *)"123456789", 9) == 0xcbf43926u);

	const char *text = "erhai-panic-test: a deliberate panic from machdep.erhai_panic_test";
	struct erhai_panic_record rec, got;
	uint32_t undecided = 99;
	erhai_panic_record_fill(&rec, 3, 0xfffffe0012345678ull, 0x10000000ull, text, strlen(text));
	assert(rec.magic == ERHAI_PANIC_MAGIC && rec.len == strlen(text) && !strcmp(rec.text, text));

	/* Odd copies are complemented; intact copies vote the record with nothing undecided. */
	erhai_panic_record_store(area, &rec);
	assert(area[0] == 'P' && area[256] == (uint8_t)~'P');
	assert(erhai_panic_record_vote(area, &got, &undecided) && undecided == 0 && !memcmp(&got, &rec, sizeof(rec)));

	/* A reset that loses 40 % of the 1 bits and sets 1 % of the 0 bits: a plain majority of identical copies would lose most
	 * 1 bits of the magic; the complemented copies restore the record. The same with the cells decaying toward 1. */
	srand(1);
	for (int round = 0; round < 20; round++) {
		erhai_panic_record_store(area, &rec);
		decay(ERHAI_PANIC_COPIES * sizeof(rec), round & 1 ? 1 : 40, round & 1 ? 40 : 1);
		assert(erhai_panic_record_vote(area, &got, &undecided) && !strcmp(got.text, text) && got.cpu == 3 &&
		    got.caller == 0xfffffe0012345678ull && got.caller - got.slide == 0xfffffe0002345678ull);
	}
	/* Even 70 % lost leaves a readable text in most rounds. */
	unsigned intact = 0;
	for (int round = 0; round < 20; round++) {
		erhai_panic_record_store(area, &rec);
		decay(ERHAI_PANIC_COPIES * sizeof(rec), 70, 1);
		intact += erhai_panic_record_vote(area, &got, &undecided);
	}
	assert(intact >= 15);

	/* A bit split evenly is undecided and reads 0; the CRC says the record is damaged, the text still reads. */
	erhai_panic_record_store(area, &rec);
	const size_t at = offsetof(struct erhai_panic_record, text);
	for (unsigned c = 0; c < ERHAI_PANIC_COPIES / 2; c++) {
		area[c * sizeof(rec) + at] ^= 0x20;   /* half the copies now say 'E' for 'e' */
	}
	assert(!erhai_panic_record_vote(area, &got, &undecided) && got.magic == ERHAI_PANIC_MAGIC && undecided == 1 &&
	    got.text[0] == 'E' && !strcmp(got.text + 1, text + 1));

	/* The console copies: complemented alike, a 16-copy vote. */
	uint8_t copies[16 * 16], voted[16];
	for (unsigned c = 0; c < 16; c++) {
		for (unsigned i = 0; i < 16; i++) {
			copies[16 * c + i] = erhai_panic_encode(c, (uint8_t)"UFS stopped\npanic"[i]);
		}
	}
	assert(erhai_panic_vote(copies, 16, 16, 16, voted) == 0 && !memcmp(voted, "UFS stopped\npanic", 16));

	/* The console ring: nothing before the first line, then what was written, and past a full ring its last bytes, oldest first,
	 * also through a reset that loses 40 % of the 1 bits. */
	static uint8_t log[3 * ERHAI_PANIC_CONSOLE_RING], out[ERHAI_PANIC_CONSOLE_RING];
	const struct erhai_panic_record none = {0};
	for (unsigned i = 0; i < sizeof(log); i++) {
		log[i] = (uint8_t)(' ' + rand() % 95);
	}
	for (unsigned c = 0; c < ERHAI_PANIC_CONSOLE_COPIES; c++) {
		memset(area + ERHAI_PANIC_CONSOLE_AT + c * ERHAI_PANIC_CONSOLE_BYTES, erhai_panic_encode(c, 0), ERHAI_PANIC_CONSOLE_BYTES);
	}
	erhai_panic_record_store(area, &none);
	assert(erhai_panic_console_vote(area, out, &undecided) == 0);
	uint32_t total = 0;
	for (uint32_t at = 0, n; at < sizeof(log); at += n) {
		n = (uint32_t)rand() % 300;
		n = at + n < sizeof(log) ? n : (uint32_t)sizeof(log) - at;
		total = erhai_panic_console_put(area, total, log + at, n);
		const uint32_t want = at + n < sizeof(out) ? at + n : (uint32_t)sizeof(out);
		assert(erhai_panic_console_vote(area, out, &undecided) == want && undecided == 0 && !memcmp(out, log + at + n - want, want));
	}
	total = erhai_panic_console_put(area, total, log, 2 * ERHAI_PANIC_CONSOLE_RING + 5);
	assert(erhai_panic_console_vote(area, out, &undecided) == sizeof(out) &&
	    !memcmp(out, log + ERHAI_PANIC_CONSOLE_RING + 5, sizeof(out)));
	decay(ERHAI_PANIC_AREA, 40, 1);
	assert(erhai_panic_console_vote(area, out, &undecided) == sizeof(out));
	unsigned wrong = 0;
	for (unsigned i = 0; i < sizeof(out); i++) {
		wrong += out[i] != log[ERHAI_PANIC_CONSOLE_RING + 5 + i];
	}
	assert(wrong < sizeof(out) / 20);

	/* The layout: records, canary, console copies, inside Linux's ramoops zone 1 past its header. */
	assert(ERHAI_PANIC_CANARY_AT == ERHAI_PANIC_COPIES * sizeof(struct erhai_panic_record));
	assert(ERHAI_PANIC_CONSOLE_AT == ERHAI_PANIC_CANARY_AT + ERHAI_PANIC_CANARY_BYTES && ERHAI_PANIC_AREA == 0x1f800);

	/* The boot's clearing reads as no record; across a reset that kept everything the figures are exact, and a record written
	 * shows as 1 bits in the plain copies. */
	memset(area, 0xa5, sizeof(area));
	clear();
	assert(!erhai_panic_record_vote(area, &got, &undecided) && got.magic != ERHAI_PANIC_MAGIC && undecided == 0);
	struct erhai_panic_retention kept;
	erhai_panic_retention(area, &kept);
	assert(kept.ones_kept == kept.ones && kept.ones == 8192 && kept.zeros_set == 0 && kept.plain_ones == 0 &&
	    kept.complement_ones == kept.copy_bits && kept.copy_bits == 65536);
	decay(ERHAI_PANIC_AREA, 30, 1);
	erhai_panic_retention(area, &kept);
	assert(kept.ones_kept > 8192 * 60 / 100 && kept.ones_kept < 8192 * 80 / 100 && kept.zeros_set < 8192 * 3 / 100);
	assert(kept.plain_ones < 65536 * 3 / 100);
	erhai_panic_record_store(area, &rec);
	erhai_panic_retention(area, &kept);
	assert(kept.plain_ones > 1000);

	/* The calls behind the string: those above the panic's caller, or all of them when it is not among them. */
	const uintptr_t slide = 0x10000000;
	uintptr_t pcs[40];
	for (unsigned i = 0; i < 40; i++) {
		pcs[i] = 0xfffffff00a000000u + slide + i * 0x100u;
	}
	char line[ERHAI_PANIC_TEXT] = "lock owner mismatch";
	size_t len = erhai_panic_trace(line, 19, pcs, 5, pcs[2], slide);
	erhai_panic_record_fill(&rec, 0, pcs[2], slide, line, len);
	assert(!strcmp(rec.text, "lock owner mismatch <- 0a000300 0a000400"));
	len = erhai_panic_trace(line, 19, pcs, 2, 0, slide);
	assert(len == 40 && !memcmp(line + 19, " <- 0a000000 0a000100", 21));
	assert(erhai_panic_trace(line, 19, pcs, 3, pcs[2], slide) == 19 && erhai_panic_trace(line, 19, pcs, 0, pcs[2], slide) == 19);
	/* As many as fit; a long string is cut for eight of them. */
	len = erhai_panic_trace(line, 19, pcs, 40, pcs[2], slide);
	assert(len == 19 + 3 + 22 * 9 && !memcmp(line + len - 9, " 0a001800", 9));
	memset(line, 'x', sizeof(line));
	len = erhai_panic_trace(line, ERHAI_PANIC_TEXT - 1, pcs, 40, pcs[2], slide);
	assert(len == ERHAI_PANIC_TEXT - 1 && line[147] == 'x' && !memcmp(line + 148, " <- 0a000300", 12) &&
	    !memcmp(line + len - 9, " 0a000a00", 9));

	/* A text too long is cut and terminated. */
	char longtext[400];
	memset(longtext, 'x', sizeof(longtext));
	erhai_panic_record_fill(&rec, 0, 0, 0, longtext, sizeof(longtext));
	assert(rec.len == ERHAI_PANIC_TEXT - 1 && rec.text[ERHAI_PANIC_TEXT - 1] == 0);
	return 0;
}
