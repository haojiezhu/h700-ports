// Write generations (runtime/src/memory.cpp) of MEM1 and a Wii's MEM2: queries protect pages,
// writes through either mirror or from another thread advance them, and system calls can still write.
#include "gcrt/runtime.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace {
unsigned failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++failures;
    }
}

bool faults_at(std::uintptr_t address) {
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        close(2);
        alarm(5);
        volatile auto* p = reinterpret_cast<volatile std::uint32_t*>(address);
        (void)*p;
        _exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    return WIFSIGNALED(status) && WTERMSIG(status) != SIGALRM;
}

unsigned run_suite(bool expect_base_layout) {
    failures = 0;
    gcrt::console = gcrt::Console::Wii;
    if (!gcrt::memory_init()) return 1;
    check(gcrt::memory_ready(), "memory_ready after init");
    if (expect_base_layout) {
        check(!gcrt::memory_zero_based() && gc_mem != nullptr, "GCRT_NO_ZERO_MEM forces base-register layout");
    } else if (gcrt::memory_zero_based()) {
        check(gc_mem == nullptr, "zero-based layout leaves gc_mem null");
    } else {
        check(gc_mem != nullptr, "fallback layout sets non-null gc_mem");
    }
    // Locked cache at 0xE0000000 works in both layouts.
    gcrt::write32(0xE0000100u, 0xCAFEBABEu);
    check(gcrt::read32(0xE0000100u) == 0xCAFEBABEu, "locked cache read/write");
    // Guard pages on both ends of the mapped guest space fault cleanly.
    const auto base = reinterpret_cast<std::uintptr_t>(gc_mem);
    check(faults_at(base + 0x7FFFFFC0ull), "guard below MEM1 faults");
    check(faults_at(base + 0x100000040ull), "guard above 4 GiB faults");
    check(faults_at(base + 0x82000000ull), "unmapped region between MEM1 and MEM2 faults");
    check(gcrt::ram_range_generation(0x1000, 64) == 0, "no generation before tracking");
    gcrt::ram_tracking_enable();
    const std::uint32_t a = 0x00100000u, b = 0x00200000u;
    const std::uint64_t g1 = gcrt::ram_range_generation(a, 0x3000);
    check(g1 != 0, "generation after a query");
    check(gcrt::ram_range_generation(a, 0x3000) == g1, "unchanged without writes");
    check(gcrt::read32(0x80000000u + a) == 0, "reads of protected pages");

    gcrt::write32(0x80000000u + a + 0x2000, 0x12345678u);   // cached mirror
    check(gcrt::read32(0x80000000u + a + 0x2000) == 0x12345678u, "write to a protected page lands");
    const std::uint64_t g2 = gcrt::ram_range_generation(a, 0x3000);
    check(g2 > g1, "a write advances the generation");
    check(gcrt::ram_range_generation(a, 0x3000) == g2, "stable again after the query");

    gcrt::write32(0xC0000000u + a + 4, 1);   // uncached mirror
    check(gcrt::ram_range_generation(a, 0x3000) > g2, "writes through the uncached mirror count");

    const std::uint64_t g3 = gcrt::ram_range_generation(b, 64);
    std::thread([&] { gcrt::write32(0x80000000u + b, 7); }).join();
    check(gcrt::ram_range_generation(b, 64) > g3, "writes from another thread count");

    char path[] = "/tmp/gc-ram-tracking-XXXXXX";
    const char pattern[] = "/tmp/gc-ram-tracking-XXXXXX";
    int fd = mkstemp(path);
    const char text[] = "bytes from a file";
    check(fd >= 0 && write(fd, text, sizeof text) == static_cast<ssize_t>(sizeof text), "temporary file");
    const std::uint64_t g4 = gcrt::ram_range_generation(b, 64);
    gcrt::ram_will_write(b, sizeof text);
    check(pread(fd, gcrt::phys(b), sizeof text, 0) == static_cast<ssize_t>(sizeof text), "pread into a tracked page");
    check(gcrt::ram_range_generation(b, 64) > g4, "a system call write counts");
    close(fd);
    unlink(path);

    // A query over pages in mixed states protects each unprotected run; writes to every
    // page of the range then fault once each.
    const std::uint32_t c = 0x00300000u, page = static_cast<std::uint32_t>(sysconf(_SC_PAGESIZE));
    gcrt::ram_range_generation(c + 2 * page, 1);
    gcrt::write32(0x80000000u + c + 2 * page, 1);
    gcrt::ram_range_generation(c + page, 1);
    const std::uint64_t g5 = gcrt::ram_range_generation(c, 4 * page);
    const std::uint64_t faults = gcrt::ram_tracking_faults();
    for (std::uint32_t k = 0; k < 4; ++k) gcrt::write32(0x80000000u + c + k * page + 8, k);
    check(gcrt::ram_tracking_faults() == faults + 4, "one fault per protected page");
    for (std::uint32_t k = 0; k < 4; ++k) check(gcrt::ram_range_generation(c + k * page, 4) > g5, "every page of a mixed range advances");

    // A page written between three queries in a row is left unprotected: its queries report
    // no generation (callers compare bytes) and its writes stop faulting, until it has been
    // left alone for 65536 queries.
    const std::uint32_t d = 0x00400000u;
    for (int k = 0; k < 3; ++k) {
        check(gcrt::ram_range_generation(d, 16) != 0, "a written page keeps a generation at first");
        gcrt::write32(0x80000000u + d, static_cast<std::uint32_t>(k));
    }
    check(gcrt::ram_range_generation(d, 16) == 0, "a page written at every query is left untracked");
    const std::uint64_t before = gcrt::ram_tracking_faults();
    gcrt::write32(0x80000000u + d, 9);
    check(gcrt::ram_tracking_faults() == before && gcrt::ram_range_generation(d, 16) == 0, "an untracked page does not fault");
    for (int k = 0; k < 65536; ++k) gcrt::ram_range_generation(c, 4);
    check(gcrt::ram_range_generation(d, 16) != 0, "the page is tracked again later");
    gcrt::write32(0x80000000u + d, 10);
    check(gcrt::ram_tracking_faults() == before + 1, "and its writes fault again");

    // MEM2 pages, through both of its mirrors and from a system call.
    const std::uint32_t m = gcrt::kMem2Physical + 0x02000000u;
    const std::uint64_t m1 = gcrt::ram_range_generation(m, 0x3000);
    check(m1 != 0 && gcrt::ram_range_generation(m, 0x3000) == m1, "MEM2 ranges have a stable generation");
    gcrt::write32(0x90000000u + (m - gcrt::kMem2Physical) + 0x1000, 5);
    const std::uint64_t m2 = gcrt::ram_range_generation(m, 0x3000);
    check(m2 > m1, "a write through MEM2's cached mirror counts");
    gcrt::write32(0xD0000000u + (m - gcrt::kMem2Physical) + 0x2000, 6);
    check(gcrt::ram_range_generation(m, 0x3000) > m2, "a write through MEM2's uncached mirror counts");
    check(gcrt::read32(0x90000000u + (m - gcrt::kMem2Physical) + 0x2000) == 6, "MEM2 writes land");
    const std::uint32_t n = m + 0x00100000u;
    const std::uint64_t m3 = gcrt::ram_range_generation(n, 64);
    std::memcpy(path, pattern, sizeof pattern);
    fd = mkstemp(path);
    check(fd >= 0 && write(fd, text, sizeof text) == static_cast<ssize_t>(sizeof text), "temporary file");
    gcrt::ram_will_write(n, sizeof text);
    check(pread(fd, gcrt::phys(n), sizeof text, 0) == static_cast<ssize_t>(sizeof text), "pread into a tracked MEM2 page");
    check(gcrt::ram_range_generation(n, 64) > m3, "a system call write to MEM2 counts");
    close(fd);
    unlink(path);
    check(gcrt::ram_range_generation(gcrt::kMem2Physical + gcrt::kMem2Size - 16, 32) == 0, "ranges past MEM2's end have none");
    check(gcrt::ram_range_generation(gcrt::kRamSize - 16, 32) == 0, "ranges past MEM1's end have none");
    return failures;
}

