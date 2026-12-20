#ifndef PETARI_NATIVE_TEXT_H
#define PETARI_NATIVE_TEXT_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
using PetariChar16 = char16_t;
static_assert(sizeof(PetariChar16) == 2 && alignof(PetariChar16) == 2);
extern "C" {
#else
typedef uint16_t PetariChar16;
_Static_assert(sizeof(PetariChar16) == 2 && _Alignof(PetariChar16) == 2, "Petari text uses 16-bit units");
#endif

size_t petari_text_length(const PetariChar16* text);
PetariChar16* petari_text_copy(PetariChar16* destination, const PetariChar16* source);
PetariChar16* petari_text_copy_n(PetariChar16* destination, const PetariChar16* source, size_t count);
int petari_text_compare(const PetariChar16* left, const PetariChar16* right);
const PetariChar16* petari_text_find(const PetariChar16* text, PetariChar16 value);
PetariChar16* petari_text_copy_units(PetariChar16* destination, const PetariChar16* source, size_t count);
const PetariChar16* petari_text_find_unit(const PetariChar16* source, PetariChar16 value, size_t count);

enum PetariTextFormatError {
    PETARI_TEXT_TRUNCATED = -1,
    PETARI_TEXT_UNSUPPORTED_FORMAT = -2,
    PETARI_TEXT_INVALID_ARGUMENT = -3
};

// Capacities and successful results count 16-bit units; capacities include the terminator.
int petari_text_format(PetariChar16* destination, size_t capacity, const PetariChar16* format, ...);
int petari_text_vformat(PetariChar16* destination, size_t capacity, const PetariChar16* format, va_list arguments);

// Game call sites use these when a failure would otherwise become a buffer offset.
int petari_text_format_checked(PetariChar16* destination, size_t capacity, const PetariChar16* format, ...);
int petari_text_vformat_checked(PetariChar16* destination, size_t capacity, const PetariChar16* format, va_list arguments);

#ifdef __cplusplus
}
#endif
#endif
