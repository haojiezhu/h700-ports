#pragma once
#include <revolution/os/OSAlarm.h>

namespace galaxy::platform {
// Bootstrap after the native clock; shutdown after alarm producers stop, outside
// native interrupt/scheduler scopes. Alarm storage lives until cancel or stop.
// Callbacks run serially with native scheduling disabled and null OSContext.
// They must not block or call GLES; cancel/rearm and user-data APIs are allowed.
void start_native_alarms();
void stop_native_alarms();
class ScopedAlarm {
public:
    ScopedAlarm(OSTime delay, OSAlarmHandler callback);
    ~ScopedAlarm();
    ScopedAlarm(const ScopedAlarm&) = delete;
    ScopedAlarm& operator=(const ScopedAlarm&) = delete;
private:
    OSAlarm alarm_{};
};
} // namespace galaxy::platform
