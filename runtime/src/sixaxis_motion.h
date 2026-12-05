#pragma once

#include <cstdint>

namespace nx {

void sixaxis_motion_sensor_event(bool gyro, float x, float y, float z, int64_t timestamp_ns, int rotation);

}  // namespace nx
