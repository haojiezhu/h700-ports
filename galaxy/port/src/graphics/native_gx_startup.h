#pragma once

#include <revolution/gx/GXFifo.h>

#ifdef __cplusplus
extern "C" {
#endif

GXFifoObj* galaxy_gx_startup_fifo(void* base, u32 size);
int galaxy_gx_startup_source(const void* source, u32 bytes);

#ifdef __cplusplus
}
#endif
