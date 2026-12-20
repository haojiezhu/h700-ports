// Guest address space: guest address A lives at host gc_mem + A. Preferring gc_mem == nullptr,
// memory_reserve() tries to reserve [0x7FFF0000, 0x1_0001_0000) without overwriting existing
// mappings (64 KiB guard on each end; falls back to a 4 GiB + 2*64 KiB base-register mapping
// if that range is taken or GCRT_NO_ZERO_MEM is set). MEM1 appears at 0x80000000 (cached) and
// 0xC0000000 (uncached) through two mappings of one shared object, as does a Wii's MEM2 at
// 0x90000000 and 0xD0000000; the locked cache sits at 0xE0000000. Everything else stays
// inaccessible, so a stray guest access faults instead of corrupting host memory.
#include "gcrt/runtime.hpp"

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#ifdef __linux__
#include <sys/syscall.h>
#endif

uint8_t* gc_mem = nullptr;

namespace gcrt {
Console console = Console::GameCube;
namespace {
constexpr std::uint64_t kSpace = 0x100000000ull;
constexpr std::size_t kGuard = 0x10000;
constexpr std::uintptr_t kZeroStart = 0x7FFF0000ull;
constexpr std::uintptr_t kZeroEnd = 0x100010000ull;
constexpr std::size_t kZeroSize = static_cast<std::size_t>(kZeroEnd - kZeroStart);
constexpr std::size_t kRamMap = 32u * 1024 * 1024;
constexpr std::size_t kLockedCache = 64u * 1024;
std::uint8_t* aram_ = nullptr;
bool reserved = false;
bool mem_ready = false;
bool zero_based = false;

bool zero_mem_disabled() {
    const char* v = std::getenv("GCRT_NO_ZERO_MEM");
    return v && *v && std::strcmp(v, "0") != 0;
}

// Write tracking (ram_range_generation). States: 0 writable and untracked, 1 protected,
// 2 written since its last query, 3 writable and left untracked: a page found written
// kVolatileStreak times, each within kVolatileWindow queries of the last, stays
// unprotected for kVolatileQueries queries, since
// a fault (signal plus two mprotect calls, each a TLB shootdown) costs far more than the
// byte comparison its callers fall back to. Changes happen under the lock, with the
// protection.
std::size_t page_size = 0;
std::size_t page_count = 0;
std::size_t mem1_pages = 0;   // MEM1's pages come first, then a Wii's MEM2's
std::atomic<std::uint8_t>* page_state = nullptr;
std::atomic<std::uint64_t>* page_generation = nullptr;
std::uint8_t* page_streak = nullptr;        // recent queries that found the page written
std::uint64_t* page_last_written = nullptr; // query count when that was last the case
std::uint64_t* page_untracked_until = nullptr;
std::uint64_t queries = 0;
constexpr std::uint8_t kVolatileStreak = 3;
constexpr std::uint64_t kVolatileWindow = 2048, kVolatileQueries = 65536;
std::atomic<std::uint64_t> next_generation{1};
std::atomic_flag tracking_lock = ATOMIC_FLAG_INIT;
bool tracking = false;
struct sigaction previous_segv, previous_bus;

void lock() { while (tracking_lock.test_and_set(std::memory_order_acquire)) {} }
void unlock() { tracking_lock.clear(std::memory_order_release); }
std::atomic<std::uint64_t> fault_count{0};

struct Region { std::uint32_t mirrors[2]; std::size_t first, pages; };
Region regions[2];
// Pages [first, last] of a physical range in MEM1 or MEM2; false outside them.
bool page_range(std::uint32_t physical, std::uint32_t size, std::size_t& first, std::size_t& last) {
    std::size_t base = 0;
    if (physical >= kMem2Physical && regions[1].pages) {
        physical -= kMem2Physical;
        base = mem1_pages;
        if (physical >= kMem2Size) return false;
        size = std::min(size, kMem2Size - physical);
    } else {
        if (physical >= kRamSize) return false;
        size = std::min(size, kRamSize - physical);
    }
    first = base + physical / page_size;
    last = base + (physical + size - 1) / page_size;
    return true;
}
// A run of pages within one region.
void protect(std::size_t page, bool read_only, std::size_t pages = 1) {
    const Region& region = page < mem1_pages ? regions[0] : regions[1];
    const auto base = reinterpret_cast<std::uintptr_t>(gc_mem);
    for (std::uint32_t mirror : region.mirrors)
        mprotect(reinterpret_cast<void*>(base + mirror + (page - region.first) * page_size),
                 pages * page_size, read_only ? PROT_READ : PROT_READ | PROT_WRITE);
}
void on_fault(int signal, siginfo_t* info, void* context) {
    const auto at = reinterpret_cast<std::uintptr_t>(info->si_addr), base = reinterpret_cast<std::uintptr_t>(gc_mem);
    if (tracking && at >= base) {
        for (const Region& region : regions) for (std::uint64_t mirror : region.mirrors) {
            const std::uint64_t offset = at - base;
            if (!region.pages || offset < mirror || offset >= mirror + region.pages * page_size) continue;
            const std::size_t page = region.first + (offset - mirror) / page_size;
            lock();
            const std::uint8_t state = page_state[page].load();
            if (state == 1) {
                page_state[page] = 2;
                protect(page, false);
                fault_count.fetch_add(1, std::memory_order_relaxed);
            }
            unlock();
            if (state != 0) return;   // retry the store
        }
    }
    const struct sigaction& previous = signal == SIGBUS ? previous_bus : previous_segv;
    if (previous.sa_flags & SA_SIGINFO) {
        previous.sa_sigaction(signal, info, context);
    } else if (previous.sa_handler != SIG_DFL && previous.sa_handler != SIG_IGN) {
        previous.sa_handler(signal);
    } else {
        std::signal(signal, SIG_DFL);
        std::raise(signal);
    }
}

int shared_memory(std::size_t size) {
#ifdef __linux__
    int fd = static_cast<int>(syscall(SYS_memfd_create, "gcram", 0));
#else
    char name[64];
    std::snprintf(name, sizeof name, "/gcram-%d", static_cast<int>(getpid()));
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) shm_unlink(name);
#endif
    if (fd < 0) return -1;
    if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}
} // namespace

