#include "compat/native_text.h"

#include <climits>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

size_t petari_text_length(const PetariChar16* text) {
    const PetariChar16* end = text;
    while (*end) ++end;
    return static_cast<size_t>(end - text);
}

PetariChar16* petari_text_copy(PetariChar16* destination, const PetariChar16* source) {
    PetariChar16* result = destination;
    while ((*destination++ = *source++)) {}
    return result;
}

PetariChar16* petari_text_copy_n(PetariChar16* destination, const PetariChar16* source, size_t count) {
    PetariChar16* result = destination;
    while (count && *source) {
        *destination++ = *source++;
        --count;
    }
    while (count--) *destination++ = 0;
    return result;
}

int petari_text_compare(const PetariChar16* left, const PetariChar16* right) {
    while (*left == *right) {
        if (!*left) return 0;
        ++left;
        ++right;
    }
    return static_cast<int>(*left) - static_cast<int>(*right);
}

const PetariChar16* petari_text_find(const PetariChar16* text, PetariChar16 value) {
    while (*text && *text != value) ++text;
    return *text == value ? text : nullptr;
}

PetariChar16* petari_text_copy_units(PetariChar16* destination, const PetariChar16* source, size_t count) {
    if (count) std::memcpy(destination, source, count * sizeof(PetariChar16));
    return destination;
}

const PetariChar16* petari_text_find_unit(const PetariChar16* source, PetariChar16 value, size_t count) {
    for (size_t i = 0; i < count; ++i) if (source[i] == value) return source + i;
    return nullptr;
}

