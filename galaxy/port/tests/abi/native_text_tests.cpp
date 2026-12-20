#include "compat/native_text.h"

#include <array>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <limits>
#include <type_traits>
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

static_assert(sizeof(wchar_t) == 4);
static_assert(!std::is_same_v<PetariChar16, wchar_t>);
extern "C" int native_text_c_contract(void);

namespace {
void require(bool condition, const char* name) {
    if (!condition) { std::fprintf(stderr, "native text: %s\n", name); std::abort(); }
}
void expect_format(const PetariChar16* expected, const PetariChar16* format, ...) {
    std::array<PetariChar16, 600> output;
    output.fill(0xdead);
    va_list args;
    va_start(args, format);
    const int count = petari_text_vformat(output.data(), output.size() - 1, format, args);
    va_end(args);
    require(count == static_cast<int>(petari_text_length(expected)), "format count");
    require(petari_text_compare(output.data(), expected) == 0, "format content");
    require(output.back() == 0xdead, "format boundary");
}
void repeat_arguments(const PetariChar16* format, ...) {
    PetariChar16 first[32], second[32];
    va_list args;
    va_start(args, format);
    require(petari_text_vformat(first, 32, format, args) == 6, "first varargs read");
    require(petari_text_vformat(second, 32, format, args) == 6, "repeated varargs read");
    va_end(args);
    require(petari_text_compare(first, u"007/42") == 0 && petari_text_compare(first, second) == 0, "va_list ownership");
}
}

