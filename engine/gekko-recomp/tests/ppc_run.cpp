// Runs the recompiled instruction tests and checks their results.
#include "ppc_tests.hpp"

#include "gcrt/io.hpp"
#include "gcrt/runtime.hpp"
#ifdef GCRT_TRANSLATED
#include "gcbe/loader.h"
#endif

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>

namespace {
struct Registers final : gcrt::Device {
    std::uint16_t half[64] = {};
    const char* name() const override { return "test"; }
    std::uint32_t read16(std::uint32_t o) override { return half[o / 2]; }
    void write16(std::uint32_t o, std::uint32_t v) override {
        half[o / 2] = static_cast<std::uint16_t>(v);
        // The order of word writes from 0x60 on reads back at 0x70.
        if (o >= 0x60 && o < 0x70 && !(o & 2)) half[0x38] = static_cast<std::uint16_t>(half[0x38] << 4 | (o - 0x60) / 4);
    }
};
} // namespace

int run_suite(const char* blob, const char* wrong_blob, bool quiet = false) {
    if (!gcrt::memory_init()) {
        std::fprintf(stderr, "cannot map guest memory\n");
        return 1;
    }
    unsigned failures = 0, checks = 0;
#ifdef GCRT_TRANSLATED
    char error[256];
    if (wrong_blob) {
        ++checks;
        if (gcbe_load(wrong_blob, error, sizeof error) != nullptr) {
            ++failures;
            std::printf("FAIL layout: loader accepted mismatched blob %s\n", wrong_blob);
        }
    }
    gcbe_program* translated = gcbe_load(blob, error, sizeof error);
    if (!translated) {
        std::fprintf(stderr, "%s\n", error);
        return 1;
    }
    gcrt::cpu_init({gcbe_functions(translated), gcbe_function_count(translated), gcbe_dol_hash(translated)});
#else
    (void)blob;
    (void)wrong_blob;
    gcrt::cpu_init(gcrt::linked_program());
#endif
    Registers registers;
    gcrt::register_device(ppct::kDevice & 0xFFFF, 0x80, &registers);
    auto tests = ppct::tests();
    std::uint32_t at = 0x80003100u, switch_base = 0, callee = 0;
    std::vector<std::uint32_t> addresses;
    for (const auto& t : tests) {
        addresses.push_back(at);
        if (t.name == "switch") switch_base = at;
        if (t.name == "callee") callee = at;
        at += static_cast<std::uint32_t>(t.code.size() * 4);
    }
    auto data = ppct::data_image(switch_base + 16, switch_base + 24);
    for (std::size_t n = 0; n < tests.size(); ++n) {
        const auto& t = tests[n];
        if (t.checks.empty()) continue;
        std::memcpy(gcrt::host(ppct::kData), data.data(), data.size());
        gc_ctx c{};
        c.mem = gc_mem;
        c.r[1] = ppct::kData + 0x8000;
        if (t.name == "call") c.r[3] = callee;
        for (auto& [r, v] : t.gpr_in) c.r[r] = v;
        for (auto& [r, v] : t.fpr_in) c.f[r] = c.ps1[r] = v;
        for (auto& [r, v] : t.gqr_in) c.gqr[r] = v;
        c.lr = 0;
        gc_call(&c, addresses[n]);
        for (const auto& k : t.checks) {
            std::uint64_t got = 0;
            switch (k.kind) {
            case ppct::Check::gpr: got = c.r[k.index]; break;
            case ppct::Check::cr:
                got = (c.cr[k.index * 4] << 3) | (c.cr[k.index * 4 + 1] << 2) | (c.cr[k.index * 4 + 2] << 1) | c.cr[k.index * 4 + 3];
                break;
            case ppct::Check::ca: got = c.ca; break;
            case ppct::Check::fpr: got = gc_d2u(c.f[k.index]); break;
            case ppct::Check::ps1: got = gc_d2u(c.ps1[k.index]); break;
            case ppct::Check::mem32: got = gcrt::read32(ppct::kData + k.index); break;
            }
            ++checks;
            if (got != k.value) {
                ++failures;
                static const char* kinds[] = {"r", "cr", "ca", "f", "ps1", "mem"};
                std::printf("FAIL %s: %s%u = %llx, expected %llx\n", t.name.c_str(), kinds[k.kind], k.index,
                            static_cast<unsigned long long>(got), static_cast<unsigned long long>(k.value));
            }
        }
    }
    // An access past either end of the address space stops the program.
    for (std::size_t n = 0; n < tests.size(); ++n) {
        if (tests[n].name != "outside") continue;
        for (std::uint32_t base : {0xFFFFFFF0u, 0x10u, 0u, 0x80000000u}) {
            std::fflush(nullptr);
            const pid_t child = fork();
            if (child == 0) {
                close(2);
                alarm(10);
                gc_ctx c{};
                c.mem = gc_mem;
                c.r[3] = ppct::kDevice;   // replaces the access first
                gc_call(&c, addresses[n]);
                c.r[3] = base;
                gc_call(&c, addresses[n]);
                _exit(0);
            }
            int status = 0;
            waitpid(child, &status, 0);
            ++checks;
            if (!WIFSIGNALED(status) || WTERMSIG(status) == SIGALRM) {
                ++failures;
                std::printf("FAIL outside: an access from %08x went through\n", base);
            }
        }
    }
    if (!quiet || failures)
        std::printf("%u checks, %u failures (%s)\n", checks, failures,
                    gcrt::memory_zero_based() ? "zero-based" : "base-register");
    return failures ? 1 : 0;
}

int main(int argc, char** argv) {
#if defined(GCRT_TRANSLATED) && defined(GCBE_TEST_BASE_BLOB)
    if (argc == 1) {
        std::fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            setenv("GCRT_NO_ZERO_MEM", "1", 1);
            _exit(run_suite(GCBE_TEST_BASE_BLOB, GCBE_TEST_BLOB, true));
        }
        int status = 0;
        waitpid(child, &status, 0);
        const bool base_ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
        if (!base_ok) std::printf("FAIL base-register child suite\n");
        const int main_rc = run_suite(GCBE_TEST_BLOB, GCBE_TEST_BASE_BLOB, false);
        return (base_ok && main_rc == 0) ? 0 : 1;
    }
    return run_suite(argv[1], nullptr);
#elif defined(GCRT_TRANSLATED)
    return run_suite(argc > 1 ? argv[1] : GCBE_TEST_BLOB, nullptr);
#else
    (void)argc;
    (void)argv;
    return run_suite(nullptr, nullptr);
#endif
}
