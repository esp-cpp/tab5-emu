// The firmware's frame-time statistics (components/statistics), for JK's
// emulator-SDK core build: the firmware times its frames itself, so the
// glue's status line reports none
#pragma once
#include <cstdint>

inline float get_frame_time_avg() { return 0.0f; }
inline float get_frame_time_max() { return 0.0f; }
inline void reset_frame_time() {}
