#pragma once

#include "platform/native_disc.hpp"

namespace galaxy::platform {

// Bootstrap/shutdown require quiescent callers. The mounted filesystem outlives
// this service and all DVD handles. No game heap is captured by the I/O worker.
void start_native_dvd(DiscFilesystem& filesystem);
void stop_native_dvd();
#ifdef GALAXY_TEST_STAGE
bool native_dvd_idle();
#endif

} // namespace galaxy::platform
