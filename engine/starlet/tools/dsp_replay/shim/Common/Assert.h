#pragma once
#include <cstdio>
#include <cstdlib>
#define ASSERT_MSG(cat, cond, ...) do { if (!(cond)) { std::fprintf(stderr, "dsp_replay: assertion %s\n", #cond); std::abort(); } } while (0)
#define ASSERT(cond) ASSERT_MSG(_, cond)
#define DEBUG_ASSERT_MSG(cat, cond, ...) do { } while (0)
#define DEBUG_ASSERT(cond) do { } while (0)
