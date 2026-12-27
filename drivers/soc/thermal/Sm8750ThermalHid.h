// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Sm8750HidSensor.h>

SM8750_HID_SENSOR_SERVICE(Sm8750ThermalHidService)

namespace sm8750thermal {
inline constexpr sm8750_hid::Sensor kThermalHidSensors[] = {
    {"eACC MTR Temp Sensor0", "cpu0-temp-deci-c", sm8750_hid::kTemperature, 10},
    {"pACC MTR Temp Sensor0", "cpu1-temp-deci-c", sm8750_hid::kTemperature, 10},
    {"GPU MTR Temp Sensor0", "gpu-temp-deci-c", sm8750_hid::kTemperature, 10},
};
}