int run_child(int (*fn)()) {
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) _exit(fn() ? 1 : 0);
    int status = 0;
    waitpid(child, &status, 0);
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : 1;
}
} // namespace

int main() {
    unsigned total = 0;
    // 1. Forced base-register layout via GCRT_NO_ZERO_MEM=1.
    total += run_child([]() -> int {
        setenv("GCRT_NO_ZERO_MEM", "1", 1);
        return run_suite(true) ? 1 : 0;
    });
    // 2. Fallback when part of [0x7FFF0000, 0x1_0001_0000) is already mapped: must not overwrite it.
    total += run_child([]() -> int {
        unsetenv("GCRT_NO_ZERO_MEM");
        const std::size_t pg = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
        void* blocker = mmap(reinterpret_cast<void*>(0x80000000ull), pg, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANON, -1, 0);
        if (blocker == reinterpret_cast<void*>(0x80000000ull)) {
            auto* sentinel = static_cast<std::uint32_t*>(blocker);
            *sentinel = 0xDEADBEEFu;
            if (!gcrt::memory_init()) return 1;
            if (gcrt::memory_zero_based() || gc_mem == nullptr) return 1;
            if (*sentinel != 0xDEADBEEFu) return 1;
        }
        return 0;
    });
    // 3. Default layout (zero-based when [0x7FFF0000, 0x1_0001_0000) is free).
    unsetenv("GCRT_NO_ZERO_MEM");
    total += run_suite(false);
    std::printf("%u failures (%s)\n", total, gcrt::memory_zero_based() ? "zero-based" : "base-register");
    return total ? 1 : 0;
}
