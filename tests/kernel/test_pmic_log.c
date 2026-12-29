// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for the PMIC's reset log (erhai_pmic_log.h): the ring as a tablet kept it, resets of every kind, bad headers.
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static int
scnprintf(char *buf, size_t len, const char *format, ...)
{
	va_list ap;
	va_start(ap, format);
	const int n = vsnprintf(buf, len, format, ap);
	va_end(ap);
	return n < 0 ? 0 : (size_t)n < len ? n : len ? (int)len - 1 : 0;
}

#include "erhai_pmic_log.h"

static struct erhai_pmic_log pmic;
static unsigned at;   // the push position

static void
push(unsigned event, unsigned data)
{
	const uint8_t record[4] = {4, (uint8_t)event, (uint8_t)(data >> 8), (uint8_t)data};
	for (unsigned i = 0; i < 4; i++, at = (at + 1) % (2 * ERHAI_PMIC_LOG_RING)) {
		pmic.bytes[at / ERHAI_PMIC_LOG_RING][ERHAI_PMIC_LOG_HEAD + at % ERHAI_PMIC_LOG_RING] = record[i];
	}
	pmic.bytes[0][0] = 1;
	pmic.bytes[0][1] = (uint8_t)(0x4b + at % ERHAI_PMIC_LOG_RING);
	pmic.bytes[0][2] = (uint8_t)(at / ERHAI_PMIC_LOG_RING);
}

// A start as the tablet logs it.
static void
start(void)
{
	push(0x03, 0x0078);
	push(0x05, 0x03eb);
	push(0x01, 0x0085);
	push(0x0d, 0);
	push(0x0f, 0x70b2);
	push(0x08, 0);
	push(0x0e, 0);
}

static const char *
text(size_t len)
{
	static char buf[512];
	memset(buf, 'x', sizeof(buf));
	const size_t n = erhai_pmic_log_format(&pmic, buf, len);
	assert(n < len && strlen(buf) == n);
	return buf;
}

int
main(void)
{
	assert(!strcmp(text(512), "the PMIC's log does not read"));   // never read: all 0

	start();
	assert(!strcmp(text(512), "the PMIC's resets, newest first: none"));

	push(0x06, 0x0084);
	push(0x07, 0x0007);
	start();
	assert(!strcmp(text(512), "the PMIC's resets, newest first: software or a watchdog (06:0084 07:0007)"));

	push(0x06, 0x0084);           // the supply falls during a reset: the fault says more than the trigger
	push(0x09, 0x0040);
	push(0x07, 0x0004);
	start();
	push(0x06, 0x41d0);           // PMIC 4's over-current
	push(0x07, 0x0007);
	start();
	assert(!strcmp(text(512), "the PMIC's resets, newest first: a PMIC fault (06:41d0 07:0007); "
	    "a drop of the supply voltage (06:0084 09:0040 07:0004); software or a watchdog (06:0084 07:0007)"));

	// Round the ring many times: three are listed, whole, wherever the position is.
	for (unsigned i = 0; i < 200; i++) {
		push(0x06, 0x0080);
		push(0x07, 0x0007);
		start();
		push(0x0c, 0x0080);
		start();
		push(0x01, 0x0640);
		start();
		start();
		assert(!strcmp(text(512), "the PMIC's resets, newest first: no reset logged; a drop of the supply voltage (01:0640); "
		    "the keys held down (0c:0080)"));
	}
	push(0x12, 0x8000);           // PMIC 3, stage 3 over-temperature
	start();
	push(0x09, 0x4800);           // FAULT_N and RESTART_PON alone are no fault
	start();
	assert(strstr(text(512), "first: no reset logged; overheating (12:8000); no reset logged"));
	for (size_t len = 1; len < 200; len++) {
		(void)text(len);
	}

	pmic.bytes[0][1] = 0x4a;      // before the ring
	assert(strstr(text(512), "does not read"));
	pmic.bytes[0][1] = 0x4b;
	pmic.bytes[0][0] = 2;         // three blocks
	assert(strstr(text(512), "does not read"));
	puts("pmic log: ok");
	return 0;
}
