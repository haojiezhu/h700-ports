#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
struct RFLiCharInfo;
struct RFLiLoader;
void galaxy_rfl_release_source(const void*);
void galaxy_rfl_release_sources(void);
void galaxy_rfl_register_model(void*, unsigned resolution, unsigned expressions);
void galaxy_rfl_register_texture_resource(void*, size_t);
void galaxy_rfl_decode_char(const void*, struct RFLiCharInfo*, int hidden);
void galaxy_rfl_encode_char(const struct RFLiCharInfo*, void*, int hidden);
int galaxy_rfl_resource_header(struct RFLiLoader*);
uint32_t galaxy_rfl_resource_length(const struct RFLiLoader*, unsigned, unsigned);
void* galaxy_rfl_resource_file(const struct RFLiLoader*, unsigned, unsigned, void*);
#ifdef __cplusplus
}
#endif
