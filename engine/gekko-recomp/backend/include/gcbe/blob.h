/* Translated-code image written by the AArch64 backend and mapped by the loader.
   Little-endian, all offsets from the start of the file. */
#ifndef GCBE_BLOB_H
#define GCBE_BLOB_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define GCBE_MAGIC 0x45424347u /* "GCBE" */
#define GCBE_VERSION 7u
/* Bumped whenever generated code changes; images from another translator are retranslated. */
#define GCBE_TRANSLATOR 1060u

/* DISCOVERED: functions found in the DOL rather than taken from a symbol list.
   ZERO_MEM: guest address equals host address (gc_mem == nullptr). */
enum { GCBE_FLAG_VIRTUAL_TIME = 1u, GCBE_FLAG_DISCOVERED = 2u, GCBE_FLAG_ZERO_MEM = 4u, GCBE_FLAG_COUNT_CALLS = 8u };

typedef struct gcbe_header {
    uint32_t magic, version, flags, translator;
    uint64_t dol_hash;          /* FNV-1a of the DOL, the runtime's gc_dol_hash */
    uint8_t dol_sha1[20];
    uint32_t function_count, import_count, reloc_count, code_size;
    uint32_t functions_offset, imports_offset, relocs_offset, code_offset;
    uint32_t file_size, module_wrap_count, reserved;
    uint64_t content_hash;      /* gcbe_image_hash of the whole file */
} gcbe_header;

/* After the code, in the main image only. Resolved at REL link time. */
typedef struct gcbe_module_wrap {
    uint32_t id, offset;
    char name[64];
} gcbe_module_wrap;

enum {
    GCBE_REGISTER_HELPER = 1u, /* verified EABI save/restore sequence */
    GCBE_SAVE_CONTEXT = 2u,    /* returns twice */
    GCBE_KEEP_FRAME = 4u,      /* caller's saved LR is observable */
    GCBE_READS_LR = 8u,        /* preserve incoming LR on a tail call */
    GCBE_LINKABLE = 16u        /* ordinary translated EABI entry */
};

/* At functions_offset: function_count ranges, then function_count ABI records in
   the same order. Keep the range stride and external entry used by offline tools. */
typedef struct gcbe_function {
    uint32_t start, end, code_offset, code_size; /* offset relative to the code section */
} gcbe_function;

typedef struct gcbe_abi {
    uint16_t flags, r1_offset; /* bytes from external entry to r1-only body, or zero */
} gcbe_abi;

/* In-memory index retained by the loader. */
typedef struct gcbe_export {
    uint32_t start, code_size;
    gcbe_abi abi;
} gcbe_export;

/* Writes a 64-bit pointer at code + offset. import is a runtime symbol index or
   GCBE_RELOC_DOL | (guest address >> 2), with GCBE_RELOC_R1 for an internal entry.
   A module never contains the host address or an index into a mutable REL table. */
#define GCBE_RELOC_DOL 0x80000000u
#define GCBE_RELOC_R1  0x40000000u
typedef struct gcbe_reloc {
    uint32_t offset, import;
} gcbe_reloc;

/* Imports: import_count NUL-terminated symbol names, concatenated. */

/* Finds a damaged file: a power cut or a bad card can leave one of the right size. */
static inline uint64_t gcbe_content_hash(const void* data, size_t size) {
    const uint8_t* p = (const uint8_t*)data;
    uint64_t h = 0x9E3779B97F4A7C15ull ^ size, w;
    for (; size; size -= w, p += w) {
        uint64_t v = 0;
        w = size < 8 ? size : 8;
        memcpy(&v, p, (size_t)w);
        h = (h ^ v) * 0xD6E8FEB86659FD93ull;
        h ^= h >> 32;
    }
    return h;
}

/* The header counts too, with content_hash as zero. */
static inline uint64_t gcbe_image_hash(const void* image, size_t size) {
    gcbe_header h;
    memcpy(&h, image, sizeof h);
    h.content_hash = 0;
    return gcbe_content_hash(&h, sizeof h) * 3 + gcbe_content_hash((const uint8_t*)image + sizeof h, size - sizeof h);
}

#endif
