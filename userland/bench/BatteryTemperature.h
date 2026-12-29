// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef ERHAI_BATTERY_TEMPERATURE_H
#define ERHAI_BATTERY_TEMPERATURE_H

#include <stdint.h>

// PowerSource.cpp publishes AppleSmartBattery.Temperature in signed 32-bit hundredths of a degree Celsius.
static inline int64_t erhaiBatteryMilliC(int64_t raw) {
    return (int64_t)(int32_t)raw * 10;
}

#endif
