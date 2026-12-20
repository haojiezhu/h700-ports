// Dolphin's logging, compiled out for the replayer.
#pragma once
#define DSP_SHIM_LOG(...) do { } while (0)
#define ERROR_LOG_FMT(...) DSP_SHIM_LOG()
#define WARN_LOG_FMT(...) DSP_SHIM_LOG()
#define NOTICE_LOG_FMT(...) DSP_SHIM_LOG()
#define INFO_LOG_FMT(...) DSP_SHIM_LOG()
#define DEBUG_LOG_FMT(...) DSP_SHIM_LOG()
#define GENERIC_LOG_FMT(...) DSP_SHIM_LOG()
// Dolphin's Log.h brings these in for its users.
#include "Common/Assert.h"
#include "Common/MathUtil.h"
