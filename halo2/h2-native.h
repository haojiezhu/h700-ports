#pragma once
typedef unsigned int u32;
typedef unsigned long long u64;
typedef float lanes __attribute__((vector_size(16)));
typedef union { float f; u32 u; } bits;
u64 h2_time(void);
int h2_nearest(float value);
int h2_product(float x, float y);
int h2_trunc(float value);
float h2_rsqrt(float v);
float h2_rcp(float v);
lanes h2_rsqrtss(lanes v);
int h2_bsf(u32 x);
int h2_bsr(u32 x);
void h2_mask_faults(void);
void h2_clear_flags(void);
