// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Sm8750HidSensor.h>

SM8750_HID_SENSOR_SERVICE(ErhaiPowerHidService)

namespace erhaipower {
// Current and voltage are the battery's; the power rails that a Mac reports on this page have no reading here.
inline constexpr sm8750_hid::Sensor kBatteryHidSensors[] = {
    {"gas gauge battery", "PackTemperatureCentiC", sm8750_hid::kTemperature, 100},
    {"Battery Current", "NetChargeCurrentUA", sm8750_hid::kCurrent, 1000000},
    {"Battery Voltage", "PackVoltageUV", sm8750_hid::kVoltage, 1000000},
};
}