int main() {
    require(native_text_c_contract() == 0, "C ABI");
    const PetariChar16* unicode = u"Aéあ😀";
    require(petari_text_length(unicode) == 5, "code unit length");
    require(petari_text_find(unicode, 0x3042) == unicode + 2, "find non-ASCII");
    require(petari_text_find(unicode, 0) == unicode + 5, "find terminator");
    require(!petari_text_find(unicode, u'z'), "missing character");
    require(petari_text_compare(u"\uffff", u"\u8000") == 32767, "unsigned code unit comparison");
    PetariChar16 copied[9] = {0xaaaa, 0, 0, 0, 0, 0, 0, 0, 0xbbbb};
    require(petari_text_copy(copied + 1, unicode) == copied + 1, "copy return");
    require(petari_text_compare(copied + 1, unicode) == 0 && copied[0] == 0xaaaa && copied[8] == 0xbbbb, "copy units");
    petari_text_copy_n(copied + 1, u"x", 6);
    require(copied[1] == u'x' && copied[2] == 0 && copied[6] == 0 && copied[8] == 0xbbbb, "copy padding");
    copied[3] = 0xbeef;
    petari_text_copy_n(copied + 1, u"abcd", 2);
    require(copied[1] == u'a' && copied[2] == u'b' && copied[3] == 0xbeef, "copy exact bound need not terminate");
    petari_text_copy_n(copied + 1, u"unused", 0);
    require(copied[1] == u'a', "zero count copy");
    const PetariChar16 binary[] = {u'a', 0, 0x1234};
    petari_text_copy_units(copied + 1, binary, 3);
    require(copied[3] == 0x1234 && petari_text_find_unit(copied + 1, 0x1234, 3) == copied + 3, "memory includes zero");
    require(!petari_text_find_unit(copied + 1, 0x1234, 2), "memory search bound");

    expect_format(u"-000a", u"%05ls", u"-a");
    expect_format(u"000xy", u"%05.2ls", u"xyz");
    expect_format(u"-00042/7", u"%06d/%d", -42, 7);
    expect_format(u"-2147483648", u"%d", INT_MIN);
    expect_format(u"-9223372036854775808", u"%lld", LLONG_MIN);
    expect_format(u"18446744073709551615", u"%llu", ULLONG_MAX);
    expect_format(u"Aéあ\nZ", u"%ls%s%ls", u"Aéあ", "\n", u"Z");
    expect_format(u"\u00ff", u"%s", "\xff");
    expect_format(u"あ/\u00ff", u"%lc/%c", 0x3042, 0xff);
    expect_format(u"xy   /  0007", u"%-5.2ls/%6.4d", u"xyz", 7);
    expect_format(u"007   ", u"%*.*d", -6, 3, 7);
    expect_format(u"0x002a/011/0X0", u"%#06x/%#o/%#X", 42u, 9u, 0u);
    expect_format(u"/0", u"%.0d/%#.0o", 0, 0u);
    expect_format(u"-1/255/-2/65535", u"%hhd/%hhu/%hd/%hu", 255, 255u, 65534, 65535u);
    expect_format(u"42/17/-8", u"%ld/%zu/%td", 42L, size_t{17}, ptrdiff_t{-8});
    expect_format(u"%%/", u"%%%%/%ls", static_cast<const PetariChar16*>(nullptr));
    repeat_arguments(u"%03d/%d", 7, 42);

    for (int value : {INT_MIN, -1001, -7, 0, 5, 1001, INT_MAX}) {
        char expected[64];
        PetariChar16 actual[64];
        const int count = std::snprintf(expected, sizeof(expected), "%+015d", value);
        require(petari_text_format(actual, 64, u"%+015d", value) == count, "numeric differential count");
        for (int i = 0; i <= count; ++i) require(actual[i] == static_cast<unsigned char>(expected[i]), "numeric differential content");
    }
    PetariChar16 boundary[] = {0xaaaa, 0xbbbb, 0xcccc, 0xdddd, 0xeeee};
    require(petari_text_format(boundary + 1, 3, u"abc") == PETARI_TEXT_TRUNCATED, "truncated return");
    require(boundary[0] == 0xaaaa && boundary[1] == u'a' && boundary[2] == u'b' && boundary[3] == 0 && boundary[4] == 0xeeee, "truncated boundary");
    require(petari_text_format(boundary + 1, 1, u"x") == PETARI_TEXT_TRUNCATED && boundary[1] == 0, "capacity one");
    require(petari_text_format(nullptr, 0, u"abc") == PETARI_TEXT_TRUNCATED, "capacity zero");
    require(petari_text_format(boundary + 1, 3, u"ab") == 2 && boundary[3] == 0, "exact fit");
    require(petari_text_format(boundary + 1, 3, u"%f", 1.0) == PETARI_TEXT_UNSUPPORTED_FORMAT, "unsupported floating");
    require(petari_text_format(boundary + 1, 3, u"%p", boundary) == PETARI_TEXT_UNSUPPORTED_FORMAT, "unsupported pointer");
    int untouched = 19;
    require(petari_text_format(boundary + 1, 3, u"%n", &untouched) == PETARI_TEXT_UNSUPPORTED_FORMAT && untouched == 19, "unsupported write count");
    require(petari_text_format(boundary + 1, 3, u"%510d", 3) == PETARI_TEXT_UNSUPPORTED_FORMAT, "MSL field limit");
    require(petari_text_format(boundary + 1, 3, u"%*d", INT_MIN, 3) == PETARI_TEXT_UNSUPPORTED_FORMAT, "width overflow");
    require(petari_text_format(boundary + 1, 3, u"%") == PETARI_TEXT_UNSUPPORTED_FORMAT, "incomplete format");
    require(petari_text_format(nullptr, 1, u"") == PETARI_TEXT_INVALID_ARGUMENT, "null destination");
    require(std::wcslen(L"host") == 4, "host wchar ABI preserved");
    const pid_t child = fork();
    require(child >= 0, "checked wrapper child");
    if (!child) {
        const rlimit limit{0, 0};
        setrlimit(RLIMIT_CORE, &limit);
        petari_text_format_checked(boundary + 1, 3, u"%f", 1.0);
        _exit(0);
    }
    int status = 0;
    require(waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, "checked wrapper rejects explicitly");
}
