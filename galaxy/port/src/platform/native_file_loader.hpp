#pragma once
#include "platform/native_threads.hpp"
#include <revolution/os.h>

namespace galaxy::platform {
class LoaderLock {
  public:
    explicit LoaderLock(OSMutex& mutex) : mutex_(mutex) { OSLockMutex(&mutex_); }
    ~LoaderLock() {
        CancellationDeferral defer;
        OSUnlockMutex(&mutex_);
    }
    LoaderLock(const LoaderLock&) = delete;

  private:
    OSMutex& mutex_;
};
class LoaderCompletionGuard {
  public:
    LoaderCompletionGuard() : previous_(OSDisableInterrupts()) {}
    ~LoaderCompletionGuard() { OSRestoreInterrupts(previous_); }
    LoaderCompletionGuard(const LoaderCompletionGuard&) = delete;

  private:
    BOOL previous_;
};
} // namespace galaxy::platform