namespace {
constexpr int field_limit = 509;
enum class Length { normal, character, short_integer, long_integer, long_long, intmax, size, difference };
struct Format {
    bool left = false;
    bool zero = false;
    bool alternate = false;
    bool precision_set = false;
    PetariChar16 sign = 0;
    int width = 0;
    int precision = 0;
    Length length = Length::normal;
    PetariChar16 conversion = 0;
};

bool digit(PetariChar16 c) { return c >= u'0' && c <= u'9'; }

bool number(const PetariChar16*& text, int& value) {
    while (digit(*text)) {
        value = value * 10 + (*text++ - u'0');
        if (value > field_limit) return false;
    }
    return true;
}

bool parse(const PetariChar16*& text, va_list& arguments, Format& f) {
    for (;;) {
        switch (*text) {
        case u'-': f.left = true; break;
        case u'+': f.sign = u'+'; break;
        case u' ': f.sign = u' '; break;
        case u'#': f.alternate = true; break;
        case u'0': f.zero = true; break;
        default: goto width;
        }
        ++text;
    }
width:
    if (*text == u'*') {
        ++text;
        f.width = va_arg(arguments, int);
        if (f.width < 0) {
            if (f.width == INT_MIN) return false;
            f.width = -f.width;
            f.left = true;
        }
    } else if (!number(text, f.width)) return false;
    if (f.width > field_limit) return false;
    if (*text == u'.') {
        ++text;
        f.precision_set = true;
        if (*text == u'*') {
            ++text;
            f.precision = va_arg(arguments, int);
            if (f.precision < 0) f.precision_set = false;
        } else if (!number(text, f.precision)) return false;
        if (f.precision_set && f.precision > field_limit) return false;
    }
    switch (*text) {
    case u'h':
        f.length = Length::short_integer;
        if (*++text == u'h') { f.length = Length::character; ++text; }
        break;
    case u'l':
        f.length = Length::long_integer;
        if (*++text == u'l') { f.length = Length::long_long; ++text; }
        break;
    case u'j': f.length = Length::intmax; ++text; break;
    case u'z': f.length = Length::size; ++text; break;
    case u't': f.length = Length::difference; ++text; break;
    default: break;
    }
    f.conversion = *text;
    if (!*text) return false;
    ++text;
    if (f.left) f.zero = false;
    return true;
}

struct Writer {
    PetariChar16* destination;
    size_t capacity;
    size_t count = 0;
    void put(PetariChar16 value) {
        if (capacity && count < capacity - 1) destination[count] = value;
        if (count <= static_cast<size_t>(INT_MAX)) ++count;
    }
    void repeat(PetariChar16 value, size_t length) { while (length--) put(value); }
    void finish() {
        if (capacity) destination[count < capacity ? count : capacity - 1] = 0;
    }
};

intmax_t signed_argument(va_list& args, Length length) {
    switch (length) {
    case Length::character: return static_cast<signed char>(va_arg(args, int));
    case Length::short_integer: return static_cast<short>(va_arg(args, int));
    case Length::long_integer: return va_arg(args, long);
    case Length::long_long: return va_arg(args, long long);
    case Length::intmax: return va_arg(args, intmax_t);
    case Length::size: return va_arg(args, std::make_signed_t<size_t>);
    case Length::difference: return va_arg(args, ptrdiff_t);
    default: return va_arg(args, int);
    }
}

uintmax_t unsigned_argument(va_list& args, Length length) {
    switch (length) {
    case Length::character: return static_cast<unsigned char>(va_arg(args, unsigned int));
    case Length::short_integer: return static_cast<unsigned short>(va_arg(args, unsigned int));
    case Length::long_integer: return va_arg(args, unsigned long);
    case Length::long_long: return va_arg(args, unsigned long long);
    case Length::intmax: return va_arg(args, uintmax_t);
    case Length::size: return va_arg(args, size_t);
    case Length::difference: return va_arg(args, std::make_unsigned_t<ptrdiff_t>);
    default: return va_arg(args, unsigned int);
    }
}

void integer(Writer& writer, Format f, va_list& args) {
    if (f.precision_set) f.zero = false;
    const bool is_signed = f.conversion == u'd' || f.conversion == u'i';
    uintmax_t magnitude;
    bool negative = false;
    if (is_signed) {
        const intmax_t value = signed_argument(args, f.length);
        negative = value < 0;
        magnitude = negative ? uintmax_t{0} - static_cast<uintmax_t>(value) : static_cast<uintmax_t>(value);
    } else {
        magnitude = unsigned_argument(args, f.length);
        f.sign = 0;
    }
    const unsigned base = f.conversion == u'o' ? 8 : (f.conversion == u'x' || f.conversion == u'X' ? 16 : 10);
    PetariChar16 buffer[sizeof(uintmax_t) * CHAR_BIT];
    PetariChar16* end = buffer + sizeof(buffer) / sizeof(*buffer);
    PetariChar16* start = end;
    const bool suppressed = !magnitude && f.precision_set && !f.precision && !(base == 8 && f.alternate);
    if (!suppressed) {
        do {
            const unsigned value = magnitude % base;
            *--start = static_cast<PetariChar16>(value < 10 ? u'0' + value : (f.conversion == u'X' ? u'A' : u'a') + value - 10);
            magnitude /= base;
        } while (magnitude);
        if (base == 8 && f.alternate && *start != u'0') *--start = u'0';
    }
    const size_t digits = static_cast<size_t>(end - start);
    const PetariChar16 sign = suppressed ? 0 : (negative ? u'-' : f.sign);
    const bool hex_prefix = !suppressed && base == 16 && f.alternate;
    const size_t prefix = (sign ? 1 : 0) + (hex_prefix ? 2 : 0);
    size_t zeroes = f.precision_set && f.precision > static_cast<int>(digits) ? f.precision - digits : 0;
    if (f.zero && f.width > static_cast<int>(digits + prefix)) zeroes = f.width - digits - prefix;
    const size_t content = prefix + zeroes + digits;
    const size_t spaces = f.width > static_cast<int>(content) ? f.width - content : 0;
    if (!f.left) writer.repeat(u' ', spaces);
    if (sign) writer.put(sign);
    if (hex_prefix) { writer.put(u'0'); writer.put(f.conversion); }
    writer.repeat(u'0', zeroes);
    while (start != end) writer.put(*start++);
    if (f.left) writer.repeat(u' ', spaces);
}

int format_impl(Writer& writer, const PetariChar16* format, va_list& arguments) {
    while (*format) {
        if (*format != u'%') { writer.put(*format++); continue; }
        ++format;
        if (*format == u'%') { writer.put(*format++); continue; }
        Format f;
        if (!parse(format, arguments, f)) return PETARI_TEXT_UNSUPPORTED_FORMAT;
        switch (f.conversion) {
        case u'd': case u'i': case u'o': case u'u': case u'x': case u'X':
            integer(writer, f, arguments);
            break;
        case u's': case u'c': {
            if ((f.length != Length::normal && f.length != Length::long_integer) || f.alternate ||
                (f.conversion == u'c' && f.precision_set)) return PETARI_TEXT_UNSUPPORTED_FORMAT;
            const PetariChar16* wide = nullptr;
            const unsigned char* narrow = nullptr;
            PetariChar16 character = 0;
            size_t length = 0;
            if (f.conversion == u'c') {
                const int value = va_arg(arguments, int);
                character = static_cast<PetariChar16>(f.length == Length::long_integer ? value : static_cast<unsigned char>(value));
                wide = &character;
                length = 1;
            } else {
                const size_t limit = f.precision_set ? static_cast<size_t>(f.precision) : SIZE_MAX;
                if (f.length == Length::long_integer) {
                    wide = va_arg(arguments, const PetariChar16*);
                    if (!wide) wide = u"";
                    while (length < limit && wide[length]) ++length;
                } else {
                    narrow = reinterpret_cast<const unsigned char*>(va_arg(arguments, const char*));
                    if (!narrow) narrow = reinterpret_cast<const unsigned char*>("");
                    while (length < limit && narrow[length]) ++length;
                }
            }
            const size_t spaces = f.width > 0 && static_cast<size_t>(f.width) > length ? f.width - length : 0;
            size_t first = 0;
            if (!f.left && f.zero && length) {
                const PetariChar16 leading = wide ? wide[0] : static_cast<PetariChar16>(narrow[0]);
                if (leading == u'+' || leading == u'-' || leading == u' ') { writer.put(leading); first = 1; }
            }
            if (!f.left) writer.repeat(f.zero ? u'0' : u' ', spaces);
            for (size_t i = first; i < length; ++i) writer.put(wide ? wide[i] : static_cast<PetariChar16>(narrow[i]));
            if (f.left) writer.repeat(u' ', spaces);
            break;
        }
        default: return PETARI_TEXT_UNSUPPORTED_FORMAT;
        }
    }
    return writer.count > static_cast<size_t>(INT_MAX) || writer.count >= writer.capacity
        ? PETARI_TEXT_TRUNCATED : static_cast<int>(writer.count);
}
}

int petari_text_vformat(PetariChar16* destination, size_t capacity, const PetariChar16* format, va_list arguments) {
    if (!format || (!destination && capacity)) return PETARI_TEXT_INVALID_ARGUMENT;
    Writer writer{destination, capacity};
    va_list copy;
    va_copy(copy, arguments);
    const int result = format_impl(writer, format, copy);
    va_end(copy);
    writer.finish();
    return result;
}

int petari_text_format(PetariChar16* destination, size_t capacity, const PetariChar16* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    const int result = petari_text_vformat(destination, capacity, format, arguments);
    va_end(arguments);
    return result;
}

int petari_text_vformat_checked(PetariChar16* destination, size_t capacity, const PetariChar16* format, va_list arguments) {
    const int result = petari_text_vformat(destination, capacity, format, arguments);
    if (result < 0) {
        std::fprintf(stderr, "Petari UTF-16 formatting failed (%d)\n", result);
        std::abort();
    }
    return result;
}

int petari_text_format_checked(PetariChar16* destination, size_t capacity, const PetariChar16* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    const int result = petari_text_vformat_checked(destination, capacity, format, arguments);
    va_end(arguments);
    return result;
}
