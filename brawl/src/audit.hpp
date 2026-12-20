#pragma once

#include "gcrt/runtime.hpp"

namespace audit {
extern bool active;
extern unsigned skipped, direct, full, partial;
void beginStep();
void endStep(gc_ctx* c, std::uint32_t app, unsigned index, unsigned quota, bool intermediate);
void groundClock(std::uint32_t ground);
void groundPose(std::uint32_t ground);
void endPicture(unsigned recovered, std::uint64_t extraCalls);
} // namespace audit