bool memory_reserve() {
    if (reserved) return true;
    // Try placing guest memory at host address == guest address (gc_mem == nullptr). Without
    // MAP_FIXED, mmap treats the hint as advisory and never overwrites existing mappings
    // (compatible with Linux 4.9, which lacks MAP_FIXED_NOREPLACE).
    if (!zero_mem_disabled()) {
        void* hint = reinterpret_cast<void*>(kZeroStart);
        void* p = mmap(hint, kZeroSize, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (p == hint) {
            gc_mem = nullptr;
            zero_based = true;
            reserved = true;
            return true;
        }
        if (p != MAP_FAILED) munmap(p, kZeroSize);
    }
    // Fallback: a 4 GiB reservation with 64 KiB guard pages on both sides.
    void* base = mmap(nullptr, kSpace + 2 * kGuard, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (base == MAP_FAILED) return false;
    gc_mem = static_cast<std::uint8_t*>(base) + kGuard;
    zero_based = false;
    reserved = true;
    return true;
}

bool memory_ready() { return mem_ready; }
bool memory_zero_based() { return zero_based; }

bool memory_init() {
    if (mem_ready) return true;
    if (!memory_reserve()) return false;
    int fd = shared_memory(kRamMap);
    if (fd < 0) return false;
    for (std::uint32_t at : {0x80000000u, 0xC0000000u}) {
        void* p = mmap(host(at), kRamMap, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
        if (p == MAP_FAILED) { close(fd); return false; }
    }
    close(fd);
    if (wii()) {
        fd = shared_memory(kMem2Size);
        if (fd < 0) return false;
        for (std::uint32_t at : {0x90000000u, 0xD0000000u}) {
            void* p = mmap(host(at), kMem2Size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
            if (p == MAP_FAILED) { close(fd); return false; }
        }
        close(fd);
    }
    void* lc = mmap(host(0xE0000000u), kLockedCache, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    if (lc == MAP_FAILED) return false;
    aram_ = static_cast<std::uint8_t*>(std::calloc(kAramSize, 1));
    if (!aram_) return false;
    mem_ready = true;
    return true;
}

std::uint8_t* aram() { return aram_; }

void ram_tracking_enable() {
    if (tracking || !mem_ready) return;
    page_size = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
    mem1_pages = kRamSize / page_size;
    regions[0] = {{0x80000000u, 0xC0000000u}, 0, mem1_pages};
    regions[1] = {{0x90000000u, 0xD0000000u}, mem1_pages, wii() ? kMem2Size / page_size : 0};
    page_count = mem1_pages + regions[1].pages;
    page_state = new std::atomic<std::uint8_t>[page_count]();
    page_generation = new std::atomic<std::uint64_t>[page_count]();
    page_streak = new std::uint8_t[page_count]();
    page_last_written = new std::uint64_t[page_count]();
    page_untracked_until = new std::uint64_t[page_count]();
    struct sigaction action{};
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &action, &previous_segv);
    sigaction(SIGBUS, &action, &previous_bus);
    tracking = true;
}

// One query: protects the written ones of pages [first, last] again and calls f with each page's
// generation, zero for a page left untracked.
template<class F> static void query_pages(std::size_t first, std::size_t last, F f) {
    lock();
    ++queries;
    std::size_t run = 0, run_pages = 0;   // contiguous pages to protect with one call
    for (std::size_t page = first; page <= last; ++page) {
        std::uint8_t state = page_state[page];
        if (state == 3 && queries >= page_untracked_until[page]) {
            state = 0;
            page_state[page] = 0;
            page_streak[page] = 0;
        }
        if (state == 2) {
            page_streak[page] = queries - page_last_written[page] <= kVolatileWindow ? page_streak[page] + 1 : 1;
            page_last_written[page] = queries;
            if (page_streak[page] >= kVolatileStreak) {
                page_state[page] = state = 3;
                page_untracked_until[page] = queries + kVolatileQueries;
            }
        }
        if (state == 0 || state == 2) {
            if (!run_pages) run = page;
            ++run_pages;
            page_state[page] = 1;
            page_generation[page] = next_generation++;
        }
        if (run_pages && (state == 1 || state == 3)) {
            protect(run, true, run_pages);
            run_pages = 0;
        }
        f(state == 3 ? 0 : page_generation[page].load());
    }
    if (run_pages) protect(run, true, run_pages);
    unlock();
}

static bool tracked_range(std::uint32_t physical, std::uint32_t size, std::size_t& first, std::size_t& last) {
    return tracking && size && page_range(physical, size, first, last) &&
           (physical >= kMem2Physical ? kMem2Physical + kMem2Size : kRamSize) - physical >= size;
}

std::uint64_t ram_range_generation(std::uint32_t physical, std::uint32_t size) {
    std::size_t first = 0, last = 0;
    if (!tracked_range(physical, size, first, last)) return 0;
    std::uint64_t newest = 0;
    bool untracked = false;
    query_pages(first, last, [&](std::uint64_t generation) {
        untracked = untracked || !generation;
        newest = std::max(newest, generation);
    });
    return untracked ? 0 : newest;
}

std::size_t ram_page_generations(std::uint32_t physical, std::uint32_t size, std::vector<std::uint64_t>& out) {
    std::size_t first = 0, last = 0;
    out.clear();
    if (!tracked_range(physical, size, first, last)) return 0;
    query_pages(first, last, [&](std::uint64_t generation) { out.push_back(generation); });
    return page_size;
}

std::uint64_t ram_tracking_faults() { return fault_count.load(std::memory_order_relaxed); }

void ram_will_write(std::uint32_t physical, std::uint32_t size) {
    std::size_t first = 0, last = 0;
    if (!tracking || !size || !page_range(physical, size, first, last)) return;
    lock();
    for (std::size_t page = first; page <= last; ++page)
        if (page_state[page] == 1) {
            page_state[page] = 2;
            protect(page, false);
        }
    unlock();
}

} // namespace gcrt
