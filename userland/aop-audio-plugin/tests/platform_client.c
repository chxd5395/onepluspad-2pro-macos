// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PlatformClient.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SELF = 90, CORESPEECHD = 100, APP = 200, GONE = 300 };
static const uint32_t valid = 0x1, adhoc = 0x2;

// As XNU's: 0 is the calling process, which is Apple's driver service here.
int csops(pid_t pid, unsigned int ops, void *useraddr, size_t usersize) {
    uint32_t status = valid;
    if (ops != 0 || usersize != sizeof status || pid == GONE) return -1;
    if (pid == APP) status |= adhoc;
    if (pid == 0 || pid == SELF || pid == CORESPEECHD) status |= 0x04000000;
    memcpy(useraddr, &status, sizeof status);
    return 0;
}

static int failures;
static void expect(const char *what, pid_t pid, bool want) {
    if (erhai_aop_platform_client(pid) == want) return;
    printf("FAIL %s: expected %s\n", what, want ? "accepted" : "refused");
    failures++;
}

int main(void) {
    expect("corespeechd", CORESPEECHD, true);
    expect("an app", APP, false);
    expect("a process that is gone", GONE, false);
    expect("no client", 0, false);
    expect("a negative process ID", -1, false);
    if (failures) return EXIT_FAILURE;
    printf("aop platform client: ok\n");
    return 0;
}
