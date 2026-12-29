// SPDX-License-Identifier: BSD-2-Clause-Patent
// The HAL passes every process's requests on to a plug-in, and says of the client only its process ID.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

// XNU bsd/sys/codesign.h and osfmk/kern/cs_blobs.h, which the SDK does not have; libSystem exports the call.
int csops(pid_t pid, unsigned int ops, void *useraddr, size_t usersize);
enum { ERHAI_CS_OPS_STATUS = 0, ERHAI_CS_PLATFORM_BINARY = 0x04000000 };

// The HAL gives 0 when it knows no client, and csops() takes 0 for the calling process.
static inline bool erhai_aop_platform_client(pid_t pid) {
    uint32_t status = 0;
    return pid > 0 && csops(pid, ERHAI_CS_OPS_STATUS, &status, sizeof status) == 0 && (status & ERHAI_CS_PLATFORM_BINARY);
}
