#include "graphics/native_gx_sdk.hpp"
#include "platform/cpu_write_report.hpp"
#ifdef GALAXY_TEST_STAGE
#include "platform/native_clock.hpp"
#endif
#include "compat/native_heap.hpp"
#include "graphics/native_gx_writer.h"
#include "graphics/native_gx_startup.h"
#include <utility>
#include <revolution/gx/GXRegs.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "revolution/gx.h"
#include "graphics/native_gx_texture.h"
#include "graphics/native_gx_state.h"
#undef gx

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <execinfo.h>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
GXData sdk_data{};
std::atomic<bool> abort_requested{false};
std::mutex binding_mutex;
__thread galaxy::gx::NativeGx* bound_context = nullptr;
__thread galaxy::gx::NativeGx* decode_thread_gx = nullptr;
__thread galaxy::gx::NativeGx* write_report_tls = nullptr;
__thread std::uint8_t* tls_window_ptr = nullptr;
__thread std::size_t tls_window_room = 0;
// Cache maintenance may run on any thread; it reaches the one bound context here.
std::mutex write_report_mutex;
galaxy::gx::NativeGx* write_report_context = nullptr;
void report_cpu_write(const void* data, std::size_t bytes) {
    if (!bytes) return;
    if (auto* ctx = bound_context ? bound_context : write_report_tls) {
        ctx->note_cpu_write(data, bytes);
        return;
    }
    std::lock_guard<std::mutex> lock(write_report_mutex);
    if (write_report_context) write_report_context->note_cpu_write(data, bytes);
}
galaxy::gx::NativeGx& current() {
    if (!bound_context) std::abort();
    return *bound_context;
}
// The bound context, read by loading threads for the SDK's CPU-only object initializers.
std::atomic<galaxy::gx::NativeGx*> process_context{nullptr};
galaxy::gx::NativeGx& object_context() {
    if (bound_context) return *bound_context;
    auto* context = process_context.load(std::memory_order_acquire);
    if (!context) std::abort();
    return *context;
}
bool pointer_range(const void* source, std::size_t bytes) {
    const auto address = reinterpret_cast<std::uintptr_t>(source);
    return source && bytes && bytes <= std::numeric_limits<std::uintptr_t>::max() - address;
}
// GX addresses are 32-byte aligned, so each source reserves whole 32-byte units.
std::uint64_t reserved_tokens(std::size_t bytes) { return (std::uint64_t{bytes} + 31) & ~std::uint64_t{31}; }
// Recursive ticket lock for the source registry. The owner and decode threads take
// it for short lookups on every draw; a sleeping mutex turned that contention into
// futex waits and wakes, so waiters spin in arrival order and sleep only when a
// wait outlasts any normal hold. Yielding let unrelated busy processes take the core.
class RegistryMutex {
public:
    void lock() {
        const auto self = std::this_thread::get_id();
        if (owner_.load(std::memory_order_relaxed) == self) { ++depth_; return; }
        const auto ticket = next_.fetch_add(1, std::memory_order_relaxed);
        std::chrono::steady_clock::time_point deadline{};
        for (unsigned spins = 0; serving_.load(std::memory_order_acquire) != ticket;) {
            if (++spins % 256) { relax(); continue; }
            const auto now = std::chrono::steady_clock::now();
            if (deadline == std::chrono::steady_clock::time_point{}) deadline = now + spin_limit;
            else if (now >= deadline) { sleep_until_served(ticket); break; }
        }
        owner_.store(self, std::memory_order_relaxed);
        depth_ = 1;
    }
    void unlock() {
        if (--depth_) return;
        owner_.store(std::thread::id{}, std::memory_order_relaxed);
        serving_.store(serving_.load(std::memory_order_relaxed) + 1, std::memory_order_seq_cst);
        if (sleepers_.load(std::memory_order_seq_cst)) {
            std::lock_guard<std::mutex> lock(sleep_mutex_);
            served_.notify_all();
        }
    }
private:
    static constexpr std::chrono::microseconds spin_limit{5};
    static void relax() {
#if defined(__aarch64__)
        asm volatile("yield");
#elif defined(__x86_64__)
        __builtin_ia32_pause();
#endif
    }
    void sleep_until_served(unsigned ticket) {
        std::unique_lock<std::mutex> lock(sleep_mutex_);
        sleepers_.fetch_add(1, std::memory_order_seq_cst);
        served_.wait(lock, [&] { return serving_.load(std::memory_order_seq_cst) == ticket; });
        sleepers_.fetch_sub(1, std::memory_order_relaxed);
    }
    std::atomic<unsigned> next_{0}, serving_{0}, sleepers_{0};
    std::atomic<std::thread::id> owner_{};
    unsigned depth_ = 0;
    std::mutex sleep_mutex_;
    std::condition_variable served_;
};
}

extern "C" { __thread GXData* galaxy_gx_data = &sdk_data; }

namespace galaxy::gx {
using starlet::gx::Decoder;
using starlet::gx::DisplayCopy;
using starlet::gx::Draw;
using starlet::gx::Error;
using starlet::gx::TextureCopy;

namespace {
const char* error_name(NativeError error) noexcept {
    constexpr const char* names[]{"none", "invalid source", "overlapping source", "source limit", "token exhausted",
        "missing source", "wrong encoding", "unsupported state", "recording state", "recording overflow",
        "reentrant call", "decoder failure", "processing exception"};
    return names[std::size_t(error)];
}
}
// Loading threads register the sources of objects they create (fur, flags) as well.
NativeSource register_bound_source(const void* data, std::size_t bytes, SourceEncoding encoding) { return object_context().register_source(data, bytes, encoding); }
std::shared_ptr<const NativeSource> share_bound_source(const void* data, std::size_t bytes, SourceEncoding encoding) { return object_context().share_source(data, bytes, encoding); }
std::shared_ptr<const NativeSource> share_bound_untracked_source(const void* data, std::size_t bytes, SourceEncoding encoding) { return object_context().share_untracked_source(data, bytes, encoding); }
NativeGx* bound_gx_context() noexcept { return bound_context; }
ScopedWriteReportContext::ScopedWriteReportContext(NativeGx* context) noexcept : previous_(write_report_tls) {
    write_report_tls = context;
}
ScopedWriteReportContext::~ScopedWriteReportContext() {
    write_report_tls = previous_;
}
// Scene initialization creates render-target textures on its loading thread.
NativeSource register_bound_texture_storage(void* data, std::size_t bytes) { return object_context().register_texture_storage(data, bytes); }
FramebufferView bound_framebuffer(const void* data) { return current().framebuffer(data); }
bool bound_bloom_available() { return current().bloom_available(); }
bool bound_bloom_open() { return current().bloom_open(); }
void begin_bound_bloom(const void* effect, const EfbBloom& parameters, bool per_model) {
    current().begin_bloom(effect, parameters, per_model);
}
void end_bound_bloom() { current().end_bloom(); }
void end_bound_bloom(const EfbBloom& bloom) { current().end_bloom(bloom); }
bool bound_bloom_repeats() { return current().bloom_repeats(); }
bool bound_fills_by_alpha() { return current().fills_by_alpha(); }
void fill_bound_by_alpha(const EfbAlphaFill& fill) { current().fill_by_alpha(fill); }
bool bound_offscreen_available() { return current().offscreen_available(); }
int begin_bound_offscreen(int width, int height) { return current().begin_offscreen(width, height); }
void end_bound_offscreen() { current().end_offscreen(); }
void request_gpu_abort() noexcept { abort_requested.store(true, std::memory_order_release); }
struct SourceRegistry {
    char pad_before_mutex_[64]{};
    RegistryMutex mutex;
    char pad_after_mutex_[64]{};
    // Views read across reader calls (draw callbacks, in-place display lists);
    // releases from threads other than the decoder wait until none remain. Counting a
    // borrow needs no lock: a release checks the count and erases under the lock, and
    // views are looked up under it (or lock-free via Dekker on borrowers/retiring),
    // so a borrow counted after that check finds no region.
    // A waiting release counts itself first, so a return that sees none skips the notify.
    std::atomic<unsigned> borrowers{0}, release_waiters{0};
    std::condition_variable_any borrows_done;
    char pad_after_borrow_[64]{};
    // Read-mostly stamps on their own cache line so lock-free caches never false-share
    // with mutex, borrowers, or split-handoff owner updates.
    const std::uint64_t id = next_id();
    // Advanced by every region removal; regions never change once added, so a lookup
    // cached under an unchanged value is still exact. The id tells registries apart.
    std::atomic<std::uint64_t> removals{0};
    // Advanced by every region addition: memory found outside every region stays outside
    // while it is unchanged.
    std::atomic<std::uint64_t> additions{0};
    // Advanced whenever note_cpu_write bumps a tracked region's generation.
    std::atomic<std::uint64_t> write_epoch{0};
    // Non-zero while a non-decoder thread is waiting to erase and retire a region.
    std::atomic<unsigned> retiring{0};
    char pad_after_stamps_[64]{};
    std::atomic<std::thread::id> owner{std::this_thread::get_id()};
    std::atomic<std::thread::id> decoder{std::this_thread::get_id()};
    char pad_after_ids_[64]{};
    void borrow() { borrowers.fetch_add(1); }
    void return_borrow() {
        if (borrowers.fetch_sub(1) == 1 && release_waiters.load()) {
            std::lock_guard<RegistryMutex> lock(mutex);
            borrows_done.notify_all();
        }
    }
    struct Region {
        const std::uint8_t* data;
        std::size_t size;
        SourceEncoding encoding;
        std::uint8_t* writable = nullptr;
        std::uint64_t generation = 0;
        bool track_cpu_writes = true;
    };
    using Regions = std::map<std::uint32_t, Region>;
    Regions regions;
    // Regions by 4 KiB chunk of an address space, each chunk's list sorted by start. A
    // region is listed in every chunk it covers, so a lookup searches one short list: a frame
    // makes thousands of lookups among thousands of regions, and most CPU-write reports
    // name memory outside every region.
    class ChunkIndex {
    public:
        struct Entry { std::uintptr_t begin; std::size_t bytes; Regions::iterator region; };
        void insert(std::uintptr_t begin, std::size_t bytes, Regions::iterator region) {
            try {
                for (auto chunk = begin >> shift; chunk <= (begin + bytes - 1) >> shift; ++chunk) {
                    auto& list = chunks_[chunk];
                    list.insert(std::upper_bound(list.begin(), list.end(), begin, starts_after), {begin, bytes, region});
                }
            } catch (...) { erase(begin, bytes); throw; }
        }
        void erase(std::uintptr_t begin, std::size_t bytes) {
            for (auto chunk = begin >> shift; chunk <= (begin + bytes - 1) >> shift; ++chunk) {
                const auto found = chunks_.find(chunk);
                if (found == chunks_.end()) continue;
                auto& list = found->second;
                list.erase(std::remove_if(list.begin(), list.end(), [begin](const Entry& entry) { return entry.begin == begin; }),
                           list.end());
                if (list.empty()) chunks_.erase(found);
            }
        }
        const Entry* containing(std::uintptr_t key) const {
            const auto found = chunks_.find(key >> shift);
            if (found == chunks_.end()) return nullptr;
            const auto& list = found->second;
            const auto next = std::upper_bound(list.begin(), list.end(), key, starts_after);
            if (next == list.begin()) return nullptr;
            const auto& entry = *std::prev(next);
            return key - entry.begin < entry.bytes ? &entry : nullptr;
        }
        // Visits each region overlapping [begin, begin + bytes) once, lowest first, until visit
        // returns true; an empty range overlaps only a region strictly containing begin.
        template <class Visit> bool overlapping(std::uintptr_t begin, std::size_t bytes, Visit&& visit) const {
            const auto first = begin >> shift, last = (begin + std::max<std::size_t>(bytes, 1) - 1) >> shift;
            for (auto chunk = first; chunk <= last; ++chunk) {
                const auto found = chunks_.find(chunk);
                if (found == chunks_.end()) continue;
                const auto& list = found->second;
                // Regions never overlap, so none before the last one starting at or below begin reaches it.
                auto entry = std::upper_bound(list.begin(), list.end(), begin, starts_after);
                if (entry != list.begin()) --entry;
                for (; entry != list.end() && entry->begin < begin + bytes; ++entry)
                    if (entry->begin + entry->bytes > begin && (chunk == first || entry->begin >> shift == chunk) &&
                        visit(entry->region))
                        return true;
            }
            return false;
        }
    private:
        static constexpr unsigned shift = 12;
        static bool starts_after(std::uintptr_t key, const Entry& entry) { return key < entry.begin; }
        std::unordered_map<std::uintptr_t, std::vector<Entry>> chunks_;
    };
    ChunkIndex by_pointer, by_token;
    std::unordered_map<std::uintptr_t, std::weak_ptr<const NativeSource>> shared;
    Regions::iterator containing(std::uintptr_t pointer) {
        const auto* found = by_pointer.containing(pointer);
        return found ? found->region : regions.end();
    }
    // The last region starting at or below a GX address.
    Regions::iterator at_address(std::uint32_t address) {
        if (const auto* found = by_token.containing(address)) return found->region;
        auto found = regions.upper_bound(address);
        return found == regions.begin() ? regions.end() : std::prev(found);
    }
    Regions::iterator native_overlap(std::uintptr_t pointer, std::size_t bytes) {
        auto result = regions.end();
        by_pointer.overlapping(pointer, bytes, [&](Regions::iterator region) { result = region; return true; });
        return result;
    }
    std::size_t bytes = 0;
    std::uint64_t next = 32;
    // Released token ranges, coalesced, by start and by size; registrations take the
    // smallest that fits before advancing `next`.
    std::map<std::uint64_t, std::uint64_t> free_by_start;
    std::multimap<std::uint64_t, std::uint64_t> free_by_size;
    // Unique across the registry's lifetime, so a cache keyed by a reused token or
    // pointer never mistakes a new source for one it already checked.
    std::uint64_t generations = 0;
    static std::uint64_t next_id() { static std::atomic<std::uint64_t> next{1}; return next.fetch_add(1); }
    std::uint64_t reserve_tokens(std::uint64_t reserved) {
        const auto fit = free_by_size.lower_bound(reserved);
        if (fit == free_by_size.end()) {
            const auto token = next;
            next += reserved;
            return token;
        }
        const auto token = fit->second, size = fit->first;
        free_by_size.erase(fit);
        free_by_start.erase(token);
        if (size > reserved) {
            free_by_start.emplace(token + reserved, size - reserved);
            free_by_size.emplace(size - reserved, token + reserved);
        }
        return token;
    }
    void erase_free(std::map<std::uint64_t, std::uint64_t>::iterator range) {
        const auto sizes = free_by_size.equal_range(range->second);
        for (auto it = sizes.first; it != sizes.second; ++it)
            if (it->second == range->first) { free_by_size.erase(it); break; }
        free_by_start.erase(range);
    }
    void release_tokens(std::uint64_t token, std::uint64_t reserved) {
        if (!reserved) return;
        auto after = free_by_start.lower_bound(token);
        if (after != free_by_start.end() && after->first == token + reserved) {
            reserved += after->second;
            erase_free(after);
        }
        after = free_by_start.lower_bound(token);
        if (after != free_by_start.begin()) {
            const auto before = std::prev(after);
            if (before->first + before->second == token) {
                token = before->first;
                reserved += before->second;
                erase_free(before);
            }
        }
        if (token + reserved == next) {
            next = token;
            return;
        }
        free_by_start.emplace(token, reserved);
        free_by_size.emplace(reserved, token);
    }
    // Owner-thread hook decoding staged commands that may still name a released source.
    std::function<void()> before_release;
    std::vector<std::pair<std::uint32_t, std::size_t>> released_writable;
    std::atomic<NativeError> mutation_error{NativeError::none};
    unsigned reading = 0;
};

NativeSource::NativeSource(std::weak_ptr<SourceRegistry> registry, std::uint32_t token)
    : registry_(std::move(registry)), token_(token) {}
NativeSource::~NativeSource() { reset(); }
NativeSource::NativeSource(NativeSource&& other) noexcept
    : registry_(std::move(other.registry_)), token_(other.token_) { other.token_ = 0; }
NativeSource& NativeSource::operator=(NativeSource&& other) noexcept {
    if (this != &other) {
        reset();
        registry_ = std::move(other.registry_);
        token_ = other.token_;
        other.token_ = 0;
    }
    return *this;
}
void NativeSource::reset() noexcept {
    if (auto registry = registry_.lock()) {
        if (token_ && registry->owner.load(std::memory_order_acquire) == std::this_thread::get_id() && !registry->reading && registry->before_release)
            registry->before_release();
        std::unique_lock<RegistryMutex> lock(registry->mutex);
        const bool need_wait = token_ && registry->decoder.load(std::memory_order_acquire) != std::this_thread::get_id();
        if (need_wait) {
            registry->retiring.fetch_add(1, std::memory_order_seq_cst);
            registry->release_waiters.fetch_add(1, std::memory_order_seq_cst);
            registry->borrows_done.wait(lock, [&] { return registry->borrowers.load(std::memory_order_seq_cst) == 0; });
            registry->release_waiters.fetch_sub(1, std::memory_order_relaxed);
        }
        if (registry->owner.load(std::memory_order_acquire) == std::this_thread::get_id() && registry->reading)
            registry->mutation_error = NativeError::reentrant_call;
        const auto found = registry->regions.find(token_);
        if (found != registry->regions.end()) {
            // Registry bookkeeping is host storage whatever heap the caller allocates from;
            // a game heap may be destroyed while the registry still holds its nodes.
            galaxy::compat::HostAllocationScope host;
            const auto pointer = reinterpret_cast<std::uintptr_t>(found->second.data);
            if (found->second.writable) {
                // Its tokens return to the free list only once the renderer has been told,
                // so a resident copy made through a reused token cannot be released by it.
                // A lost notice only delays freeing a resident copy's GPU texture and keeps
                // the range reserved.
                try { registry->released_writable.emplace_back(found->first, found->second.size); } catch (...) {}
            } else {
                // A failed allocation only keeps the range reserved.
                try { registry->release_tokens(found->first, reserved_tokens(found->second.size)); } catch (...) {}
            }
            registry->shared.erase(pointer);
            registry->by_pointer.erase(pointer, found->second.size);
            registry->by_token.erase(found->first, found->second.size);
            registry->bytes -= found->second.size;
            registry->regions.erase(found);
            registry->removals.fetch_add(1, std::memory_order_release);
        }
        if (need_wait) {
            registry->retiring.fetch_sub(1, std::memory_order_seq_cst);
        }
    }
    token_ = 0;
    registry_.reset();
}

// Staged bytes in order; lists names [offset, offset + size) ranges called as display lists.
struct NativeGx::Job {
    std::vector<std::uint8_t> bytes;
    std::vector<std::pair<std::size_t, std::size_t>> lists;
    std::function<void()> call;
};
struct NativeGx::Impl {
    NativeLimits limits;
    GpuCompletionBackend* completion;
    GXDrawSyncCallback draw_sync = nullptr;
    GXDrawDoneCallback draw_done = nullptr;
    std::shared_ptr<SourceRegistry> registry = std::make_shared<SourceRegistry>();
    EfbClearBackend* clear = nullptr;
    EfbPeekBackend* peek = nullptr;
    EfbBloomBackend* bloom = nullptr;
    bool bloom_open = false;
    EfbPassBackend* passes = nullptr;
    bool offscreen_open = false;
    // set_effect_reuse. reuses: this picture's answer, for the picture counted by reuse_frame.
    std::function<bool()> may_reuse;
    std::uint64_t reuse_frame = ~std::uint64_t{0};
    bool reuses = false;
    // The backend holds one chain. Only a picture with a single, completed
    // chain can supply the next picture's first bloom.
    std::uint64_t bloom_frame = ~std::uint64_t{0};
    const void* bloom_effect = nullptr;
    EfbBloom bloom_parameters;
    bool bloom_per_model = false, bloom_valid = false, bloom_repeats = false;
    // Draw syncs of the picture sync_frame so far.
    std::uint64_t sync_frame = ~std::uint64_t{0};
    unsigned syncs_signaled = 0;
    bool reuse_effects() {
        if (reuse_frame != frame) {
            reuses = frame != 0 && reuse_frame == frame - 1 && !reuses && may_reuse && may_reuse();
            reuse_frame = frame;
        }
        return reuses;
    }
    DisplayCopyBackend* display_copy = nullptr;
    TextureCopyBackend* texture_copy = nullptr;
    struct Framebuffer { std::uint8_t* data; std::size_t capacity; unsigned width=0,height=0; std::size_t stride=0; };
    std::vector<Framebuffer> framebuffers;
    struct ForwardSink final : CommandSink {
        NativeGx& context;
        CommandSink& destination;
        ForwardSink(NativeGx& value, CommandSink& sink) : context(value), destination(sink) {}
        // Runs after every BP write: a failure latched elsewhere only has to stop decoding
        // soon, so these loads need no ordering. The decoder's own failures end it anyway.
        bool failed() const {
            return context.impl_->error.load(std::memory_order_relaxed) != NativeError::none ||
                   context.impl_->registry->mutation_error.load(std::memory_order_relaxed) != NativeError::none;
        }
        bool draw(const State& state, const Draw& command, MemoryReader& memory) override {
            if (context.impl_->job_borrowed) {
                struct DrawFlagScope { bool& active; ~DrawFlagScope() { active = false; } }
                    scope{context.impl_->drawing};
                context.impl_->drawing = true;
                return destination.draw(state, command, memory) && !failed();
            }
            auto& registry = *context.impl_->registry;
            registry.borrow();
            struct DrawScope { bool& active; SourceRegistry& registry; ~DrawScope() { active = false; registry.return_borrow(); } }
                scope{context.impl_->drawing, registry};
            context.impl_->drawing = true;
            return destination.draw(state, command, memory) && !failed();
        }
        bool bp_write(const State& state, std::uint8_t address, std::uint32_t value) override {
            return destination.bp_write(state, address, value) && !failed();
        }
        bool invalidate_vertices() override {
            return destination.invalidate_vertices() && !failed();
        }
    } forward;
    Decoder decoder;
    std::atomic<NativeError> error{NativeError::none};
    struct StartupSource { const void* data; std::size_t size; NativeSource lease; };
    std::vector<StartupSource> startup_sources;
    alignas(8) GXFifoObj startup_fifo{};
    std::array<std::uint16_t,5> poke{};
    GXData cache{};
    GXData saved{};
    // FIFO bytes written since the last decoder submission; decoded at the next
    // operation that observes decoder state or ordering, or when the stage fills.
    // Sized storage; the first staged_used bytes are pending.
    std::vector<std::uint8_t> staged;
    std::size_t staged_used = 0;
    // Worker mode: staged ranges holding copies of unregistered display lists.
    std::vector<std::pair<std::size_t, std::size_t>> staged_lists;
    std::uint8_t* recording = nullptr;
    std::size_t capacity = 0;
    std::size_t recorded = 0;
    bool save_context = false;
    bool dispatching = false;
    bool drawing = false;
    bool job_borrowed = false;
    std::uint64_t job_registry_id = 0;
    std::uint64_t job_removals = 0;
    std::uint64_t job_write_epoch = 0;
    bool resource_callback = false;
    bool texture_initialized = false;
    bool bound = false, forgiving = false;
    // The owner may poll before the decode thread has captured the EFB.
    static constexpr int pending_snapshot = -2;
    using Snapshot = std::atomic<int>;
    struct DeferredSync {
        std::uint16_t token;
        std::shared_ptr<Snapshot> snapshot;
        GXDrawSyncCallback callback;
        std::uint64_t frame;
        unsigned place;
        const void* effect;
    };
    std::deque<DeferredSync> deferred_syncs;
    // Worker mode: staged FIFO bytes and backend operations run in submission order
    // on one decode thread that owns the backends; the owner thread only stages.
    bool threaded = false, stopping = false, worker_started = false;
    std::thread worker;
    std::mutex jobs_mutex;
    std::condition_variable jobs_ready, jobs_done;
    std::deque<NativeGx::Job> jobs;
    std::vector<std::vector<std::uint8_t>> spare;
    std::vector<std::vector<std::pair<std::size_t, std::size_t>>> spare_lists;
    std::uint64_t submitted = 0, completed = 0;
    unsigned jobs_waiters = 0;
    bool worker_waiting = false;
    std::thread::id decode_thread = std::this_thread::get_id();
    std::uint64_t frame = 0; // Display copies so far.
    bool running_syncs = false;
    bool defer_syncs = false;
    int sync_snapshot = -1; // Snapshot of the draw-sync callback running now.
    std::atomic<std::thread::id> thread{std::this_thread::get_id()};
    Impl(NativeGx& memory, CommandSink& sink, NativeLimits value, GpuCompletionBackend* gpu)
        : limits(value), completion(gpu), forward(memory, sink), decoder(memory, forward, value.decoder) {
        cache.vNumNot = 1;
        cache.bpSentNot = 1;
        cache.dlSaveContext = 1;
    }
};

NativeGx::NativeGx(CommandSink& sink, NativeLimits limits, GpuCompletionBackend* completion, EfbClearBackend* clear, DisplayCopyBackend* copy, TextureCopyBackend* texture_copy, EfbPeekBackend* peek)
    : impl_(std::make_unique<Impl>(*this, sink, limits, completion)) {
    impl_->registry->before_release = [this] { if (impl_->threaded) drain(); else submit_staged(); };
    impl_->clear = clear;
    impl_->display_copy = copy;
    impl_->texture_copy = texture_copy;
    impl_->peek = peek;
    if (!limits.max_sources || !limits.max_source_bytes || !limits.max_recording_bytes ||
        limits.token_end <= 32 || limits.token_end > 0x40000000 || (limits.token_end & 31)) {
        fail(NativeError::invalid_source);
    }
}
void NativeGx::clear_efb(int x, int y, int width, int height, std::array<std::uint8_t,4> color) {
    if (!impl_->bound || !enter_sdk() || recording()) throw std::logic_error("invalid EFB clear boundary");
    if (!impl_->clear) throw std::logic_error("native EFB clear backend required");
    galaxy::compat::HostAllocationScope host;
    __GXSetDirtyState();
    if (!finish()) throw std::runtime_error("native GX command stream failed before EFB clear");
    if (impl_->threaded) {
        post([this, x, y, width, height, color] {
            impl_->clear->clear_efb(plan_efb_clear(impl_->decoder.state(), x, y, width, height, color));
        });
        return;
    }
    // Inline rejections throw before the backend is touched.
    const auto plan = plan_efb_clear(impl_->decoder.state(), x, y, width, height, color);
    backend([&] { impl_->clear->clear_efb(plan); }, false);
}
void NativeGx::backend(std::function<void()> call, bool wait) {
    if (impl_->threaded) { if (wait) run_sync(call); else post(std::move(call)); return; }
    close_window();
    impl_->dispatching = true;
    try { call(); } catch (...) { impl_->dispatching = false; fail(NativeError::processing_exception); open_window(); throw; }
    impl_->dispatching = false;
    open_window();
}
void NativeGx::register_framebuffer(void *data, std::size_t capacity) {
    if (!impl_->bound || !enter_sdk() || recording())
        throw std::logic_error("invalid native XFB registration");
    if (!pointer_range(data, capacity) || (reinterpret_cast<std::uintptr_t>(data) & 31) || (capacity & 31) ||
        capacity > 1024 * 1024)
        throw std::invalid_argument("invalid native XFB storage");
    galaxy::compat::HostAllocationScope host;
    const auto pointer = reinterpret_cast<std::uintptr_t>(data);
    for (const auto &f : impl_->framebuffers) {
        if (f.data == data && f.capacity == capacity)
            return;
        const auto base = reinterpret_cast<std::uintptr_t>(f.data);
        if (pointer < base + f.capacity && base < pointer + capacity)
            throw std::invalid_argument("overlapping native XFB storage");
    }
    if (impl_->framebuffers.size() == 3)
        throw std::runtime_error("native XFB buffer limit exceeded");
    impl_->framebuffers.push_back({static_cast<std::uint8_t *>(data), capacity});
}
FramebufferView NativeGx::framebuffer(const void *data) const {
    if (!impl_->bound || impl_->decode_thread != std::this_thread::get_id() || error() != NativeError::none)
        throw std::logic_error("invalid native XFB access");
    for (const auto &f : impl_->framebuffers)
        if (f.data == data && f.width)
            return {{f.data, f.capacity}, f.width, f.height, f.stride};
    throw std::runtime_error("VI framebuffer has no completed native display copy");
}
std::uint32_t NativeGx::peek_efb(std::uint16_t x, std::uint16_t y, const std::uint32_t* output, bool color) {
    if (!impl_->bound || !enter_sdk() || recording())
        throw std::logic_error("invalid native EFB-read boundary");
    if (!output || x >= 640 || y >= 456) throw std::invalid_argument("invalid native EFB-read destination");
    auto* peek = impl_->peek;
    if (!peek) throw std::logic_error("native EFB-read backend required");
    std::uint32_t value = 0;
    // A deferred callback reads its ready snapshot here, not after the decode thread.
    if (impl_->running_syncs && impl_->sync_snapshot >= 0 &&
        (color ? peek->peek_color_snapshot(impl_->sync_snapshot, x, y, value)
               : peek->peek_depth_snapshot(impl_->sync_snapshot, x, y, value))) return value;
    galaxy::compat::HostAllocationScope host;
    __GXSetDirtyState();
    if (!finish()) throw std::runtime_error("native GX stream failed before EFB read");
    backend([&] { value = color ? peek->peek_color(x, y) : peek->peek_depth(x, y); }, true);
    if (error() != NativeError::none) throw std::runtime_error("native EFB read failed");
    return value;
}
void NativeGx::peek_depth(std::uint16_t x, std::uint16_t y, std::uint32_t* output) {
    const auto value = peek_efb(x, y, output, false);
    if (value > 0xffffff) {
        fail(NativeError::processing_exception);
        throw std::runtime_error("EFB-read backend violated native D24 boundary");
    }
    *output = value;
}
void NativeGx::peek_color(std::uint16_t x, std::uint16_t y, std::uint32_t* output) {
    const auto value = peek_efb(x, y, output, true);
    // GXPokeAlphaRead: the stored alpha, or a constant 0x00 or 0xff.
    switch (impl_->poke[4] & 3) {
    case GX_READ_00: *output = value & 0x00ffffff; break;
    case GX_READ_FF: *output = value | 0xff000000; break;
    default: *output = value;
    }
}
void NativeGx::copy_display(void *destination, bool clear) {
    if (!impl_->bound || !enter_sdk() || recording())
        throw std::logic_error("invalid native display-copy boundary");
    run_deferred_syncs();
    if (!impl_->display_copy)
        throw std::logic_error("native display-copy backend required");
    galaxy::compat::HostAllocationScope host;
    auto found = std::find_if(impl_->framebuffers.begin(), impl_->framebuffers.end(),
                              [&](const auto &f) { return f.data == destination; });
    if (found == impl_->framebuffers.end())
        throw std::invalid_argument("unregistered display-copy destination");
    __GXSetDirtyState();
    if (!finish())
        throw std::runtime_error("native GX command stream failed before display copy");
    auto* framebuffer = &*found;
    auto copy = [this, framebuffer](const DisplayCopy& plan) {
        impl_->display_copy->copy_display(plan, framebuffer->data, framebuffer->capacity);
        if (error() != NativeError::none)
            throw std::runtime_error("display-copy backend violated the native GX boundary");
        framebuffer->width = plan.width;
        framebuffer->height = plan.height;
        framebuffer->stride = plan.stride;
    };
    if (impl_->threaded) {
        post([this, framebuffer, copy, clear, source = sdk_data.cpDispSrc, size = sdk_data.cpDispSize,
              stride = sdk_data.cpDispStride, command = sdk_data.cpDisp] {
            const auto plan = plan_display_copy(impl_->decoder.state(), {source, size, stride, command}, clear);
            if (display_copy_bytes(plan) > framebuffer->capacity)
                throw std::invalid_argument("display copy exceeds registered XFB");
            copy(plan);
        });
    } else {
        const auto plan = plan_display_copy(
            impl_->decoder.state(), {sdk_data.cpDispSrc, sdk_data.cpDispSize, sdk_data.cpDispStride, sdk_data.cpDisp}, clear);
        if (display_copy_bytes(plan) > found->capacity)
            throw std::invalid_argument("display copy exceeds registered XFB");
        backend([&] { copy(plan); }, false);
    }
    ++impl_->frame;
}
void NativeGx::copy_texture(void* destination, bool clear) {
    std::unique_lock<RegistryMutex> lock(impl_->registry->mutex);
    if (!impl_->bound || !enter_sdk() || recording())
        throw std::logic_error("invalid native texture-copy boundary");
    if (!impl_->texture_copy) throw std::logic_error("native texture-copy backend required");
    galaxy::compat::HostAllocationScope host;
    const auto address = reinterpret_cast<std::uintptr_t>(destination);
    std::uint8_t* writable = nullptr;
    std::size_t capacity = 0;
    std::uint32_t token = 0;
    // Registered ranges never overlap, so the containing region is the only candidate.
    const auto found = impl_->registry->containing(address);
    if (found != impl_->registry->regions.end() && found->second.writable) {
        const auto offset = address - reinterpret_cast<std::uintptr_t>(found->second.data);
        writable = found->second.writable + offset;
        capacity = found->second.size - offset;
        token = found->first + static_cast<std::uint32_t>(offset);
    }
    if (!writable || (address & 31))
        throw std::invalid_argument("texture-copy destination requires registered writable storage");
    lock.unlock();
    __GXSetDirtyState();
    if (!finish()) throw std::runtime_error("native GX command stream failed before texture copy");
    auto copy = [this, writable, capacity, token](const TextureCopy& plan) {
        release_writable(true);
        impl_->texture_copy->copy_texture_resident(plan, writable, capacity, token);
        if (error() != NativeError::none) throw std::runtime_error("texture-copy backend violated native GX boundary");
    };
    if (impl_->threaded) {
        post([this, copy, capacity, clear, source = sdk_data.cpTexSrc, size = sdk_data.cpTexSize,
              stride = sdk_data.cpTexStride, command = sdk_data.cpTex, depth = sdk_data.cpTexZ != 0] {
            const auto plan = plan_texture_copy(impl_->decoder.state(), {source, size, stride, command, depth}, clear);
            if (texture_copy_bytes(plan) > capacity)
                throw std::invalid_argument("texture copy exceeds registered storage");
            copy(plan);
        });
        return;
    }
    const auto plan = plan_texture_copy(impl_->decoder.state(),
        {sdk_data.cpTexSrc,sdk_data.cpTexSize,sdk_data.cpTexStride,sdk_data.cpTex,sdk_data.cpTexZ != 0},clear);
    if (texture_copy_bytes(plan) > capacity)
        throw std::invalid_argument("texture copy exceeds registered storage");
    // Source mutation stays out of the backend call.
    ++impl_->registry->reading;
    try { backend([&] { copy(plan); }, false); } catch (...) { --impl_->registry->reading; throw; }
    --impl_->registry->reading;
}
void NativeGx::set_bloom_backend(EfbBloomBackend* backend) {
    if (impl_->bloom_open) throw std::logic_error("bloom backend replaced while a bloom is open");
    if (impl_->bloom != backend) impl_->bloom_valid = false;
    impl_->bloom = backend;
}
bool NativeGx::bloom_available() const { return impl_->bloom != nullptr; }
bool NativeGx::bloom_open() const { return impl_->bloom_open; }
void NativeGx::begin_bloom(const void* effect, const EfbBloom& parameters, bool per_model) {
    if (!impl_->bound || !enter_sdk() || recording() || !impl_->bloom || impl_->bloom_open)
        throw std::logic_error("invalid native bloom boundary");
    galaxy::compat::HostAllocationScope host;
    __GXSetDirtyState();
    if (!finish()) throw std::runtime_error("native GX command stream failed before bloom");
    impl_->bloom_open = true;
    const auto& last = impl_->bloom_parameters;
    impl_->bloom_repeats = impl_->reuse_effects() && impl_->bloom_valid &&
        impl_->bloom_frame == impl_->frame - 1 && impl_->bloom_effect == effect &&
        impl_->bloom_per_model == per_model && last.threshold == parameters.threshold &&
        last.level1_weight == parameters.level1_weight && last.level2_weight == parameters.level2_weight &&
        last.level1 == parameters.level1 && last.level2 == parameters.level2;
    impl_->bloom_valid = false;
    impl_->bloom_effect = impl_->bloom_frame == impl_->frame ? nullptr : effect;
    impl_->bloom_frame = impl_->frame;
    if (impl_->bloom_repeats) {
        // The composite applies the current intensity to the retained blur.
        impl_->bloom_parameters.intensity = parameters.intensity;
        return;
    }
    impl_->bloom_per_model = per_model;
    impl_->bloom_parameters = parameters;
    backend([target = impl_->bloom] { target->begin_bloom(); }, false);
}
void NativeGx::end_bloom(const EfbBloom& bloom) {
    if (!impl_->bloom_open || impl_->bloom_effect)
        throw std::logic_error("only an open anonymous bloom takes its parameters at end");
    impl_->bloom_parameters = bloom;
    end_bloom();
}
void NativeGx::end_bloom() {
    if (!impl_->bound || !enter_sdk() || recording() || !impl_->bloom_open)
        throw std::logic_error("invalid native bloom boundary");
    const auto& bloom = impl_->bloom_parameters;
    galaxy::compat::HostAllocationScope host;
    __GXSetDirtyState();
    if (!finish()) throw std::runtime_error("native GX command stream failed before bloom");
    impl_->bloom_open = false;
    if (std::exchange(impl_->bloom_repeats, false)) {
        backend([target = impl_->bloom, intensity = bloom.intensity] { target->repeat_bloom(intensity); }, false);
        return;
    }
    backend([target = impl_->bloom, bloom] { target->end_bloom(bloom); }, false);
    impl_->bloom_valid = impl_->bloom_effect != nullptr;
}
bool NativeGx::bloom_repeats() const { return impl_->bloom_repeats; }
void NativeGx::set_effect_reuse(std::function<bool()> may_reuse) {
    impl_->may_reuse = std::move(may_reuse);
    impl_->reuse_frame = ~std::uint64_t{0};
    impl_->reuses = impl_->bloom_valid = false;
}
void NativeGx::set_pass_backend(EfbPassBackend* backend) { impl_->passes = backend; }
bool NativeGx::fills_by_alpha() const { return impl_->passes && impl_->passes->fills_by_alpha(); }
void NativeGx::pass_call(std::function<void()> call) {
    if (!impl_->bound || !enter_sdk() || recording() || !impl_->passes) throw std::logic_error("invalid native pass boundary");
    galaxy::compat::HostAllocationScope host;
    __GXSetDirtyState();
    if (!finish()) throw std::runtime_error("native GX command stream failed before a native pass");
    backend(std::move(call), false);
}
void NativeGx::fill_by_alpha(const EfbAlphaFill& fill) {
    pass_call([target = impl_->passes, fill] { target->fill_by_alpha(fill); });
}
bool NativeGx::offscreen_available() const { return impl_->passes != nullptr; }
int NativeGx::begin_offscreen(int width, int height) {
    if (impl_->offscreen_open) throw std::logic_error("native offscreen passes do not nest");
    pass_call([target = impl_->passes, width, height] { target->begin_offscreen(width, height); });
    impl_->offscreen_open = true;
    return impl_->passes->offscreen_top(height);
}
void NativeGx::end_offscreen() {
    if (!impl_->offscreen_open) throw std::logic_error("native offscreen pass ended without a begin");
    pass_call([target = impl_->passes] { target->end_offscreen(); });
    impl_->offscreen_open = false;
}
GXDrawSyncCallback NativeGx::set_draw_sync_callback(GXDrawSyncCallback callback) {
    if (!enter_sdk() || recording()) throw std::logic_error("invalid draw-sync callback registration");
    const auto previous = impl_->draw_sync; impl_->draw_sync = callback; return previous;
}
GXDrawDoneCallback NativeGx::set_draw_done_callback(GXDrawDoneCallback callback) {
    if (!enter_sdk() || recording()) throw std::logic_error("invalid draw-done callback registration");
    const auto previous = impl_->draw_done; impl_->draw_done = callback; return previous;
}
void NativeGx::wait_until_gpu_idle() {
    if (!impl_->bound || !enter_sdk() || recording())
        throw std::logic_error(std::string("invalid native GPU completion boundary (") + error_name(error()) +
                               (impl_->bound ? "" : ", unbound") + (recording() ? ", recording" : "") + ")");
    if (!impl_->completion) throw std::logic_error("native GPU completion backend required");
    galaxy::compat::HostAllocationScope platform_allocations;
    GXFlush();
    if (!finish()) throw std::runtime_error("native GX command stream failed before completion");
    // The watchdog guards against hung GPU work. In worker mode queued decoding and
    // shader builds also delay staging and this wait; completing the wait proves
    // progress, and real GPU stalls still fail through the backend's bounded fence waits.
    if (impl_->threaded) abort_requested.store(false, std::memory_order_release);
    if (abort_requested.exchange(false, std::memory_order_acq_rel)) {
        fail(NativeError::processing_exception);
        throw std::runtime_error("native GPU watchdog requested abort before completion");
    }
    backend([this] { impl_->completion->wait_until_idle(); }, true);
    if (error() != NativeError::none) throw std::runtime_error("native GX command stream failed during completion");
    if (impl_->threaded) abort_requested.store(false, std::memory_order_release);
    if (abort_requested.exchange(false, std::memory_order_acq_rel)) {
        fail(NativeError::processing_exception);
        throw std::runtime_error("native GPU watchdog requested abort during completion");
    }
    run_deferred_syncs();
}
void NativeGx::run_deferred_syncs(bool all) {
    if (impl_->defer_syncs || impl_->running_syncs || impl_->deferred_syncs.empty()) return;
    auto& syncs = impl_->deferred_syncs;
    std::size_t count = 0;
    // A sync signaled before this frame's display copy is a frame old at its end. In
    // worker mode GL work runs about a frame behind, so callbacks wait another frame,
    // and a few more while their snapshot is still queued for the GPU, instead of the
    // decode thread waiting for it.
    const std::uint64_t delay = impl_->threaded ? 2 : 1;
    while (count < syncs.size() && (all || syncs[count].frame + delay <= impl_->frame)) {
#ifdef GALAXY_TEST_STAGE
        // On virtual time a callback comes a fixed number of frames later, however long the readback takes.
        if (galaxy::platform::on_test_clock() && impl_->threaded && impl_->peek) {
            drain();
            for (int index = syncs[count].snapshot->load(std::memory_order_acquire); index >= 0 && !impl_->peek->snapshot_ready(index);)
                std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
#endif
        const int snapshot = syncs[count].snapshot->load(std::memory_order_acquire);
        if (!all && impl_->threaded && impl_->frame - syncs[count].frame < 6 && impl_->peek &&
            (snapshot == Impl::pending_snapshot || (snapshot >= 0 && !impl_->peek->snapshot_ready(snapshot)))) break;
        ++count;
    }
    if (!count) return;
    // Snapshot indices of queued syncs are known once the decode thread reached them.
    for (std::size_t i = 0; i < count; ++i) {
        if (syncs[i].snapshot->load(std::memory_order_acquire) == Impl::pending_snapshot) { drain(); break; }
    }
    impl_->running_syncs = true;
    std::vector<int> taken;
    struct Scope { NativeGx& gx; std::size_t count; std::vector<int>& taken; ~Scope() {
        gx.impl_->running_syncs = false;
        gx.impl_->sync_snapshot = -1;
        auto& syncs = gx.impl_->deferred_syncs;
        syncs.erase(syncs.begin(), syncs.begin() + static_cast<std::ptrdiff_t>(count));
        auto* peek = gx.impl_->peek;
        try {
            gx.backend([peek, indices = taken] {
                peek->select_snapshot(-1);
                for (const auto index : indices) peek->release_snapshot(index);
            }, false);
        } catch (...) {}
    } } scope{*this, count, taken};
    // Callbacks see the EFB depth as of their token, one to six frames later than the
    // hardware interrupt: the game only reads these results on later frames.
    for (std::size_t i = 0; i < count; ++i) {
        const auto sync = syncs[i];
        const int snapshot = sync.snapshot->load(std::memory_order_acquire);
        if (snapshot >= 0) taken.push_back(snapshot);
        backend([this, snapshot] { impl_->peek->select_snapshot(snapshot < 0 ? -1 : snapshot); }, false);
        impl_->sync_snapshot = snapshot;
        if (sync.callback) sync.callback(sync.token);
    }
}
void NativeGx::signal_draw_sync(std::uint16_t token, const void* effect) {
    if (impl_->draw_sync && impl_->peek && !impl_->running_syncs) {
        if (!impl_->bound || !enter_sdk() || recording()) throw std::logic_error("invalid native draw-sync boundary");
        galaxy::compat::HostAllocationScope host;
        GXFlush();
        if (!finish()) throw std::runtime_error("native GX command stream failed before draw sync");
        // The previous picture's syncs are still live in worker mode. Some effects
        // alternate callback buffers, so they identify the capture independently of the token.
        if (impl_->sync_frame != impl_->frame) { impl_->sync_frame = impl_->frame; impl_->syncs_signaled = 0; }
        const unsigned place = impl_->syncs_signaled++;
        std::shared_ptr<Impl::Snapshot> previous;
        if (impl_->threaded && impl_->reuse_effects()) {
            const auto& syncs = impl_->deferred_syncs;
            const auto last = std::find_if(syncs.rbegin(), syncs.rend(), [&](const auto& s) {
                return s.frame == impl_->frame - 1 && s.place == place && s.callback == impl_->draw_sync &&
                       s.effect == effect && (effect || s.token == token);
            });
            if (last != syncs.rend()) previous = last->snapshot;
        }
        auto snapshot = std::make_shared<Impl::Snapshot>(Impl::pending_snapshot);
        auto take = [peek = impl_->peek, snapshot, previous = std::move(previous)] {
            // FIFO order resolves even a pending capture before this job. A failed
            // capture gets a new attempt without changing the older callback's result.
            int index = previous ? previous->load(std::memory_order_acquire) : -1;
            if (index >= 0) peek->retain_snapshot(index);
            else index = peek->snapshot_efb();
            snapshot->store(index, std::memory_order_release);
        };
        backend(take, false);
        if (!impl_->threaded && snapshot->load(std::memory_order_acquire) < 0) {
            // Every snapshot is still pending: deliver them now, then retry once.
            run_deferred_syncs(true);
            backend(take, false);
        }
        // A worker-side exhausted pool (-1) delivers the callback against the live EFB.
        if (impl_->threaded || snapshot->load(std::memory_order_acquire) >= 0) {
            impl_->deferred_syncs.push_back({token, std::move(snapshot), impl_->draw_sync, impl_->frame, place, effect});
            return;
        }
    }
    wait_until_gpu_idle();
    if (impl_->draw_sync) impl_->draw_sync(token);
}
void NativeGx::signal_draw_done() {
    wait_until_gpu_idle();
    if (impl_->draw_done) impl_->draw_done();
}
void NativeGx::complete_draw_syncs() {
    wait_until_gpu_idle();
    run_deferred_syncs(true);
    impl_->reuse_frame = ~std::uint64_t{0};
    impl_->reuses = impl_->bloom_valid = false;
}
NativeGx::~NativeGx() {
    if (impl_->bound) std::abort();
    // Leases released during teardown have no staged commands left to protect.
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    impl_->registry->before_release = nullptr;
}
namespace {
void report_stack() noexcept {
    void* frames[16];
    backtrace_symbols_fd(frames, backtrace(frames, 16), 2);
}
// The first failure's cause, for player logs: later errors only report the latched state.
void report_failure(const char* message) noexcept {
    static std::atomic<bool> reported{false};
    if (reported.exchange(true)) return;
    std::fprintf(stderr, "GX command stream failed: %s\n", message);
    report_stack();
}
void report_ignored(NativeError error) noexcept {
    static std::atomic<unsigned> reported{0};
    const unsigned bit = 1u << unsigned(error);
    if (reported.fetch_or(bit) & bit) return;
    std::fprintf(stderr, "GX: ignored %s\n", error_name(error));
    report_stack();
}
} // namespace
void NativeGx::fail(NativeError error) noexcept {
    // Earlier staged commands fail first, as they would have when written.
    if (this->error() == NativeError::none && !impl_->dispatching && !impl_->threaded &&
        std::this_thread::get_id() == impl_->thread.load(std::memory_order_acquire)) submit_staged();
    if (this->error() != NativeError::none) return;
    if (impl_->forgiving && (error == NativeError::invalid_source || error == NativeError::missing_source ||
                             error == NativeError::wrong_encoding)) {
        report_ignored(error);
        return;
    }
    auto none = NativeError::none;
    if (impl_->error.compare_exchange_strong(none, error)) {
        if (bound_context == this) close_window();
        report_failure(error_name(error));
    }
}
void NativeGx::forgive_bad_sources() noexcept { impl_->forgiving = true; }
NativeError NativeGx::error() const {
    const auto latched = impl_->error.load(std::memory_order_acquire);
    if (latched != NativeError::none) return latched;
    const auto mutation = impl_->registry->mutation_error.load(std::memory_order_acquire);
    if (mutation != NativeError::none) return mutation;
    // The decode thread latches decoder failures into error itself; without it the
    // decoder belongs to the owner, and loading threads see only latched failures.
    if (impl_->threaded || std::this_thread::get_id() != impl_->thread.load(std::memory_order_acquire)) return NativeError::none;
    if (impl_->decoder.status().error == Error::processing_exception) return NativeError::processing_exception;
    return impl_->decoder.status() ? NativeError::none : NativeError::decoder_failure;
}
bool NativeGx::fast_no_error() const noexcept {
    if (impl_->error.load(std::memory_order_relaxed) != NativeError::none ||
        impl_->registry->mutation_error.load(std::memory_order_relaxed) != NativeError::none)
        return false;
    if (!impl_->threaded && std::this_thread::get_id() == impl_->thread.load(std::memory_order_acquire) &&
        !impl_->decoder.status())
        return false;
    return true;
}
const Status& NativeGx::decoder_status() const {
    if (impl_->threaded) const_cast<NativeGx*>(this)->drain();
    return impl_->decoder.status();
}
// Observing decoder state first decodes the staged bytes it depends on.
const State& NativeGx::state() const {
    auto* self = const_cast<NativeGx*>(this);
    if (impl_->threaded) self->drain(); else self->submit_staged();
    return impl_->decoder.state();
}
std::size_t NativeGx::source_count() const {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    return impl_->registry->regions.size();
}
std::size_t NativeGx::source_bytes() const {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    return impl_->registry->bytes;
}
bool NativeGx::recording() const { return impl_->recording != nullptr; }

std::uint64_t NativeGx::registry_id() const noexcept {
    return impl_->registry->id;
}

std::uint64_t bound_source_registry_id() noexcept {
    auto* ctx = bound_context ? bound_context : process_context.load(std::memory_order_acquire);
    if (!ctx || !ctx->fast_no_error()) return 0;
    return ctx->registry_id();
}

NativeSource NativeGx::register_source(const void* source, std::size_t bytes, SourceEncoding encoding) {
    return register_source_impl(source, bytes, encoding, true);
}

NativeSource NativeGx::register_source_impl(const void* source, std::size_t bytes, SourceEncoding encoding, bool track_cpu_writes) {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    galaxy::compat::HostAllocationScope platform_allocations;
    if (error() != NativeError::none) return {};
    auto& registry = *impl_->registry;
    // Reentrancy is owner-thread state; loading threads only need a healthy context.
    if (std::this_thread::get_id() == impl_->thread.load(std::memory_order_acquire) && (impl_->dispatching || registry.reading)) {
        fail(NativeError::reentrant_call); return {};
    }
    const auto unit = encoding == SourceEncoding::native_u16 ? 2u :
        (encoding == SourceEncoding::native_u32 || encoding == SourceEncoding::native_f32 ? 4u : 1u);
    if (!pointer_range(source, bytes) || bytes % unit ||
        (encoding != SourceEncoding::canonical_big_endian && encoding != SourceEncoding::native_u16 &&
         encoding != SourceEncoding::native_u32 && encoding != SourceEncoding::native_f32)) {
        fail(NativeError::invalid_source); return {};
    }
    const auto begin = reinterpret_cast<std::uintptr_t>(source);
    const auto overlap = registry.native_overlap(begin, bytes);
    if (overlap != registry.regions.end()) {
        fail(NativeError::overlapping_source); return {};
    }
    if (registry.regions.size() >= impl_->limits.max_sources ||
        bytes > impl_->limits.max_source_bytes - registry.bytes) {
        fail(NativeError::source_limit); return {};
    }
    if (bytes > impl_->limits.token_end) { fail(NativeError::token_exhausted); return {}; }
    const auto reserved = reserved_tokens(bytes);
    const bool fits = registry.free_by_size.lower_bound(reserved) != registry.free_by_size.end() ||
                      reserved <= impl_->limits.token_end - registry.next;
    if (!fits) { fail(NativeError::token_exhausted); return {}; }
    const auto token = static_cast<std::uint32_t>(registry.reserve_tokens(reserved));
    try {
        const auto region = registry.regions.emplace(token, SourceRegistry::Region{
            static_cast<const std::uint8_t*>(source), bytes, encoding, nullptr, ++registry.generations, track_cpu_writes}).first;
        try {
            registry.by_pointer.insert(begin, bytes, region);
            try { registry.by_token.insert(token, bytes, region); }
            catch (...) { registry.by_pointer.erase(begin, bytes); throw; }
        } catch (...) { registry.regions.erase(region); throw; }
    } catch (...) {
        registry.release_tokens(token, reserved);
        fail(NativeError::processing_exception);
        throw;
    }
    registry.bytes += bytes;
    registry.additions.fetch_add(1, std::memory_order_release);
    return NativeSource(impl_->registry, token);
}

NativeSource NativeGx::register_texture_storage(void* data, std::size_t bytes) {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    if (!pointer_range(data,bytes) || (reinterpret_cast<std::uintptr_t>(data) & 31) || (bytes & 31)) {
        fail(NativeError::invalid_source); return {};
    }
    auto lease = register_source(data,bytes,SourceEncoding::canonical_big_endian);
    if (lease) impl_->registry->regions.at(lease.token()).writable = static_cast<std::uint8_t*>(data);
    return lease;
}

std::shared_ptr<const NativeSource> NativeGx::share_source(const void* data, std::size_t bytes, SourceEncoding encoding) {
    return share_source_impl(data, bytes, encoding, true);
}

std::shared_ptr<const NativeSource> NativeGx::share_untracked_source(const void* data, std::size_t bytes, SourceEncoding encoding) {
    return share_source_impl(data, bytes, encoding, false);
}

std::shared_ptr<const NativeSource> NativeGx::share_source_impl(const void* data, std::size_t bytes, SourceEncoding encoding, bool track_cpu_writes) {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    galaxy::compat::HostAllocationScope allocations;
    if (error() != NativeError::none) return {};
    if (std::this_thread::get_id() == impl_->thread.load(std::memory_order_acquire) && (impl_->dispatching || impl_->registry->reading)) {
        fail(NativeError::reentrant_call); return {};
    }
    const auto key = reinterpret_cast<std::uintptr_t>(data);
    const auto found = impl_->registry->shared.find(key);
    if (found != impl_->registry->shared.end()) if (auto lease = found->second.lock()) {
        const auto region = impl_->registry->at_address(lease->token());
        if (region != impl_->registry->regions.end() && region->first == lease->token() &&
            bytes <= region->second.size && region->second.encoding == encoding) {
            if (track_cpu_writes && !region->second.track_cpu_writes) {
                region->second.track_cpu_writes = true;
                impl_->registry->additions.fetch_add(1, std::memory_order_release);
            }
            return lease;
        }
        fail(NativeError::overlapping_source); return {};
    }
    auto lease = register_source_impl(data, bytes, encoding, track_cpu_writes);
    if (!lease) return {};
    auto result = std::make_shared<NativeSource>(std::move(lease));
    impl_->registry->shared.emplace(key, result);
    return result;
}
namespace {
struct DecodeViewCache {
    struct Entry {
        const std::uint8_t* data = nullptr;
        std::uint32_t token_begin = 0;
        std::uint32_t size = 0;
    };
    std::uint64_t registry = 0, removals = 0;
    Entry mru[2]{};
    std::array<Entry, 512> entries{};
    static std::size_t slot(std::uint32_t address) noexcept {
        return ((address >> 5) ^ (address >> 14)) & 511u;
    }
};
thread_local DecodeViewCache decode_view_cache;

struct DecodeArrayCache {
    struct Entry {
        const std::uint8_t* data = nullptr;
        std::uint64_t generation = 0;
        std::uint32_t token_begin = 0;
        std::uint32_t size_and_unit = 0;
        std::uint32_t size() const noexcept { return size_and_unit & 0x3FFFFFFFu; }
        std::uint8_t unit() const noexcept {
            const auto code = size_and_unit >> 30;
            return static_cast<std::uint8_t>(code ? (code << 1) : 0u);
        }
        static std::uint32_t pack(std::size_t size, unsigned unit) noexcept {
            const std::uint32_t code = unit == 0 ? 0u : (unit == 2 ? 1u : 2u);
            return static_cast<std::uint32_t>(size) | (code << 30);
        }
    };
    std::uint64_t registry = 0, removals = 0, write_epoch = 0;
    Entry mru[2]{};
    std::array<Entry, 256> entries{};
    static std::size_t slot(std::uint32_t address) noexcept {
        return ((address >> 5) ^ (address >> 13)) & 255u;
    }
};
thread_local DecodeArrayCache decode_array_cache;

struct DecodeCopyCache {
    struct Entry {
        const std::uint8_t* data = nullptr;
        std::uint32_t token_begin = 0;
        std::uint32_t size_and_enc = 0;
        std::uint32_t size() const noexcept { return size_and_enc & 0x3FFFFFFFu; }
        SourceEncoding encoding() const noexcept { return static_cast<SourceEncoding>(size_and_enc >> 30); }
        static std::uint32_t pack(std::size_t size, SourceEncoding enc) noexcept {
            return static_cast<std::uint32_t>(size) | (static_cast<std::uint32_t>(enc) << 30);
        }
    };
    std::uint64_t registry = 0, removals = 0;
    Entry mru[2]{};
    std::array<Entry, 256> entries{};
    static std::size_t slot(std::uint32_t address) noexcept {
        return ((address >> 5) ^ (address >> 13)) & 255u;
    }
};
thread_local DecodeCopyCache decode_copy_cache;

struct DecodeGenCache {
    struct Entry {
        std::uintptr_t begin = 0, end = 0;
        std::uint64_t generation = 0;
    };
    std::uint64_t registry = 0, removals = 0, write_epoch = 0;
    Entry mru[2]{};
    std::array<Entry, 256> entries{};
    static std::size_t slot(std::uintptr_t pointer) noexcept {
        return ((pointer >> 5) ^ (pointer >> 13)) & 255u;
    }
};
thread_local DecodeGenCache decode_gen_cache;

void copy_from_region(const std::uint8_t* data, std::size_t offset,
                      SourceEncoding encoding, std::uint8_t* output, std::size_t bytes) noexcept {
    if (!bytes) return;
    if (encoding == SourceEncoding::canonical_big_endian) {
        std::memcpy(output, data + offset, bytes);
        return;
    }
    const auto unit = encoding == SourceEncoding::native_u16 ? 2u : 4u;
    static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "native words are serialized by byte swap");
    if (unit == 4 && ((offset | bytes) & 3u) == 0) {
        const std::uint8_t* src = data + offset;
        std::size_t i = 0;
#if defined(__aarch64__)
        for (; i + 16 <= bytes; i += 16) {
            vst1q_u8(output + i, vrev32q_u8(vld1q_u8(src + i)));
        }
#endif
        for (; i < bytes; i += 4) {
            std::uint32_t word;
            std::memcpy(&word, src + i, 4);
            word = __builtin_bswap32(word);
            std::memcpy(output + i, &word, 4);
        }
        return;
    }
    std::size_t i = 0;
    const auto copy_byte = [&] {
        const auto position = offset + i;
        const auto start = position - position % unit;
        std::uint32_t word;
        if (unit == 2) {
            std::uint16_t short_word;
            std::memcpy(&short_word, data + start, 2);
            word = short_word;
        } else {
            std::memcpy(&word, data + start, 4);
        }
        output[i++] = static_cast<std::uint8_t>(word >> (8 * (unit - 1 - position % unit)));
    };
    while (i < bytes && (offset + i) % unit) copy_byte();
    if (unit == 2) {
        for (; bytes - i >= 2; i += 2) {
            std::uint16_t word;
            std::memcpy(&word, data + offset + i, 2);
            output[i] = static_cast<std::uint8_t>(word >> 8);
            output[i + 1] = static_cast<std::uint8_t>(word);
        }
    } else {
        for (; bytes - i >= 4; i += 4) {
            std::uint32_t word;
            std::memcpy(&word, data + offset + i, 4);
            word = __builtin_bswap32(word);
            std::memcpy(output + i, &word, 4);
        }
    }
    while (i < bytes) copy_byte();
}
} // namespace

ByteView NativeGx::view(std::uint32_t address, std::size_t bytes) {
    auto& registry = *impl_->registry;
    const auto try_view_cache = [&](std::uint64_t reg_id, std::uint64_t removals, ByteView& out) noexcept -> bool {
        if (decode_view_cache.registry != reg_id || decode_view_cache.removals != removals) return false;
        const auto match = [&](const DecodeViewCache::Entry& e) noexcept -> bool {
            if (!e.data || address < e.token_begin) return false;
            const auto offset = std::size_t{address - e.token_begin};
            if (offset > e.size || bytes > e.size - offset) return false;
            out = {e.data + offset, bytes};
            return true;
        };
        if (match(decode_view_cache.mru[0]) || match(decode_view_cache.mru[1])) return true;
        const auto& hit = decode_view_cache.entries[DecodeViewCache::slot(address)];
        if (match(hit)) {
            decode_view_cache.mru[1] = decode_view_cache.mru[0];
            decode_view_cache.mru[0] = hit;
            return true;
        }
        return false;
    };
    if (impl_->job_borrowed) {
        if (impl_->error.load(std::memory_order_relaxed) == NativeError::none &&
            registry.mutation_error.load(std::memory_order_relaxed) == NativeError::none) {
            ByteView out;
            if (try_view_cache(impl_->job_registry_id, impl_->job_removals, out)) return out;
        }
    } else if (decode_thread_gx == this && impl_->drawing &&
               impl_->error.load(std::memory_order_acquire) == NativeError::none &&
               registry.mutation_error.load(std::memory_order_acquire) == NativeError::none &&
               registry.retiring.load(std::memory_order_seq_cst) == 0) {
        const auto removals = registry.removals.load(std::memory_order_acquire);
        ByteView out;
        if (try_view_cache(registry.id, removals, out)) return out;
    }
    std::lock_guard<RegistryMutex> lock(registry.mutex);
    if (error() != NativeError::none) return {};
    const auto found = registry.at_address(address);
    if (found == registry.regions.end()) return {};
    const auto& region = found->second;
    const auto offset = std::size_t{address - found->first};
    if (region.encoding != SourceEncoding::canonical_big_endian ||
        offset > region.size || bytes > region.size - offset) return {};
    if (decode_thread_gx == this && (impl_->job_borrowed || registry.retiring.load(std::memory_order_relaxed) == 0)) {
        const auto cur_removals = impl_->job_borrowed ? impl_->job_removals : registry.removals.load(std::memory_order_relaxed);
        if (decode_view_cache.registry != registry.id || decode_view_cache.removals != cur_removals) {
            decode_view_cache.registry = registry.id;
            decode_view_cache.removals = cur_removals;
            decode_view_cache.mru[0] = {};
            decode_view_cache.mru[1] = {};
            decode_view_cache.entries.fill({});
        }
        const DecodeViewCache::Entry entry{
            region.data, found->first, static_cast<std::uint32_t>(region.size)};
        decode_view_cache.entries[DecodeViewCache::slot(address)] = entry;
        if (decode_view_cache.mru[0].token_begin != found->first) {
            decode_view_cache.mru[1] = decode_view_cache.mru[0];
            decode_view_cache.mru[0] = entry;
        }
    }
    return {region.data + offset, bytes};
}

MemoryArrayView NativeGx::array_view(std::uint32_t address) {
    auto& registry = *impl_->registry;
    const auto try_array_cache = [&](std::uint64_t reg_id, std::uint64_t removals, std::uint64_t epoch,
                                     MemoryArrayView& out) noexcept -> bool {
        if (decode_array_cache.registry != reg_id ||
            decode_array_cache.removals != removals ||
            decode_array_cache.write_epoch != epoch) return false;
        const auto match = [&](const DecodeArrayCache::Entry& e) noexcept -> bool {
            if (!e.data || address < e.token_begin) return false;
            const auto offset = std::size_t{address - e.token_begin};
            const auto sz = std::size_t{e.size()};
            const auto unit = e.unit();
            if (offset >= sz || (unit && offset % unit != 0)) return false;
            out = MemoryArrayView{{e.data + offset, sz - offset}, unit};
            out.generation = e.generation;
            return true;
        };
        if (match(decode_array_cache.mru[0]) || match(decode_array_cache.mru[1])) return true;
        const auto& hit = decode_array_cache.entries[DecodeArrayCache::slot(address)];
        if (match(hit)) {
            decode_array_cache.mru[1] = decode_array_cache.mru[0];
            decode_array_cache.mru[0] = hit;
            return true;
        }
        return false;
    };
    if (impl_->job_borrowed && impl_->drawing) {
        if (impl_->error.load(std::memory_order_relaxed) == NativeError::none &&
            registry.mutation_error.load(std::memory_order_relaxed) == NativeError::none) {
            MemoryArrayView array;
            if (try_array_cache(impl_->job_registry_id, impl_->job_removals, impl_->job_write_epoch, array)) {
                return array;
            }
        }
    } else if (decode_thread_gx == this && impl_->drawing &&
               impl_->error.load(std::memory_order_acquire) == NativeError::none &&
               registry.mutation_error.load(std::memory_order_acquire) == NativeError::none &&
               registry.retiring.load(std::memory_order_seq_cst) == 0) {
        const auto removals = registry.removals.load(std::memory_order_acquire);
        const auto epoch = registry.write_epoch.load(std::memory_order_acquire);
        MemoryArrayView array;
        if (try_array_cache(registry.id, removals, epoch, array)) {
            return array;
        }
    }
    std::lock_guard<RegistryMutex> lock(registry.mutex);
    if (error() != NativeError::none || !impl_->drawing ||
        impl_->decode_thread != std::this_thread::get_id()) return {};
    const auto found = registry.at_address(address);
    if (found == registry.regions.end()) return {};
    const auto& region = found->second;
    const auto offset = std::size_t{address - found->first};
    const auto unit = region.encoding == SourceEncoding::canonical_big_endian ? 0u :
        region.encoding == SourceEncoding::native_u16 ? 2u : 4u;
    if (offset >= region.size || (unit && offset % unit)) return {};
    if (decode_thread_gx == this && region.size <= 0x3FFFFFFFu &&
        (impl_->job_borrowed || registry.retiring.load(std::memory_order_relaxed) == 0)) {
        const auto cur_removals = impl_->job_borrowed ? impl_->job_removals : registry.removals.load(std::memory_order_relaxed);
        const auto cur_epoch = impl_->job_borrowed ? impl_->job_write_epoch : registry.write_epoch.load(std::memory_order_relaxed);
        if (decode_array_cache.registry != registry.id ||
            decode_array_cache.removals != cur_removals ||
            decode_array_cache.write_epoch != cur_epoch) {
            decode_array_cache.registry = registry.id;
            decode_array_cache.removals = cur_removals;
            decode_array_cache.write_epoch = cur_epoch;
            decode_array_cache.mru[0] = {};
            decode_array_cache.mru[1] = {};
            decode_array_cache.entries.fill({});
        }
        const DecodeArrayCache::Entry entry{
            region.data, region.generation, found->first, DecodeArrayCache::Entry::pack(region.size, unit)};
        decode_array_cache.entries[DecodeArrayCache::slot(address)] = entry;
        if (decode_array_cache.mru[0].token_begin != found->first) {
            decode_array_cache.mru[1] = decode_array_cache.mru[0];
            decode_array_cache.mru[0] = entry;
        }
    }
    // ForwardSink or run_job holds a borrow until the draw callback returns.
    MemoryArrayView array{{region.data + offset, region.size - offset}, static_cast<std::uint8_t>(unit)};
    array.generation = region.generation;
    return array;
}
ByteView NativeGx::begin_borrow(std::uint32_t address, std::size_t bytes) {
    auto& registry = *impl_->registry;
    const auto try_view_cache = [&](std::uint64_t reg_id, std::uint64_t removals, ByteView& out) noexcept -> bool {
        if (decode_view_cache.registry != reg_id || decode_view_cache.removals != removals) return false;
        const auto match = [&](const DecodeViewCache::Entry& e) noexcept -> bool {
            if (!e.data || address < e.token_begin) return false;
            const auto offset = std::size_t{address - e.token_begin};
            if (offset > e.size || bytes > e.size - offset) return false;
            out = {e.data + offset, bytes};
            return true;
        };
        if (match(decode_view_cache.mru[0]) || match(decode_view_cache.mru[1])) return true;
        const auto& hit = decode_view_cache.entries[DecodeViewCache::slot(address)];
        if (match(hit)) {
            decode_view_cache.mru[1] = decode_view_cache.mru[0];
            decode_view_cache.mru[0] = hit;
            return true;
        }
        return false;
    };
    if (impl_->job_borrowed) {
        if (impl_->error.load(std::memory_order_relaxed) == NativeError::none &&
            registry.mutation_error.load(std::memory_order_relaxed) == NativeError::none) {
            ByteView out;
            if (try_view_cache(impl_->job_registry_id, impl_->job_removals, out)) return out;
        }
    } else if (decode_thread_gx == this &&
               impl_->error.load(std::memory_order_acquire) == NativeError::none &&
               registry.mutation_error.load(std::memory_order_acquire) == NativeError::none) {
        registry.borrowers.fetch_add(1, std::memory_order_seq_cst);
        if (registry.retiring.load(std::memory_order_seq_cst) == 0) {
            const auto removals = registry.removals.load(std::memory_order_acquire);
            ByteView out;
            if (try_view_cache(registry.id, removals, out)) return out;
        }
        registry.return_borrow();
    }
    std::lock_guard<RegistryMutex> lock(registry.mutex);
    if (error() != NativeError::none) return {};
    const auto found = registry.at_address(address);
    if (found == registry.regions.end()) return {};
    const auto& region = found->second;
    const auto offset = std::size_t{address - found->first};
    if (region.encoding != SourceEncoding::canonical_big_endian ||
        offset > region.size || bytes > region.size - offset) return {};
    if (decode_thread_gx == this && (impl_->job_borrowed || registry.retiring.load(std::memory_order_relaxed) == 0)) {
        const auto cur_removals = impl_->job_borrowed ? impl_->job_removals : registry.removals.load(std::memory_order_relaxed);
        if (decode_view_cache.registry != registry.id || decode_view_cache.removals != cur_removals) {
            decode_view_cache.registry = registry.id;
            decode_view_cache.removals = cur_removals;
            decode_view_cache.mru[0] = {};
            decode_view_cache.mru[1] = {};
            decode_view_cache.entries.fill({});
        }
        const DecodeViewCache::Entry entry{
            region.data, found->first, static_cast<std::uint32_t>(region.size)};
        decode_view_cache.entries[DecodeViewCache::slot(address)] = entry;
        if (decode_view_cache.mru[0].token_begin != found->first) {
            decode_view_cache.mru[1] = decode_view_cache.mru[0];
            decode_view_cache.mru[0] = entry;
        }
    }
    if (!impl_->job_borrowed) {
        registry.borrowers.fetch_add(1, std::memory_order_seq_cst);
    }
    return {region.data + offset, bytes};
}
void NativeGx::end_borrow() {
    if (impl_->job_borrowed) return;
    impl_->registry->return_borrow();
}
std::uint64_t NativeGx::source_generation(const void* data) {
    auto& registry = *impl_->registry;
    const auto pointer = reinterpret_cast<std::uintptr_t>(data);
    const auto try_gen_cache = [&](std::uint64_t reg_id, std::uint64_t removals, std::uint64_t epoch,
                                   std::uint64_t& out) noexcept -> bool {
        if (decode_gen_cache.registry != reg_id ||
            decode_gen_cache.removals != removals ||
            decode_gen_cache.write_epoch != epoch) return false;
        const auto match = [&](const DecodeGenCache::Entry& e) noexcept -> bool {
            if (!e.generation || pointer < e.begin || pointer >= e.end) return false;
            out = e.generation;
            return true;
        };
        if (match(decode_gen_cache.mru[0]) || match(decode_gen_cache.mru[1])) return true;
        const auto& hit = decode_gen_cache.entries[DecodeGenCache::slot(pointer)];
        if (match(hit)) {
            decode_gen_cache.mru[1] = decode_gen_cache.mru[0];
            decode_gen_cache.mru[0] = hit;
            return true;
        }
        return false;
    };
    if (impl_->job_borrowed) {
        std::uint64_t gen = 0;
        if (try_gen_cache(impl_->job_registry_id, impl_->job_removals, impl_->job_write_epoch, gen)) {
            return gen;
        }
    } else if (decode_thread_gx == this && impl_->drawing &&
               registry.retiring.load(std::memory_order_seq_cst) == 0) {
        const auto removals = registry.removals.load(std::memory_order_acquire);
        const auto epoch = registry.write_epoch.load(std::memory_order_acquire);
        std::uint64_t gen = 0;
        if (try_gen_cache(registry.id, removals, epoch, gen)) {
            return gen;
        }
    }
    std::lock_guard<RegistryMutex> lock(registry.mutex);
    const auto found = registry.containing(pointer);
    if (found == registry.regions.end()) return 0;
    const auto generation = found->second.generation;
    if (decode_thread_gx == this && (impl_->job_borrowed || registry.retiring.load(std::memory_order_relaxed) == 0)) {
        const auto cur_removals = impl_->job_borrowed ? impl_->job_removals : registry.removals.load(std::memory_order_relaxed);
        const auto cur_epoch = impl_->job_borrowed ? impl_->job_write_epoch : registry.write_epoch.load(std::memory_order_relaxed);
        if (decode_gen_cache.registry != registry.id ||
            decode_gen_cache.removals != cur_removals ||
            decode_gen_cache.write_epoch != cur_epoch) {
            decode_gen_cache.registry = registry.id;
            decode_gen_cache.removals = cur_removals;
            decode_gen_cache.write_epoch = cur_epoch;
            decode_gen_cache.mru[0] = {};
            decode_gen_cache.mru[1] = {};
            decode_gen_cache.entries.fill({});
        }
        const auto base = reinterpret_cast<std::uintptr_t>(found->second.data);
        const DecodeGenCache::Entry entry{base, base + found->second.size, generation};
        decode_gen_cache.entries[DecodeGenCache::slot(pointer)] = entry;
        if (decode_gen_cache.mru[0].begin != base) {
            decode_gen_cache.mru[1] = decode_gen_cache.mru[0];
            decode_gen_cache.mru[0] = entry;
        }
    }
    return generation;
}
namespace {
struct ThreadWriteCache {
    struct Range { std::uintptr_t begin = 0, end = 0; };
    std::uint64_t registry = 0, additions = 0;
    std::array<std::uintptr_t, 256> clean_chunks{};
    std::array<Range, 64> clean_ranges{};
};
thread_local ThreadWriteCache write_cache;

struct TokenPtrCache {
    struct Entry { std::uint32_t token_begin = 0; std::size_t size = 0; const std::uint8_t* data = nullptr; };
    std::uint64_t registry = 0, removals = 0;
    std::array<Entry, 256> entries{};
};
thread_local TokenPtrCache token_ptr_cache;

struct AddrTokenCache {
    struct Entry { std::uintptr_t begin = 0, end = 0; std::uint32_t token = 0; };
    std::uint64_t registry = 0, removals = 0;
    std::array<Entry, 128> entries{};
};
thread_local AddrTokenCache addr_token_cache;

struct StartupCache {
    struct Entry { const void* data = nullptr; std::size_t size = 0; };
    std::uint64_t registry = 0;
    unsigned count = 0;
    std::array<Entry, 16> entries{};
};
thread_local StartupCache startup_cache;
} // namespace

void NativeGx::note_cpu_write(const void* data, std::size_t bytes) {
    if (!pointer_range(data, bytes)) return;
    auto& registry = *impl_->registry;
    const auto begin = reinterpret_cast<std::uintptr_t>(data);
    const auto first_chunk = begin >> 12;
    const auto last_chunk = (begin + bytes - 1) >> 12;
    const auto additions = registry.additions.load(std::memory_order_acquire);
    if (write_cache.registry == registry.id && write_cache.additions == additions) {
        if (first_chunk == last_chunk) {
            if (write_cache.clean_chunks[first_chunk & 255] == first_chunk) return;
        } else if (last_chunk == first_chunk + 1) {
            if (write_cache.clean_chunks[first_chunk & 255] == first_chunk &&
                write_cache.clean_chunks[last_chunk & 255] == last_chunk) return;
        }
        const auto& rh = write_cache.clean_ranges[(begin >> 5) & 63];
        if (begin >= rh.begin && begin + bytes <= rh.end) return;
    }

    std::lock_guard<RegistryMutex> lock(registry.mutex);
    bool any_tracked = false;
    registry.by_pointer.overlapping(begin, bytes, [&](SourceRegistry::Regions::iterator region) {
        if (region->second.track_cpu_writes) {
            region->second.generation = ++registry.generations;
            any_tracked = true;
        }
        return false;
    });
    if (any_tracked) {
        registry.write_epoch.fetch_add(1, std::memory_order_release);
    } else {
        const auto cur_additions = registry.additions.load(std::memory_order_relaxed);
        if (write_cache.registry != registry.id || write_cache.additions != cur_additions) {
            write_cache.registry = registry.id;
            write_cache.additions = cur_additions;
            write_cache.clean_chunks.fill(~std::uintptr_t{0});
            write_cache.clean_ranges.fill({0, 0});
        }
        bool all_chunks_clean = (last_chunk - first_chunk <= 1);
        if (all_chunks_clean) {
            for (auto c = first_chunk; c <= last_chunk; ++c) {
                bool chunk_has_tracked = false;
                registry.by_pointer.overlapping(c << 12, 4096, [&](SourceRegistry::Regions::iterator region) {
                    if (region->second.track_cpu_writes) {
                        chunk_has_tracked = true;
                        return true;
                    }
                    return false;
                });
                if (!chunk_has_tracked) {
                    write_cache.clean_chunks[c & 255] = c;
                } else {
                    all_chunks_clean = false;
                }
            }
        }
        if (!all_chunks_clean) {
            write_cache.clean_ranges[(begin >> 5) & 63] = {begin, begin + bytes};
        }
    }
}

bool NativeGx::copy(std::uint32_t address, std::uint8_t* output, std::size_t bytes) {
    auto& registry = *impl_->registry;
    if (impl_->job_borrowed) {
        if (bytes && !output) return false;
        if (impl_->error.load(std::memory_order_relaxed) == NativeError::none &&
            registry.mutation_error.load(std::memory_order_relaxed) == NativeError::none) {
            if (decode_copy_cache.registry == impl_->job_registry_id &&
                decode_copy_cache.removals == impl_->job_removals) {
                const auto try_entry = [&](const DecodeCopyCache::Entry& e) noexcept -> bool {
                    if (!e.data || address < e.token_begin) return false;
                    const auto offset = std::size_t{address - e.token_begin};
                    const auto sz = std::size_t{e.size()};
                    if (offset > sz || bytes > sz - offset) return false;
                    copy_from_region(e.data, offset, e.encoding(), output, bytes);
                    return true;
                };
                if (try_entry(decode_copy_cache.mru[0]) || try_entry(decode_copy_cache.mru[1])) return true;
                const auto& hit = decode_copy_cache.entries[DecodeCopyCache::slot(address)];
                if (try_entry(hit)) {
                    decode_copy_cache.mru[1] = decode_copy_cache.mru[0];
                    decode_copy_cache.mru[0] = hit;
                    return true;
                }
            }
        }
    }
    std::lock_guard<RegistryMutex> lock(registry.mutex);
    if (error() != NativeError::none || (bytes && !output)) return false;
    const auto found = registry.at_address(address);
    if (found == registry.regions.end()) return false;
    const auto& region = found->second;
    const auto offset = std::size_t{address - found->first};
    if (offset > region.size || bytes > region.size - offset) return false;
    if (decode_thread_gx == this && region.size <= 0x3FFFFFFFu &&
        (impl_->job_borrowed || registry.retiring.load(std::memory_order_relaxed) == 0)) {
        const auto cur_removals = impl_->job_borrowed ? impl_->job_removals : registry.removals.load(std::memory_order_relaxed);
        if (decode_copy_cache.registry != registry.id || decode_copy_cache.removals != cur_removals) {
            decode_copy_cache.registry = registry.id;
            decode_copy_cache.removals = cur_removals;
            decode_copy_cache.mru[0] = {};
            decode_copy_cache.mru[1] = {};
            decode_copy_cache.entries.fill({});
        }
        const DecodeCopyCache::Entry entry{
            region.data, found->first, DecodeCopyCache::Entry::pack(region.size, region.encoding)};
        decode_copy_cache.entries[DecodeCopyCache::slot(address)] = entry;
        if (decode_copy_cache.mru[0].token_begin != found->first) {
            decode_copy_cache.mru[1] = decode_copy_cache.mru[0];
            decode_copy_cache.mru[0] = entry;
        }
    }
    copy_from_region(region.data, offset, region.encoding, output, bytes);
    return true;
}

bool NativeGx::retain_startup_source(const void* data, std::size_t size) {
    auto& registry = *impl_->registry;
    if (startup_cache.registry == registry.id &&
        (bound_context != this || (!impl_->dispatching && !impl_->resource_callback)) &&
        fast_no_error()) {
        for (unsigned i = 0; i < startup_cache.count; ++i) {
            if (startup_cache.entries[i].data == data && startup_cache.entries[i].size == size) return true;
        }
    }
    std::lock_guard<RegistryMutex> lock(registry.mutex);
    galaxy::compat::HostAllocationScope platform_allocations;
    if (std::this_thread::get_id() == impl_->thread.load(std::memory_order_acquire) ? !enter_sdk() : error() != NativeError::none)
        return false;
    auto remember = [&] {
        if (startup_cache.registry != registry.id) {
            startup_cache.registry = registry.id;
            startup_cache.count = 0;
        }
        if (startup_cache.count < startup_cache.entries.size()) {
            startup_cache.entries[startup_cache.count++] = {data, size};
        }
    };
    for (const auto& source:impl_->startup_sources)
        if (source.data==data && source.size==size) { remember(); return true; }
    auto lease=register_source(data,size,SourceEncoding::canonical_big_endian);
    if (!lease) return false;
    impl_->startup_sources.push_back({data,size,std::move(lease)});
    remember();
    return true;
}
GXFifoObj* NativeGx::initialize_startup_fifo(void* data, std::uint32_t size) {
    if (!enter_sdk()) return nullptr;
    if (recording()) {fail(NativeError::recording_state);return nullptr;}
    if (!pointer_range(data,size) || (reinterpret_cast<std::uintptr_t>(data)&31) ||
        size<0x10000 || (size&31)) {fail(NativeError::invalid_source);return nullptr;}
    __GXFifoObj value{};
    value.base=static_cast<u8*>(data); value.top=value.base+size-4;value.size=size;
    value.hiWatermark=size-0x4000;value.loWatermark=(size/2)&~31u;
    value.rdPtr=data;value.wrPtr=data;value.bind_cpu=GX_TRUE;value.bind_gp=GX_TRUE;
    static_assert(sizeof(value)<=sizeof(impl_->startup_fifo));
    std::memset(&impl_->startup_fifo,0,sizeof(impl_->startup_fifo));
    std::memcpy(&impl_->startup_fifo,&value,sizeof(value));
    return &impl_->startup_fifo;
}
std::array<std::uint16_t,5> NativeGx::poke_registers() const {return impl_->poke;}
void NativeGx::set_poke_register(unsigned index,std::uint16_t value) {
    if (!enter_sdk()) return;
    if(index>=impl_->poke.size()) {fail(NativeError::unsupported_state);return;}
    impl_->poke[index]=value;
}

bool NativeGx::enter_sdk() noexcept {
    if (!fast_no_error()) return false;
    if (impl_->dispatching || impl_->resource_callback) { fail(NativeError::reentrant_call); return false; }
    return true;
}

bool NativeGx::begin_resource_callback() noexcept {
    if (!enter_sdk()) return false;
    close_window();
    impl_->resource_callback = true;
    ++impl_->registry->reading;
    return true;
}
bool NativeGx::end_resource_callback() noexcept {
    impl_->resource_callback = false;
    open_window();
    --impl_->registry->reading;
    return error() == NativeError::none;
}
std::uint32_t NativeGx::canonical_address(const void* source, std::size_t bytes) noexcept {
    auto& registry = *impl_->registry;
    const auto pointer = reinterpret_cast<std::uintptr_t>(source);
    if (pointer_range(source, bytes)) {
        const auto removals = registry.removals.load(std::memory_order_acquire);
        if (addr_token_cache.registry == registry.id && addr_token_cache.removals == removals) {
            const auto& hit = addr_token_cache.entries[(pointer >> 5) & 127];
            if (hit.token && pointer >= hit.begin && pointer < hit.end && bytes <= hit.end - pointer) {
                const auto token = hit.token + static_cast<std::uint32_t>(pointer - hit.begin);
                if ((token & 31) == 0 && token < 0x20000000 &&
                    (bound_context != this || (!impl_->dispatching && !impl_->resource_callback)) &&
                    fast_no_error()) {
                    return token;
                }
            }
        }
    }
    std::lock_guard<RegistryMutex> lock(registry.mutex);
    // Reentrancy is owner-thread state; loading threads only need a healthy context.
    if (std::this_thread::get_id() == impl_->thread.load(std::memory_order_acquire) ? !enter_sdk() : error() != NativeError::none) return 0;
    if (!pointer_range(source, bytes)) { fail(NativeError::invalid_source); return 0; }
    const auto found = registry.containing(pointer);
    if (found != registry.regions.end()) {
        const auto base = reinterpret_cast<std::uintptr_t>(found->second.data);
        const auto offset = pointer - base;
        if (found->second.encoding != SourceEncoding::canonical_big_endian) { fail(NativeError::wrong_encoding); return 0; }
        if (bytes > found->second.size - offset) { fail(NativeError::invalid_source); return 0; }
        const auto token = found->first + static_cast<std::uint32_t>(offset);
        // BP texture addresses hold token >> 5 in 24 bits.
        if ((token & 31) || token >= 0x20000000) { fail(NativeError::invalid_source); return 0; }
        const auto cur_removals = registry.removals.load(std::memory_order_relaxed);
        if (addr_token_cache.registry != registry.id || addr_token_cache.removals != cur_removals) {
            addr_token_cache.registry = registry.id;
            addr_token_cache.removals = cur_removals;
            addr_token_cache.entries.fill({});
        }
        addr_token_cache.entries[(pointer >> 5) & 127] = {base, base + found->second.size, found->first};
        return token;
    }
    fail(NativeError::missing_source);
    return 0;
}
void* NativeGx::canonical_pointer(std::uint32_t token, std::size_t bytes) noexcept {
    auto& registry = *impl_->registry;
    const auto removals = registry.removals.load(std::memory_order_acquire);
    if (token_ptr_cache.registry == registry.id && token_ptr_cache.removals == removals) {
        const auto& hit = token_ptr_cache.entries[(token >> 5) & 255];
        if (hit.data && token >= hit.token_begin) {
            const auto offset = std::size_t{token - hit.token_begin};
            if (offset < hit.size && bytes <= hit.size - offset &&
                (bound_context != this || !impl_->dispatching) && fast_no_error()) {
                return const_cast<std::uint8_t*>(hit.data + offset);
            }
        }
    }
    std::lock_guard<RegistryMutex> lock(registry.mutex);
    if (error() != NativeError::none) return nullptr;
    if (impl_->dispatching && std::this_thread::get_id() == impl_->thread.load(std::memory_order_acquire)) { fail(NativeError::reentrant_call); return nullptr; }
    const auto found = registry.at_address(token);
    if (found == registry.regions.end()) { fail(NativeError::missing_source); return nullptr; }
    const auto offset = std::size_t{token - found->first};
    const auto& region = found->second;
    if (region.encoding != SourceEncoding::canonical_big_endian) { fail(NativeError::wrong_encoding); return nullptr; }
    if (offset >= region.size || bytes > region.size - offset) { fail(NativeError::missing_source); return nullptr; }
    const auto cur_removals = registry.removals.load(std::memory_order_relaxed);
    if (token_ptr_cache.registry != registry.id || token_ptr_cache.removals != cur_removals) {
        token_ptr_cache.registry = registry.id;
        token_ptr_cache.removals = cur_removals;
        token_ptr_cache.entries.fill({});
    }
    token_ptr_cache.entries[(token >> 5) & 255] = {found->first, region.size, region.data};
    return const_cast<std::uint8_t*>(region.data + offset);
}

void NativeGx::close_window() noexcept {
    if (!window_open_) return;
    if (window_recording_) impl_->recorded = static_cast<std::size_t>(tls_window_ptr - impl_->recording);
    else impl_->staged_used = static_cast<std::size_t>(tls_window_ptr - impl_->staged.data());
    tls_window_ptr = nullptr;
    tls_window_room = 0;
    window_open_ = false;
}
// Plain writes need no checks while no error is latched and no backend call or
// resource callback runs; every change of those, of the buffer or of its use
// closes the window first.
void NativeGx::open_window() noexcept {
    close_window();
    if (bound_context != this || impl_->error.load(std::memory_order_relaxed) != NativeError::none ||
        (!impl_->threaded && !impl_->decoder.status()) ||
        impl_->dispatching || impl_->resource_callback) return;
    if (impl_->recording) {
        window_recording_ = true;
        tls_window_ptr = impl_->recording + impl_->recorded;
        tls_window_room = impl_->capacity - impl_->recorded;
        window_open_ = true;
    } else if (!impl_->staged.empty()) {
        window_recording_ = false;
        tls_window_ptr = impl_->staged.data() + impl_->staged_used;
        tls_window_room = impl_->staged.size() - impl_->staged_used;
        window_open_ = true;
    }
}
void NativeGx::put(const std::uint8_t* data, std::size_t size) noexcept {
    if (window_open_ && size <= tls_window_room) {
        std::memcpy(tls_window_ptr, data, size);
        tls_window_ptr += size;
        tls_window_room -= size;
        return;
    }
    write({data, size});
}
void NativeGx::write(ByteView bytes) noexcept {
    close_window();
    struct Reopen { NativeGx& gx; ~Reopen() { gx.open_window(); } } reopen{*this};
    if (impl_->error != NativeError::none) return;
    if (impl_->dispatching || impl_->resource_callback) { fail(NativeError::reentrant_call); return; }
    if (bytes.size && !bytes.data) { fail(NativeError::invalid_source); return; }
    if (impl_->recording) {
        if (bytes.size > impl_->capacity - impl_->recorded) { fail(NativeError::recording_overflow); return; }
        if (bytes.size) std::memcpy(impl_->recording + impl_->recorded, bytes.data, bytes.size);
        impl_->recorded += bytes.size;
        return;
    }
    auto& staged = impl_->staged;
    auto& used = impl_->staged_used;
    if (staged.size() - used < bytes.size) {
        submit_staged();
        close_window(); // Reopened by submit_staged.
        if (impl_->error != NativeError::none) return;
        if (staged.size() - used < bytes.size) {
            galaxy::compat::HostAllocationScope platform_allocations;
            try { staged.resize(std::max<std::size_t>(64u << 10, used + bytes.size)); }
            catch (...) { fail(NativeError::processing_exception); return; }
        }
    }
    if (bytes.size) std::memcpy(staged.data() + used, bytes.data, bytes.size);
    used += bytes.size;
}
void NativeGx::push_job(Job&& job) {
    bool notify = false;
    {
        std::unique_lock<std::mutex> lock(impl_->jobs_mutex);
        // Bounded lag: the owner waits rather than queueing unbounded work and memory.
        if (impl_->jobs.size() >= 256 && !impl_->stopping) {
            ++impl_->jobs_waiters;
            impl_->jobs_done.wait(lock, [&] { return impl_->jobs.size() < 256 || impl_->stopping; });
            --impl_->jobs_waiters;
        }
        impl_->jobs.push_back(std::move(job));
        ++impl_->submitted;
        notify = impl_->worker_waiting;
    }
    if (notify) impl_->jobs_ready.notify_one();
}
void NativeGx::submit_staged() noexcept {
    close_window();
    struct Reopen { NativeGx& gx; ~Reopen() { gx.open_window(); } } reopen{*this};
    auto& staged = impl_->staged;
    auto& used = impl_->staged_used;
    if (!used || impl_->dispatching) return;
    if (impl_->threaded) {
        galaxy::compat::HostAllocationScope platform_allocations;
        try {
            Job job;
            if (!impl_->staged_lists.empty()) {
                job.lists.swap(impl_->staged_lists);
                std::lock_guard<std::mutex> lock(impl_->jobs_mutex);
                if (!impl_->spare_lists.empty()) {
                    impl_->staged_lists = std::move(impl_->spare_lists.back());
                    impl_->spare_lists.pop_back();
                }
            }
            if (used < (16u << 10)) {
                // Small submissions copy out, keeping the full stage for further writes.
                job.bytes.assign(staged.begin(), staged.begin() + static_cast<std::ptrdiff_t>(used));
            } else {
                std::vector<std::uint8_t> next;
                {
                    std::lock_guard<std::mutex> lock(impl_->jobs_mutex);
                    if (!impl_->spare.empty()) { next = std::move(impl_->spare.back()); impl_->spare.pop_back(); }
                }
                next.resize(64u << 10);
                staged.resize(used);
                job.bytes = std::move(staged);
                staged = std::move(next);
            }
            used = 0;
            push_job(std::move(job));
        } catch (...) { fail(NativeError::processing_exception); }
        return;
    }
    galaxy::compat::HostAllocationScope platform_allocations;
    impl_->dispatching = true;
    ++impl_->registry->reading;
    try { impl_->decoder.feed({staged.data(), used}); }
    catch (...) { fail(NativeError::processing_exception); }
    --impl_->registry->reading;
    impl_->dispatching = false;
    used = 0;
}
void NativeGx::post(std::function<void()> call) {
    if (!impl_->threaded) { call(); return; }
    submit_staged();
    galaxy::compat::HostAllocationScope platform_allocations;
    Job job; job.call = std::move(call);
    push_job(std::move(job));
}
void NativeGx::drain() {
    if (!impl_->threaded || std::this_thread::get_id() != impl_->thread.load(std::memory_order_acquire)) return;
    submit_staged();
    std::unique_lock<std::mutex> lock(impl_->jobs_mutex);
    const auto target = impl_->submitted;
    if (impl_->completed < target) {
        ++impl_->jobs_waiters;
        impl_->jobs_done.wait(lock, [&] { return impl_->completed >= target; });
        --impl_->jobs_waiters;
    }
}
void NativeGx::run_sync(const std::function<void()>& call) {
    if (!impl_->threaded) { call(); return; }
    galaxy::compat::HostAllocationScope host;
    std::exception_ptr failure;
    post([&] { try { call(); } catch (...) { failure = std::current_exception(); } });
    drain();
    if (failure) std::rethrow_exception(failure);
}
void NativeGx::run_job(Job& job) noexcept {
    if (error() != NativeError::none) return;
    try {
        if (job.call) job.call();
        if (!job.bytes.empty() || !job.lists.empty()) {
            struct JobBorrowScope {
                bool& borrowed;
                SourceRegistry* registry = nullptr;
                ~JobBorrowScope() {
                    if (registry) {
                        borrowed = false;
                        registry->return_borrow();
                    }
                }
            } job_borrow{impl_->job_borrowed};
            if (decode_thread_gx == this) {
                auto& registry = *impl_->registry;
                registry.borrowers.fetch_add(1, std::memory_order_seq_cst);
                if (registry.retiring.load(std::memory_order_seq_cst) == 0) {
                    impl_->job_registry_id = registry.id;
                    impl_->job_removals = registry.removals.load(std::memory_order_acquire);
                    impl_->job_write_epoch = registry.write_epoch.load(std::memory_order_acquire);
                    impl_->job_borrowed = true;
                    job_borrow.registry = &registry;
                } else {
                    registry.return_borrow();
                }
            }
            std::size_t at = 0;
            for (const auto& [offset, size] : job.lists) {
                if (offset > at && !impl_->decoder.feed({job.bytes.data() + at, offset - at})) break;
                if (!impl_->decoder.call_display_list({job.bytes.data() + offset, size}, true)) break;
                at = offset + size;
            }
            if (at < job.bytes.size() && impl_->decoder.status()) impl_->decoder.feed({job.bytes.data() + at, job.bytes.size() - at});
        }
        const auto& status = impl_->decoder.status();
        if (!status) {
            report_failure(status.message.c_str());
            fail(status.error == Error::processing_exception ? NativeError::processing_exception : NativeError::decoder_failure);
        }
    } catch (const std::exception& e) {
        report_failure(e.what());
        fail(NativeError::processing_exception);
    } catch (...) { fail(NativeError::processing_exception); }
}
void NativeGx::start_worker(std::function<void()> start, std::function<void()> stop) {
    if (impl_->threaded || !impl_->bound || std::this_thread::get_id() != impl_->thread.load(std::memory_order_acquire))
        throw std::logic_error("GX worker requires the bound owner thread");
    galaxy::compat::HostAllocationScope host;
    if (!finish()) throw std::runtime_error("native GX command stream failed before worker start");
    impl_->stopping = false; impl_->worker_started = false;
    impl_->threaded = true;
    impl_->worker = std::thread([this, start = std::move(start), stop = std::move(stop)] {
        galaxy::compat::HostAllocationScope host;
        impl_->decode_thread = std::this_thread::get_id();
        impl_->registry->decoder = impl_->decode_thread;
        decode_thread_gx = this;
        struct DecodeThreadReset { ~DecodeThreadReset() { decode_thread_gx = nullptr; } } decode_reset;
        try { start(); } catch (...) { fail(NativeError::processing_exception); }
        { std::lock_guard<std::mutex> lock(impl_->jobs_mutex); impl_->worker_started = true; }
        impl_->jobs_done.notify_all();
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(impl_->jobs_mutex);
                if (!impl_->stopping && impl_->jobs.empty()) {
                    impl_->worker_waiting = true;
                    impl_->jobs_ready.wait(lock, [&] { return impl_->stopping || !impl_->jobs.empty(); });
                    impl_->worker_waiting = false;
                }
                if (impl_->jobs.empty()) break;
                job = std::move(impl_->jobs.front());
                impl_->jobs.pop_front();
            }
            run_job(job);
            bool notify = false;
            {
                std::lock_guard<std::mutex> lock(impl_->jobs_mutex);
                ++impl_->completed;
                if (job.bytes.capacity() >= (64u << 10) && impl_->spare.size() < 8) { job.bytes.clear(); impl_->spare.push_back(std::move(job.bytes)); }
                if (job.lists.capacity() >= 64 && impl_->spare_lists.size() < 8) { job.lists.clear(); impl_->spare_lists.push_back(std::move(job.lists)); }
                notify = impl_->jobs_waiters > 0;
            }
            if (notify) impl_->jobs_done.notify_all();
        }
        try { stop(); } catch (...) { fail(NativeError::processing_exception); }
    });
    std::unique_lock<std::mutex> lock(impl_->jobs_mutex);
    if (!impl_->worker_started) {
        ++impl_->jobs_waiters;
        impl_->jobs_done.wait(lock, [&] { return impl_->worker_started; });
        --impl_->jobs_waiters;
    }
}
void NativeGx::stop_worker() {
    if (!impl_->threaded) return;
    galaxy::compat::HostAllocationScope host;
    drain();
    { std::lock_guard<std::mutex> lock(impl_->jobs_mutex); impl_->stopping = true; }
    impl_->jobs_ready.notify_all();
    impl_->worker.join();
    impl_->threaded = false;
    const auto owner_id = impl_->thread.load(std::memory_order_acquire);
    impl_->decode_thread = owner_id;
    impl_->registry->decoder.store(owner_id, std::memory_order_release);
}

void NativeGx::release_writable(bool here) {
    galaxy::compat::HostAllocationScope host;
    std::vector<std::pair<std::uint32_t, std::size_t>> released;
    {
        std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
        released.swap(impl_->registry->released_writable);
    }
    if (released.empty()) return;
    std::vector<std::pair<std::uint32_t, std::size_t>> ranges;
    if (impl_->texture_copy) {
        ranges = released;
        auto call = [this, released = std::move(released)] {
            for (const auto& range : released) impl_->texture_copy->release_resident(range.first, range.second);
        };
        if (here || !impl_->threaded) call(); else post(std::move(call));
    } else {
        ranges = std::move(released);
    }
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    for (const auto& range : ranges) impl_->registry->release_tokens(range.first, reserved_tokens(range.second));
}

bool NativeGx::finish() {
    galaxy::compat::HostAllocationScope platform_allocations;
    if (error() != NativeError::none) return false;
    if (impl_->dispatching || impl_->resource_callback) { fail(NativeError::reentrant_call); return false; }
    if (recording()) { fail(NativeError::recording_state); return false; }
    submit_staged();
    if (error() != NativeError::none) return false;
    if (impl_->threaded) return true;
    try { release_writable(); }
    catch (...) { fail(NativeError::processing_exception); return false; }
    try { impl_->decoder.finish(); }
    catch (...) { fail(NativeError::processing_exception); }
    return error() == NativeError::none;
}

void NativeGx::pipeline_sync() {
    if (impl_->threaded) {
        (void)enter_sdk();
        return;
    }
    (void)finish();
}

namespace {
// The region each attribute last resolved to, per thread: J3D binds the same arrays draw
// after draw, and this skips the registry lock and lookup.
struct ArrayHit { std::uint64_t registry = 0, removals = 0; std::uintptr_t begin = 0, end = 0; std::uint32_t token = 0, unit = 1; };
thread_local std::array<ArrayHit, 16> array_hits;
struct ArrayRegionCache {
    struct Entry { std::uintptr_t begin = 0, end = 0; std::uint32_t token = 0, unit = 1; };
    std::uint64_t registry = 0, removals = 0;
    std::array<Entry, 512> entries{};
    static std::size_t slot(std::uintptr_t pointer) noexcept {
        return ((pointer >> 5) ^ (pointer >> 14)) & 511u;
    }
};
thread_local ArrayRegionCache array_region_cache;
// Display lists last called at each 32-byte slot, with the region holding them or, for
// lists outside every region, their own range: models call the same shape and material
// lists frame after frame. Used only in worker mode, where the lookup is the lock's only
// purpose.
struct ListHit { std::uint64_t registry = 0, stamp = 0; std::uintptr_t begin = 0, end = 0; std::uint32_t token = 0; bool registered = false; };
thread_local std::array<ListHit, 1024> list_hits;
} // namespace

std::uint32_t NativeGx::array_address(unsigned attribute, const void* source) noexcept {
    const auto pointer = reinterpret_cast<std::uintptr_t>(source);
    auto& registry = *impl_->registry;
    if (attribute <= 15 && !impl_->dispatching && !impl_->resource_callback && fast_no_error()) {
        const auto removals = registry.removals.load(std::memory_order_acquire);
        const auto& hit = array_hits[attribute];
        if (hit.registry == registry.id && hit.removals == removals &&
            pointer - hit.begin < hit.end - hit.begin && (pointer - hit.begin) % hit.unit == 0) {
            return hit.token + static_cast<std::uint32_t>(pointer - hit.begin);
        }
        if (array_region_cache.registry == registry.id && array_region_cache.removals == removals) {
            const auto& entry = array_region_cache.entries[ArrayRegionCache::slot(pointer)];
            if (entry.token && pointer - entry.begin < entry.end - entry.begin &&
                (pointer - entry.begin) % entry.unit == 0) {
                array_hits[attribute] = {registry.id, removals, entry.begin, entry.end, entry.token, entry.unit};
                return entry.token + static_cast<std::uint32_t>(pointer - entry.begin);
            }
        }
    }
    std::lock_guard<RegistryMutex> lock(registry.mutex);
    if (error() != NativeError::none) return 0;
    if (attribute > 15 || impl_->dispatching || impl_->resource_callback) {
        fail(attribute > 15 ? NativeError::invalid_source : NativeError::reentrant_call); return 0;
    }
    const auto found = registry.containing(pointer);
    if (found != registry.regions.end()) {
        const auto begin = reinterpret_cast<std::uintptr_t>(found->second.data);
        const auto offset = pointer - begin;
        const auto encoding = found->second.encoding;
        const auto unit = encoding == SourceEncoding::native_u16 ? 2u :
            (encoding == SourceEncoding::canonical_big_endian ? 1u : 4u);
        if (offset % unit) { fail(NativeError::invalid_source); return 0; }
        const auto cur_removals = registry.removals.load(std::memory_order_relaxed);
        const auto end = begin + found->second.size;
        array_hits[attribute] = {registry.id, cur_removals, begin, end, found->first, unit};
        if (array_region_cache.registry != registry.id || array_region_cache.removals != cur_removals) {
            array_region_cache.registry = registry.id;
            array_region_cache.removals = cur_removals;
            array_region_cache.entries.fill({});
        }
        array_region_cache.entries[ArrayRegionCache::slot(pointer)] = {begin, end, found->first, unit};
        return found->first + static_cast<std::uint32_t>(offset);
    }
    fail(NativeError::missing_source);
    return 0;
}

void NativeGx::begin_list(void* destination, std::size_t capacity) noexcept {
    if (error() != NativeError::none) return;
    if (!enter_sdk()) return;
    if (recording()) { fail(NativeError::recording_state); return; }
    if (!pointer_range(destination, capacity) || capacity > impl_->limits.max_recording_bytes ||
        capacity > std::numeric_limits<std::uint32_t>::max()) {
        fail(NativeError::invalid_source); return;
    }
    if (!finish()) return;
    impl_->saved = sdk_data;
    impl_->save_context = sdk_data.dlSaveContext != 0;
    close_window();
    impl_->recording = static_cast<std::uint8_t*>(destination);
    impl_->capacity = capacity;
    impl_->recorded = 0;
    sdk_data.inDispList = 1;
    open_window();
}

std::uint32_t NativeGx::end_list() noexcept {
    if (impl_->dispatching || impl_->resource_callback) { fail(NativeError::reentrant_call); return 0; }
    if (!recording()) { fail(NativeError::recording_state); return 0; }
    close_window();
    struct Reopen { NativeGx& gx; ~Reopen() { gx.open_window(); } } reopen{*this};
    const auto padded = std::max<std::size_t>(32, (impl_->recorded + 31) & ~std::size_t{31});
    if (padded > impl_->capacity) fail(NativeError::recording_overflow);
    if (error() == NativeError::none && padded > impl_->recorded)
        std::memset(impl_->recording + impl_->recorded, 0, padded - impl_->recorded);
    if (impl_->save_context) {
        const auto cp_enable = sdk_data.cpEnable;
        sdk_data = impl_->saved;
        sdk_data.cpEnable = cp_enable;
    }
    sdk_data.inDispList = 0;
    impl_->recording = nullptr;
    impl_->capacity = 0;
    impl_->recorded = 0;
    return error() == NativeError::none ? static_cast<std::uint32_t>(padded) : 0;
}

void NativeGx::call_list(const void* source, std::size_t bytes) noexcept {
    auto& registry = *impl_->registry;
    const auto pointer = reinterpret_cast<std::uintptr_t>(source);
    auto& hit = list_hits[(pointer >> 5) % list_hits.size()];
    std::uint32_t token = 0;
    const bool threaded = impl_->threaded;
    if (threaded && bytes && bytes <= impl_->limits.decoder.max_display_list_bytes && hit.registry == registry.id &&
        hit.stamp == (hit.registered ? registry.removals : registry.additions).load(std::memory_order_acquire) &&
        pointer - hit.begin < hit.end - hit.begin && bytes <= hit.end - pointer && !(recording() && !hit.registered) &&
        !impl_->dispatching && !impl_->resource_callback &&
        impl_->error.load(std::memory_order_relaxed) == NativeError::none &&
        registry.mutation_error.load(std::memory_order_relaxed) == NativeError::none) {
        if (hit.registered) token = hit.token + static_cast<std::uint32_t>(pointer - hit.begin);
    } else {
        std::unique_lock<RegistryMutex> lock(registry.mutex);
        galaxy::compat::HostAllocationScope platform_allocations;
        if (error() != NativeError::none) return;
        if (impl_->dispatching || impl_->resource_callback) { fail(NativeError::reentrant_call); return; }
        if ((bytes && !pointer_range(source, bytes)) || bytes > std::numeric_limits<std::uint32_t>::max() ||
            bytes > impl_->limits.decoder.max_display_list_bytes) {
            fail(NativeError::invalid_source); return;
        }
        // Regions never overlap, so one containing the whole list is the only candidate.
        auto found = bytes ? registry.containing(pointer) : registry.regions.end();
        if (found == registry.regions.end()) found = registry.native_overlap(pointer, bytes);
        if (found != registry.regions.end()) {
            const auto base = reinterpret_cast<std::uintptr_t>(found->second.data);
            if (pointer < base || pointer - base > found->second.size || bytes > found->second.size - (pointer - base)) {
                fail(NativeError::invalid_source); return;
            }
            if (found->second.encoding != SourceEncoding::canonical_big_endian) {
                fail(NativeError::wrong_encoding); return;
            }
            token = found->first + static_cast<std::uint32_t>(pointer - base);
            hit = {registry.id, registry.removals.load(std::memory_order_relaxed), base, base + found->second.size, found->first, true};
        } else if (bytes) {
            hit = {registry.id, registry.additions.load(std::memory_order_relaxed), pointer, pointer + bytes, 0, false};
        }
        if (recording() && bytes && !token) { fail(NativeError::missing_source); return; }
        if (!threaded) {
            // Inline mode holds the registry lock across direct display-list decode.
            if (!recording() && !token && !finish()) return;
            if (token || recording()) {
                const auto size = static_cast<std::uint32_t>(bytes);
                const std::uint8_t command[] = {0x40, static_cast<std::uint8_t>(token >> 24),
                    static_cast<std::uint8_t>(token >> 16), static_cast<std::uint8_t>(token >> 8), static_cast<std::uint8_t>(token),
                    static_cast<std::uint8_t>(size >> 24), static_cast<std::uint8_t>(size >> 16),
                    static_cast<std::uint8_t>(size >> 8), static_cast<std::uint8_t>(size)};
                put(command, sizeof(command));
            } else {
                close_window();
                impl_->dispatching = true;
                ++impl_->registry->reading;
                try { impl_->decoder.call_display_list({static_cast<const std::uint8_t*>(source), bytes}); }
                catch (...) { fail(NativeError::processing_exception); }
                --impl_->registry->reading;
                impl_->dispatching = false;
                open_window();
            }
            return;
        }
    }
    // Worker mode: lock is released; emit FIFO call command or stage an unregistered copy.
    if (token || recording()) {
        const auto size = static_cast<std::uint32_t>(bytes);
        const std::uint8_t command[] = {0x40, static_cast<std::uint8_t>(token >> 24),
            static_cast<std::uint8_t>(token >> 16), static_cast<std::uint8_t>(token >> 8), static_cast<std::uint8_t>(token),
            static_cast<std::uint8_t>(size >> 24), static_cast<std::uint8_t>(size >> 16),
            static_cast<std::uint8_t>(size >> 8), static_cast<std::uint8_t>(size)};
        put(command, sizeof(command));
    } else {
        // Fast inline copy directly into open staging window when space and list capacity suffice.
        if (window_open_ && !window_recording_ && bytes <= tls_window_room &&
            impl_->staged_lists.size() < impl_->staged_lists.capacity()) {
            const auto offset = static_cast<std::size_t>(tls_window_ptr - impl_->staged.data());
            impl_->staged_lists.emplace_back(offset, bytes);
            if (bytes) std::memcpy(tls_window_ptr, source, bytes);
            tls_window_ptr += bytes;
            tls_window_room -= bytes;
            return;
        }
        // Unregistered list memory is only borrowed for this call: a copy joins the
        // staged bytes as a range the worker calls as a display list.
        close_window();
        auto& staged = impl_->staged;
        auto& used = impl_->staged_used;
        galaxy::compat::HostAllocationScope copy_allocations;
        try {
            if (staged.size() - used < bytes) {
                submit_staged();
                close_window();
                if (error() != NativeError::none) return;
                if (staged.size() - used < bytes) staged.resize(std::max<std::size_t>(64u << 10, used + bytes));
            }
            if (impl_->staged_lists.capacity() < 256) impl_->staged_lists.reserve(256);
            impl_->staged_lists.emplace_back(used, bytes);
        } catch (...) { fail(NativeError::processing_exception); open_window(); return; }
        if (bytes) std::memcpy(staged.data() + used, source, bytes);
        used += bytes;
        open_window();
    }
}

struct SecondaryGxStream::Impl {
    NativeGx* owner = nullptr;
    GXData gx_data{};
    std::vector<std::uint8_t> bytes;
    std::size_t used = 0;
    std::vector<std::pair<std::size_t, std::size_t>> lists;
    bool window_open = false;
    bool in_resource_callback = false;
    bool active = false;
    bool recorded = false;

    void close_window() noexcept {
        if (!window_open) return;
        used = static_cast<std::size_t>(tls_window_ptr - bytes.data());
        tls_window_ptr = nullptr;
        tls_window_room = 0;
        window_open = false;
    }
    void open_window() noexcept {
        close_window();
        if (!bytes.empty() && !in_resource_callback && owner && owner->error() == NativeError::none) {
            tls_window_ptr = bytes.data() + used;
            tls_window_room = bytes.size() - used;
            window_open = true;
        }
    }
    void put(const std::uint8_t* data, std::size_t size) noexcept {
        if (window_open && size <= tls_window_room) {
            std::memcpy(tls_window_ptr, data, size);
            tls_window_ptr += size;
            tls_window_room -= size;
            return;
        }
        write_slow(data, size);
    }
    void write_slow(const std::uint8_t* data, std::size_t size) noexcept {
        close_window();
        if (!size || in_resource_callback || !owner || owner->error() != NativeError::none) {
            if (in_resource_callback && owner) owner->fail(NativeError::reentrant_call);
            open_window();
            return;
        }
        galaxy::compat::HostAllocationScope host;
        try {
            if (bytes.size() - used < size) {
                bytes.resize(std::max<std::size_t>(bytes.size() ? bytes.size() * 2 : (64u << 10), used + size));
            }
            std::memcpy(bytes.data() + used, data, size);
            used += size;
        } catch (...) {
            if (owner) owner->fail(NativeError::processing_exception);
        }
        open_window();
    }
};

__thread SecondaryGxStream::Impl* SecondaryGxStream::current_ = nullptr;

bool SecondaryGxStream::active_on_thread() noexcept { return current_ != nullptr; }

int SecondaryGxStream::sdk_guard() noexcept {
    auto* sec = current_;
    return !sec->in_resource_callback && sec->owner->fast_no_error();
}

int SecondaryGxStream::begin_resource_callback() noexcept {
    auto* sec = current_;
    if (sec->in_resource_callback || sec->owner->error() != NativeError::none) return 0;
    sec->close_window();
    sec->in_resource_callback = true;
    return 1;
}

int SecondaryGxStream::end_resource_callback() noexcept {
    auto* sec = current_;
    sec->in_resource_callback = false;
    sec->open_window();
    return sec->owner->error() == NativeError::none;
}

void SecondaryGxStream::write_bytes(const void* data, std::size_t size) noexcept {
    current_->put(static_cast<const std::uint8_t*>(data), size);
}

std::uint32_t SecondaryGxStream::array_address(unsigned attribute, const void* source) noexcept {
    return current_->owner->secondary_array_address(attribute, source);
}

void SecondaryGxStream::call_list(const void* source, std::size_t bytes) noexcept {
    auto* sec = current_;
    sec->owner->secondary_call_list(sec, source, bytes);
}

std::uint32_t NativeGx::secondary_array_address(unsigned attribute, const void* source) noexcept {
    const auto pointer = reinterpret_cast<std::uintptr_t>(source);
    auto& registry = *impl_->registry;
    if (attribute <= 15 && fast_no_error()) {
        const auto removals = registry.removals.load(std::memory_order_acquire);
        const auto& hit = array_hits[attribute];
        if (hit.registry == registry.id && hit.removals == removals &&
            pointer - hit.begin < hit.end - hit.begin && (pointer - hit.begin) % hit.unit == 0) {
            return hit.token + static_cast<std::uint32_t>(pointer - hit.begin);
        }
        if (array_region_cache.registry == registry.id && array_region_cache.removals == removals) {
            const auto& entry = array_region_cache.entries[ArrayRegionCache::slot(pointer)];
            if (entry.token && pointer - entry.begin < entry.end - entry.begin &&
                (pointer - entry.begin) % entry.unit == 0) {
                array_hits[attribute] = {registry.id, removals, entry.begin, entry.end, entry.token, entry.unit};
                return entry.token + static_cast<std::uint32_t>(pointer - entry.begin);
            }
        }
    }
    std::lock_guard<RegistryMutex> lock(registry.mutex);
    if (error() != NativeError::none) return 0;
    if (attribute > 15) { fail(NativeError::invalid_source); return 0; }
    const auto found = registry.containing(pointer);
    if (found != registry.regions.end()) {
        const auto begin = reinterpret_cast<std::uintptr_t>(found->second.data);
        const auto offset = pointer - begin;
        const auto encoding = found->second.encoding;
        const auto unit = encoding == SourceEncoding::native_u16 ? 2u :
            (encoding == SourceEncoding::canonical_big_endian ? 1u : 4u);
        if (offset % unit) { fail(NativeError::invalid_source); return 0; }
        const auto cur_removals = registry.removals.load(std::memory_order_relaxed);
        const auto end = begin + found->second.size;
        array_hits[attribute] = {registry.id, cur_removals, begin, end, found->first, unit};
        if (array_region_cache.registry != registry.id || array_region_cache.removals != cur_removals) {
            array_region_cache.registry = registry.id;
            array_region_cache.removals = cur_removals;
            array_region_cache.entries.fill({});
        }
        array_region_cache.entries[ArrayRegionCache::slot(pointer)] = {begin, end, found->first, unit};
        return found->first + static_cast<std::uint32_t>(offset);
    }
    fail(NativeError::missing_source);
    return 0;
}

void NativeGx::secondary_call_list(void* stream_ptr, const void* source, std::size_t bytes) noexcept {
    auto& stream = *static_cast<SecondaryGxStream::Impl*>(stream_ptr);
    auto& registry = *impl_->registry;
    const auto pointer = reinterpret_cast<std::uintptr_t>(source);
    auto& hit = list_hits[(pointer >> 5) % list_hits.size()];
    std::uint32_t token = 0;
    if (bytes && bytes <= impl_->limits.decoder.max_display_list_bytes && hit.registry == registry.id &&
        hit.stamp == (hit.registered ? registry.removals : registry.additions).load(std::memory_order_acquire) &&
        pointer - hit.begin < hit.end - hit.begin && bytes <= hit.end - pointer && fast_no_error()) {
        if (hit.registered) token = hit.token + static_cast<std::uint32_t>(pointer - hit.begin);
    } else {
        std::lock_guard<RegistryMutex> lock(registry.mutex);
        if (error() != NativeError::none) return;
        if ((bytes && !pointer_range(source, bytes)) || bytes > std::numeric_limits<std::uint32_t>::max() ||
            bytes > impl_->limits.decoder.max_display_list_bytes) {
            fail(NativeError::invalid_source); return;
        }
        auto found = bytes ? registry.containing(pointer) : registry.regions.end();
        if (found == registry.regions.end()) found = registry.native_overlap(pointer, bytes);
        if (found != registry.regions.end()) {
            const auto base = reinterpret_cast<std::uintptr_t>(found->second.data);
            if (pointer < base || pointer - base > found->second.size || bytes > found->second.size - (pointer - base)) {
                fail(NativeError::invalid_source); return;
            }
            if (found->second.encoding != SourceEncoding::canonical_big_endian) {
                fail(NativeError::wrong_encoding); return;
            }
            token = found->first + static_cast<std::uint32_t>(pointer - base);
            hit = {registry.id, registry.removals.load(std::memory_order_relaxed), base, base + found->second.size, found->first, true};
        } else if (bytes) {
            hit = {registry.id, registry.additions.load(std::memory_order_relaxed), pointer, pointer + bytes, 0, false};
        }
    }
    if (token) {
        const auto size = static_cast<std::uint32_t>(bytes);
        const std::uint8_t command[] = {0x40, static_cast<std::uint8_t>(token >> 24),
            static_cast<std::uint8_t>(token >> 16), static_cast<std::uint8_t>(token >> 8), static_cast<std::uint8_t>(token),
            static_cast<std::uint8_t>(size >> 24), static_cast<std::uint8_t>(size >> 16),
            static_cast<std::uint8_t>(size >> 8), static_cast<std::uint8_t>(size)};
        stream.put(command, sizeof(command));
    } else {
        if (stream.window_open && bytes <= tls_window_room &&
            stream.lists.size() < stream.lists.capacity()) {
            const auto offset = static_cast<std::size_t>(tls_window_ptr - stream.bytes.data());
            stream.lists.emplace_back(offset, bytes);
            if (bytes) std::memcpy(tls_window_ptr, source, bytes);
            tls_window_ptr += bytes;
            tls_window_room -= bytes;
            return;
        }
        stream.close_window();
        galaxy::compat::HostAllocationScope host;
        try {
            if (stream.bytes.size() - stream.used < bytes) {
                stream.bytes.resize(std::max<std::size_t>(stream.bytes.size() ? stream.bytes.size() * 2 : (64u << 10),
                                                          stream.used + bytes));
            }
            if (stream.lists.capacity() < 256) stream.lists.reserve(256);
            stream.lists.emplace_back(stream.used, bytes);
            if (bytes) std::memcpy(stream.bytes.data() + stream.used, source, bytes);
            stream.used += bytes;
        } catch (...) {
            fail(NativeError::processing_exception);
        }
        stream.open_window();
    }
}

SecondaryGxStream::SecondaryGxStream() {
    galaxy::compat::HostAllocationScope host;
    impl_ = std::make_unique<Impl>();
}

SecondaryGxStream::~SecondaryGxStream() {
    galaxy::compat::HostAllocationScope host;
    impl_.reset();
}

bool SecondaryGxStream::active() const noexcept { return impl_->active; }

bool SecondaryGxStream::begin_split_primary() {
    if (!bound_context) return false;
    NativeGx* ctx = bound_context;
    if (!ctx->impl_->bound || !ctx->enter_sdk() || ctx->recording() ||
        ctx->impl_->bloom_open || ctx->impl_->offscreen_open || ctx->error() != NativeError::none)
        return false;
    ctx->run_deferred_syncs();
    __GXSetDirtyState();
    ctx->submit_staged();
    ctx->close_window();
    if (ctx->error() != NativeError::none) {
        ctx->open_window();
        return false;
    }
    galaxy::compat::HostAllocationScope host;
    if (impl_->bytes.empty()) impl_->bytes.resize(64u << 10);
    if (impl_->lists.capacity() < 256) impl_->lists.reserve(256);
    impl_->gx_data = sdk_data;
    impl_->gx_data.dirtyState = 0;
    impl_->gx_data.inDispList = 0;
    impl_->used = 0;
    impl_->lists.clear();
    impl_->in_resource_callback = false;
    impl_->owner = ctx;
    impl_->active = true;
    impl_->recorded = false;

    ctx->impl_->defer_syncs = true;
    ctx->impl_->thread.store(std::thread::id{}, std::memory_order_release);
    ctx->impl_->registry->owner.store(std::thread::id{}, std::memory_order_release);
    bound_context = nullptr;
    return true;
}

void SecondaryGxStream::adopt_primary_on_helper() noexcept {
    NativeGx* ctx = impl_->owner;
    const auto self = std::this_thread::get_id();
    ctx->impl_->thread.store(self, std::memory_order_release);
    ctx->impl_->registry->owner.store(self, std::memory_order_release);
    if (!ctx->impl_->threaded) {
        ctx->impl_->decode_thread = self;
        ctx->impl_->registry->decoder.store(self, std::memory_order_release);
    }
    bound_context = ctx;
    galaxy_gx_data = &sdk_data;
    ctx->open_window();
}

void SecondaryGxStream::snapshot_gx_data_for_secondary() noexcept {
    impl_->gx_data = sdk_data;
    impl_->gx_data.dirtyState = 0;
    impl_->gx_data.inDispList = 0;
}

void SecondaryGxStream::release_primary_on_helper(bool flush) noexcept {
    NativeGx* ctx = impl_->owner;
    if (flush && ctx->error() == NativeError::none && !ctx->recording()) {
        __GXSetDirtyState();
        ctx->submit_staged();
    } else if (!flush) {
        impl_->gx_data = sdk_data;
        impl_->gx_data.dirtyState = 0;
        impl_->gx_data.inDispList = 0;
    }
    ctx->close_window();
    bound_context = nullptr;
    ctx->impl_->thread.store(std::thread::id{}, std::memory_order_release);
    ctx->impl_->registry->owner.store(std::thread::id{}, std::memory_order_release);
}

void SecondaryGxStream::enter_secondary() noexcept {
    impl_->recorded = true;
    impl_->open_window();
    current_ = impl_.get();
    galaxy_gx_data = &impl_->gx_data;
}

void SecondaryGxStream::leave_secondary() noexcept {
    __GXSetDirtyState();
    impl_->close_window();
    current_ = nullptr;
    // Keep galaxy_gx_data pointing at impl_->gx_data until finish_and_replay_on_primary()
    // so nothing on the game thread during update() can read sdk_data while helper writes it.
}

void SecondaryGxStream::finish_and_replay_on_primary() {
    if (!impl_->active) return;
    NativeGx* ctx = impl_->owner;
    const auto self = std::this_thread::get_id();
    ctx->impl_->thread.store(self, std::memory_order_release);
    ctx->impl_->registry->owner.store(self, std::memory_order_release);
    if (!ctx->impl_->threaded) {
        ctx->impl_->decode_thread = self;
        ctx->impl_->registry->decoder.store(self, std::memory_order_release);
    }
    ctx->impl_->defer_syncs = false;
    bound_context = ctx;
    galaxy_gx_data = &sdk_data;
    ctx->open_window();

    if (impl_->recorded && ctx->error() == NativeError::none) {
        if (impl_->used > 0 || !impl_->lists.empty()) {
            ctx->submit_staged();
            galaxy::compat::HostAllocationScope host;
            NativeGx::Job job;
            if (ctx->impl_->threaded) {
                std::vector<std::uint8_t> next;
                std::vector<std::pair<std::size_t, std::size_t>> next_lists;
                {
                    std::lock_guard<std::mutex> lock(ctx->impl_->jobs_mutex);
                    if (!ctx->impl_->spare.empty()) {
                        next = std::move(ctx->impl_->spare.back());
                        ctx->impl_->spare.pop_back();
                    }
                    if (!ctx->impl_->spare_lists.empty()) {
                        next_lists = std::move(ctx->impl_->spare_lists.back());
                        ctx->impl_->spare_lists.pop_back();
                    }
                }
                next.resize(64u << 10);
                impl_->bytes.resize(impl_->used);
                job.bytes = std::move(impl_->bytes);
                job.lists.swap(impl_->lists);
                impl_->bytes = std::move(next);
                if (next_lists.capacity() > impl_->lists.capacity()) {
                    impl_->lists = std::move(next_lists);
                }
                ctx->push_job(std::move(job));
            } else {
                job.bytes.assign(impl_->bytes.begin(), impl_->bytes.begin() + static_cast<std::ptrdiff_t>(impl_->used));
                job.lists = impl_->lists;
                ctx->close_window();
                ctx->impl_->dispatching = true;
                ++ctx->impl_->registry->reading;
                ctx->run_job(job);
                --ctx->impl_->registry->reading;
                ctx->impl_->dispatching = false;
                ctx->open_window();
            }
        }
        const auto cpDispSrc = sdk_data.cpDispSrc;
        const auto cpDispSize = sdk_data.cpDispSize;
        const auto cpDispStride = sdk_data.cpDispStride;
        const auto cpDisp = sdk_data.cpDisp;
        const auto cpTexSrc = sdk_data.cpTexSrc;
        const auto cpTexSize = sdk_data.cpTexSize;
        const auto cpTexStride = sdk_data.cpTexStride;
        const auto cpTex = sdk_data.cpTex;
        const auto cpTexZ = sdk_data.cpTexZ;
        sdk_data = impl_->gx_data;
        sdk_data.cpDispSrc = cpDispSrc;
        sdk_data.cpDispSize = cpDispSize;
        sdk_data.cpDispStride = cpDispStride;
        sdk_data.cpDisp = cpDisp;
        sdk_data.cpTexSrc = cpTexSrc;
        sdk_data.cpTexSize = cpTexSize;
        sdk_data.cpTexStride = cpTexStride;
        sdk_data.cpTex = cpTex;
        sdk_data.cpTexZ = cpTexZ;
    }

    impl_->active = false;
    impl_->recorded = false;
    impl_->used = 0;
    impl_->lists.clear();
}

NativeGxBinding::NativeGxBinding(NativeGx& context) : context_(context) {
    if (context.impl_->thread.load(std::memory_order_acquire) != std::this_thread::get_id() || bound_context || !binding_mutex.try_lock())
        throw std::logic_error("GX SDK binding requires its owner thread and exclusive context");
    abort_requested.store(false, std::memory_order_release);
    sdk_data = context.impl_->cache;
    galaxy_gx_data = &sdk_data;
    bound_context = &context;
    process_context.store(&context, std::memory_order_release);
    { std::lock_guard<std::mutex> lock(write_report_mutex); write_report_context = &context; }
    galaxy::platform::cpu_write_report.store(&report_cpu_write, std::memory_order_release);
    context.impl_->bound = true;
    context.open_window();
    if (!context.impl_->texture_initialized) {
        galaxy_gx_initialize_texture_state();
        galaxy_gx_initialize_state();
        context.impl_->texture_initialized = true;
    }
}
NativeGxBinding::~NativeGxBinding() {
    if (bound_context != &context_) std::abort();
    if (context_.recording()) {
        context_.fail(NativeError::recording_state);
        context_.end_list();
    }
    context_.close_window();
    context_.impl_->cache = sdk_data;
    context_.impl_->bound = false;
    galaxy::platform::cpu_write_report.store(nullptr, std::memory_order_release);
    { std::lock_guard<std::mutex> lock(write_report_mutex); write_report_context = nullptr; }
    process_context.store(nullptr, std::memory_order_release);
    bound_context = nullptr;
    binding_mutex.unlock();
}
} // namespace galaxy::gx

namespace {
void write_bytes_slow(const void* data, std::size_t size) noexcept {
    if (auto* ctx = bound_context) { ctx->write({static_cast<const std::uint8_t*>(data), size}); return; }
    if (galaxy::gx::SecondaryGxStream::active_on_thread()) { galaxy::gx::SecondaryGxStream::write_bytes(data, size); return; }
    current().write({static_cast<const std::uint8_t*>(data), size});
}
inline void write_bytes_fast(const void* data, std::size_t size) noexcept {
    if (__builtin_expect(size <= tls_window_room, 1)) {
        std::memcpy(tls_window_ptr, data, size);
        tls_window_ptr += size;
        tls_window_room -= size;
        return;
    }
    write_bytes_slow(data, size);
}
inline void store_be16(std::uint8_t* dst, std::uint16_t value) noexcept {
    const std::uint16_t be = __builtin_bswap16(value);
    std::memcpy(dst, &be, 2);
}
inline void store_be32(std::uint8_t* dst, std::uint32_t value) noexcept {
    const std::uint32_t be = __builtin_bswap32(value);
    std::memcpy(dst, &be, 4);
}
inline void store_f32(std::uint8_t* dst, float value) noexcept {
    std::uint32_t word;
    std::memcpy(&word, &value, 4);
    store_be32(dst, word);
}
} // namespace

extern "C" {
void galaxy_gx_register_framebuffer(void* data, size_t capacity) { current().register_framebuffer(data,capacity); }

void GXPeekZ(u16 x, u16 y, u32* output) { current().peek_depth(x,y,output); }
void GXPeekARGB(u16 x, u16 y, u32* output) { current().peek_color(x,y,output); }
void GXCopyTex(void* data, GXBool clear) { if(clear!=GX_FALSE && clear!=GX_TRUE) throw std::invalid_argument("invalid texture-copy clear flag");current().copy_texture(data,clear!=GX_FALSE); }
void GXCopyDisp(void* data, GXBool clear) { if(clear!=GX_FALSE && clear!=GX_TRUE) throw std::invalid_argument("invalid display-copy clear flag");current().copy_display(data,clear!=GX_FALSE); }
void galaxy_gx_check_cpu_pointer(const void* pointer) {
    if (!pointer) throw std::invalid_argument("null native GX object");
}
int galaxy_gx_state_check(int condition) {
    if (__builtin_expect(!condition, 0)) {
        object_context().fail(galaxy::gx::NativeError::invalid_source);
        return 0;
    }
    if (auto* ctx = bound_context) return ctx->fast_no_error();
    if (galaxy::gx::SecondaryGxStream::active_on_thread()) return galaxy::gx::SecondaryGxStream::sdk_guard();
    return object_context().fast_no_error();
}
int galaxy_gx_dirty_allowed(u32 state) {
    if (__builtin_expect((state & ~u32{0x1fffff1f}) != 0, 0)) {
        object_context().fail(galaxy::gx::NativeError::unsupported_state);
        return 0;
    }
    if (auto* ctx = bound_context) return ctx->fast_no_error();
    if (galaxy::gx::SecondaryGxStream::active_on_thread()) return galaxy::gx::SecondaryGxStream::sdk_guard();
    return object_context().fast_no_error();
}
int galaxy_gx_sdk_guard(void) {
    if (auto* ctx = bound_context) return ctx->enter_sdk();
    if (galaxy::gx::SecondaryGxStream::active_on_thread()) return galaxy::gx::SecondaryGxStream::sdk_guard();
    return current().enter_sdk();
}
int galaxy_gx_object_guard(void) {
    if (auto* ctx = bound_context) return ctx->enter_sdk();
    if (galaxy::gx::SecondaryGxStream::active_on_thread()) return galaxy::gx::SecondaryGxStream::sdk_guard();
    return object_context().fast_no_error();
}
void galaxy_gx_clear_efb(int x, int y, int width, int height, u8 r, u8 g, u8 b, u8 a) {
    current().clear_efb(x,y,width,height,{{r,g,b,a}});
}
void galaxy_gx_request_abort(void) { galaxy::gx::request_gpu_abort(); }
void galaxy_gx_complete_draw_syncs(void) { current().complete_draw_syncs(); }
int galaxy_gx_begin_resource_callback(void) {
    if (auto* ctx = bound_context) return ctx->begin_resource_callback();
    if (galaxy::gx::SecondaryGxStream::active_on_thread()) return galaxy::gx::SecondaryGxStream::begin_resource_callback();
    return current().begin_resource_callback();
}
int galaxy_gx_end_resource_callback(void) {
    if (auto* ctx = bound_context) return ctx->end_resource_callback();
    if (galaxy::gx::SecondaryGxStream::active_on_thread()) return galaxy::gx::SecondaryGxStream::end_resource_callback();
    return current().end_resource_callback();
}
void galaxy_gx_texture_unsupported(void) { object_context().fail(galaxy::gx::NativeError::unsupported_state); }
void galaxy_gx_texture_exception(void) { object_context().fail(galaxy::gx::NativeError::processing_exception); }
int galaxy_gx_texture_check(int condition) {
    if (__builtin_expect(!condition, 0)) {
        object_context().fail(galaxy::gx::NativeError::invalid_source);
        return 0;
    }
    if (auto* ctx = bound_context) return ctx->fast_no_error();
    if (galaxy::gx::SecondaryGxStream::active_on_thread()) return galaxy::gx::SecondaryGxStream::sdk_guard();
    return object_context().fast_no_error();
}
u32 galaxy_gx_texture_address(const void* source, u32 bytes) { return object_context().canonical_address(source, bytes); }
void* galaxy_gx_texture_pointer(u32 token, u32 bytes) { return object_context().canonical_pointer(token, bytes); }

void galaxy_gx_write_bytes(const void* data, size_t size) {
    if (!size) return;
    write_bytes_fast(data, size);
}
void galaxy_gx_write_u8(std::uint8_t value) {
    if (__builtin_expect(tls_window_room >= 1, 1)) {
        *tls_window_ptr++ = value;
        tls_window_room -= 1;
        return;
    }
    write_bytes_slow(&value, 1);
}
void galaxy_gx_write_u16(std::uint16_t value) {
    const std::uint16_t be = __builtin_bswap16(value);
    write_bytes_fast(&be, 2);
}
void galaxy_gx_write_u32(std::uint32_t value) {
    const std::uint32_t be = __builtin_bswap32(value);
    write_bytes_fast(&be, 4);
}
void galaxy_gx_write_f32(float value) {
    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    std::uint32_t word;
    std::memcpy(&word, &value, 4);
    const std::uint32_t be = __builtin_bswap32(word);
    write_bytes_fast(&be, 4);
}
void galaxy_gx_write_bp(std::uint32_t reg) {
    if (__builtin_expect(tls_window_room >= 5, 1)) {
        tls_window_ptr[0] = 0x61;
        store_be32(tls_window_ptr + 1, reg);
        tls_window_ptr += 5;
        tls_window_room -= 5;
        return;
    }
    std::uint8_t bytes[5];
    bytes[0] = 0x61;
    store_be32(bytes + 1, reg);
    write_bytes_slow(bytes, 5);
}
void galaxy_gx_write_cp(std::uint8_t reg, std::uint32_t value) {
    if (__builtin_expect(tls_window_room >= 6, 1)) {
        tls_window_ptr[0] = 0x08;
        tls_window_ptr[1] = reg;
        store_be32(tls_window_ptr + 2, value);
        tls_window_ptr += 6;
        tls_window_room -= 6;
        return;
    }
    std::uint8_t bytes[6];
    bytes[0] = 0x08;
    bytes[1] = reg;
    store_be32(bytes + 2, value);
    write_bytes_slow(bytes, 6);
}
void galaxy_gx_write_xf(std::uint32_t hdr, std::uint32_t value) {
    if (__builtin_expect(tls_window_room >= 9, 1)) {
        tls_window_ptr[0] = 0x10;
        store_be32(tls_window_ptr + 1, hdr);
        store_be32(tls_window_ptr + 5, value);
        tls_window_ptr += 9;
        tls_window_room -= 9;
        return;
    }
    std::uint8_t bytes[9];
    bytes[0] = 0x10;
    store_be32(bytes + 1, hdr);
    store_be32(bytes + 5, value);
    write_bytes_slow(bytes, 9);
}
void galaxy_gx_write_indx(std::uint8_t cmd, std::uint16_t indx, std::uint16_t addr) {
    if (__builtin_expect(tls_window_room >= 5, 1)) {
        tls_window_ptr[0] = cmd;
        store_be16(tls_window_ptr + 1, indx);
        store_be16(tls_window_ptr + 3, addr);
        tls_window_ptr += 5;
        tls_window_room -= 5;
        return;
    }
    std::uint8_t bytes[5];
    bytes[0] = cmd;
    store_be16(bytes + 1, indx);
    store_be16(bytes + 3, addr);
    write_bytes_slow(bytes, 5);
}
void galaxy_gx_write_2f32(float x, float y) {
    if (__builtin_expect(tls_window_room >= 8, 1)) {
        store_f32(tls_window_ptr, x);
        store_f32(tls_window_ptr + 4, y);
        tls_window_ptr += 8;
        tls_window_room -= 8;
        return;
    }
    std::uint8_t bytes[8];
    store_f32(bytes, x);
    store_f32(bytes + 4, y);
    write_bytes_slow(bytes, 8);
}
void galaxy_gx_write_3f32(float x, float y, float z) {
    if (__builtin_expect(tls_window_room >= 12, 1)) {
        store_f32(tls_window_ptr, x);
        store_f32(tls_window_ptr + 4, y);
        store_f32(tls_window_ptr + 8, z);
        tls_window_ptr += 12;
        tls_window_room -= 12;
        return;
    }
    std::uint8_t bytes[12];
    store_f32(bytes, x);
    store_f32(bytes + 4, y);
    store_f32(bytes + 8, z);
    write_bytes_slow(bytes, 12);
}
void galaxy_gx_write_xf_f32s(std::uint16_t addr, const float* values, std::uint32_t count) {
    if (!count) return;
    const std::size_t total = 5 + std::size_t{count} * 4;
    const std::uint32_t hdr = (std::uint32_t{count - 1} << 16) | addr;
    if (__builtin_expect(total <= tls_window_room, 1)) {
        std::uint8_t* dst = tls_window_ptr;
        dst[0] = 0x10;
        store_be32(dst + 1, hdr);
        dst += 5;
        for (std::uint32_t i = 0; i < count; ++i) {
            store_f32(dst + i * 4, values[i]);
        }
        tls_window_ptr += total;
        tls_window_room -= total;
        return;
    }
    std::uint8_t hdr_bytes[5];
    hdr_bytes[0] = 0x10;
    store_be32(hdr_bytes + 1, hdr);
    write_bytes_slow(hdr_bytes, 5);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint8_t word[4];
        store_f32(word, values[i]);
        write_bytes_fast(word, 4);
    }
}
void galaxy_gx_write_xf_nrm3x4(std::uint16_t addr, const float (*mtx)[4]) {
    constexpr std::size_t total = 5 + 9 * 4;
    const std::uint32_t hdr = (8u << 16) | addr;
    if (__builtin_expect(total <= tls_window_room, 1)) {
        std::uint8_t* dst = tls_window_ptr;
        dst[0] = 0x10;
        store_be32(dst + 1, hdr);
        store_f32(dst + 5, mtx[0][0]);
        store_f32(dst + 9, mtx[0][1]);
        store_f32(dst + 13, mtx[0][2]);
        store_f32(dst + 17, mtx[1][0]);
        store_f32(dst + 21, mtx[1][1]);
        store_f32(dst + 25, mtx[1][2]);
        store_f32(dst + 29, mtx[2][0]);
        store_f32(dst + 33, mtx[2][1]);
        store_f32(dst + 37, mtx[2][2]);
        tls_window_ptr += total;
        tls_window_room -= total;
        return;
    }
    std::uint8_t bytes[total];
    bytes[0] = 0x10;
    store_be32(bytes + 1, hdr);
    store_f32(bytes + 5, mtx[0][0]);
    store_f32(bytes + 9, mtx[0][1]);
    store_f32(bytes + 13, mtx[0][2]);
    store_f32(bytes + 17, mtx[1][0]);
    store_f32(bytes + 21, mtx[1][1]);
    store_f32(bytes + 25, mtx[1][2]);
    store_f32(bytes + 29, mtx[2][0]);
    store_f32(bytes + 33, mtx[2][1]);
    store_f32(bytes + 37, mtx[2][2]);
    write_bytes_slow(bytes, total);
}
std::uint32_t galaxy_gx_array_address(unsigned attribute, const void* source) {
    if (auto* ctx = bound_context) return ctx->array_address(attribute, source);
    if (galaxy::gx::SecondaryGxStream::active_on_thread()) return galaxy::gx::SecondaryGxStream::array_address(attribute, source);
    return current().array_address(attribute, source);
}

void __GXSendFlushPrim(void) {
    if (!galaxy_gx_sdk_guard()) return;
    const std::size_t pad_bytes = (std::size_t{galaxy_gx_data->vNum} * std::size_t{galaxy_gx_data->vLim} + 3u) & ~std::size_t{3};
    const std::size_t total = 3 + pad_bytes;
    if (__builtin_expect(total <= tls_window_room, 1)) {
        tls_window_ptr[0] = 0x98;
        store_be16(tls_window_ptr + 1, galaxy_gx_data->vNum);
        if (pad_bytes) std::memset(tls_window_ptr + 3, 0, pad_bytes);
        tls_window_ptr += total;
        tls_window_room -= total;
    } else {
        std::uint8_t hdr[3];
        hdr[0] = 0x98;
        store_be16(hdr + 1, galaxy_gx_data->vNum);
        write_bytes_slow(hdr, 3);
        static constexpr std::uint8_t kZeros[256]{};
        std::size_t rem = pad_bytes;
        while (rem) {
            const std::size_t chunk = std::min(rem, sizeof(kZeros));
            write_bytes_fast(kZeros, chunk);
            rem -= chunk;
        }
    }
    galaxy_gx_data->bpSentNot = 1;
}
void GXBegin(GXPrimitive primitive, GXVtxFmt format, u16 count) {
    if (!galaxy_gx_sdk_guard()) return;
    if (galaxy_gx_data->dirtyState) {
        __GXSetDirtyState();
        if (!galaxy_gx_sdk_guard()) return;
    }
    if (!galaxy_gx_data->vNumNot && !galaxy_gx_data->bpSentNot) __GXSendFlushPrim();
    if (__builtin_expect(tls_window_room >= 3, 1)) {
        tls_window_ptr[0] = static_cast<std::uint8_t>(primitive | format);
        store_be16(tls_window_ptr + 1, count);
        tls_window_ptr += 3;
        tls_window_room -= 3;
        return;
    }
    std::uint8_t hdr[3];
    hdr[0] = static_cast<std::uint8_t>(primitive | format);
    store_be16(hdr + 1, count);
    write_bytes_slow(hdr, 3);
}
void GXBeginDisplayList(void* list, u32 bytes) {
    if (!galaxy_gx_sdk_guard()) return;
    if (galaxy_gx_data->dirtyState) __GXSetDirtyState();
    current().begin_list(list, bytes);
}
u32 GXEndDisplayList(void) {
    if (current().recording() && galaxy_gx_sdk_guard() && galaxy_gx_data->dirtyState) __GXSetDirtyState();
    return current().end_list();
}
void GXCallDisplayList(const void* list, u32 bytes) {
    if (!galaxy_gx_sdk_guard()) return;
    if (galaxy_gx_data->dirtyState) {
        __GXSetDirtyState();
        if (!galaxy_gx_sdk_guard()) return;
    }
    if (!galaxy_gx_data->vNumNot && !galaxy_gx_data->bpSentNot) __GXSendFlushPrim();
    if (auto* ctx = bound_context) { ctx->call_list(list, bytes); return; }
    if (galaxy::gx::SecondaryGxStream::active_on_thread()) { galaxy::gx::SecondaryGxStream::call_list(list, bytes); return; }
    current().call_list(list, bytes);
}
void galaxy_gx_draw_jpa_quad(int is_cross) {
    static constexpr std::uint8_t kQuad[11] = {
        0x80, 0x00, 0x04, 0x00, 0x00, 0x01, 0x01, 0x02, 0x02, 0x03, 0x03,
    };
    static constexpr std::uint8_t kQuadCross[19] = {
        0x80, 0x00, 0x08, 0x00, 0x00, 0x01, 0x01, 0x02, 0x02, 0x03, 0x03,
        0x48, 0x00, 0x49, 0x01, 0x4A, 0x02, 0x4B, 0x03,
    };
    if (!galaxy_gx_sdk_guard()) return;
    if (galaxy_gx_data->dirtyState) {
        __GXSetDirtyState();
        if (!galaxy_gx_sdk_guard()) return;
    }
    if (!galaxy_gx_data->vNumNot && !galaxy_gx_data->bpSentNot) __GXSendFlushPrim();
    if (is_cross) {
        write_bytes_fast(kQuadCross, sizeof(kQuadCross));
    } else {
        write_bytes_fast(kQuad, sizeof(kQuad));
    }
}
void galaxy_gx_draw_jpa_quad_mtx0(const float (*mtx)[4], int is_cross) {
    static constexpr std::uint8_t kQuad[11] = {
        0x80, 0x00, 0x04, 0x00, 0x00, 0x01, 0x01, 0x02, 0x02, 0x03, 0x03,
    };
    static constexpr std::uint8_t kQuadCross[19] = {
        0x80, 0x00, 0x08, 0x00, 0x00, 0x01, 0x01, 0x02, 0x02, 0x03, 0x03,
        0x48, 0x00, 0x49, 0x01, 0x4A, 0x02, 0x4B, 0x03,
    };
    if (!galaxy_gx_sdk_guard()) return;
    const std::uint8_t* quad = is_cross ? kQuadCross : kQuad;
    const std::size_t quadSize = is_cross ? sizeof(kQuadCross) : sizeof(kQuad);
    if (__builtin_expect(galaxy_gx_data->dirtyState == 0 &&
                         (galaxy_gx_data->vNumNot != 0 || galaxy_gx_data->bpSentNot != 0) &&
                         (53 + quadSize) <= tls_window_room, 1)) {
        std::uint8_t* dst = tls_window_ptr;
        dst[0] = 0x10;
        store_be32(dst + 1, 11u << 16);
        const float* vals = &mtx[0][0];
        for (std::uint32_t i = 0; i < 12; ++i) {
            store_f32(dst + 5 + i * 4, vals[i]);
        }
        std::memcpy(dst + 53, quad, quadSize);
        tls_window_ptr += 53 + quadSize;
        tls_window_room -= 53 + quadSize;
        return;
    }
    galaxy_gx_write_xf_f32s(0, &mtx[0][0], 12);
    if (galaxy_gx_data->dirtyState) {
        __GXSetDirtyState();
        if (!galaxy_gx_sdk_guard()) return;
    }
    if (!galaxy_gx_data->vNumNot && !galaxy_gx_data->bpSentNot) __GXSendFlushPrim();
    write_bytes_fast(quad, quadSize);
}
void galaxy_gx_draw_jpa_quad_batch(const float (*mtxs)[3][4], const std::uint8_t (*colors)[4],
                                   std::uint32_t count, int is_cross, int use_clr0) {
    if (!count || count > 10 || !galaxy_gx_sdk_guard()) return;
    // Emit K contiguous 3x4 matrices into XF 0x0000..0x0000+12*K-1 in <=16-word 0x10 commands.
    const float* vals = &mtxs[0][0][0];
    const std::uint32_t totalWords = count * 12u;
    const std::uint32_t numCmds = (totalWords + 15u) / 16u;
    const std::size_t mtxBytes = std::size_t{totalWords} * 4u + std::size_t{numCmds} * 5u;
    auto emit_mtxs = [&](std::uint8_t* dst) {
        std::uint32_t off = 0;
        while (off < totalWords) {
            const std::uint32_t chunk = std::min<std::uint32_t>(16u, totalWords - off);
            dst[0] = 0x10;
            store_be32(dst + 1, ((chunk - 1u) << 16) | off);
            dst += 5;
            for (std::uint32_t i = 0; i < chunk; ++i) {
                store_f32(dst + i * 4, vals[off + i]);
            }
            dst += chunk * 4u;
            off += chunk;
        }
    };
    if (__builtin_expect(mtxBytes <= tls_window_room, 1)) {
        emit_mtxs(tls_window_ptr);
        tls_window_ptr += mtxBytes;
        tls_window_room -= mtxBytes;
    } else {
        std::uint8_t tmp[120 * 4 + 8 * 5];
        emit_mtxs(tmp);
        write_bytes_slow(tmp, mtxBytes);
    }

    if (galaxy_gx_data->dirtyState) {
        __GXSetDirtyState();
        if (!galaxy_gx_sdk_guard()) return;
    }
    if (!galaxy_gx_data->vNumNot && !galaxy_gx_data->bpSentNot) __GXSendFlushPrim();

    const std::uint32_t vertsPerPtcl = is_cross ? 8u : 4u;
    const std::uint16_t nVerts = static_cast<std::uint16_t>(count * vertsPerPtcl);
    const std::size_t vtxStride = use_clr0 ? 7u : 3u;
    const std::size_t quadBytes = 3u + std::size_t{nVerts} * vtxStride;
    auto emit_quads = [&](std::uint8_t* dst) {
        dst[0] = 0x80; // GX_QUADS | GX_VTXFMT0
        store_be16(dst + 1, nVerts);
        dst += 3;
        if (!use_clr0) {
            for (std::uint32_t k = 0; k < count; ++k) {
                const std::uint8_t m = static_cast<std::uint8_t>(k * 3u);
                dst[0] = m; dst[1] = 0x00; dst[2] = 0x00;
                dst[3] = m; dst[4] = 0x01; dst[5] = 0x01;
                dst[6] = m; dst[7] = 0x02; dst[8] = 0x02;
                dst[9] = m; dst[10] = 0x03; dst[11] = 0x03;
                dst += 12;
                if (is_cross) {
                    dst[0] = m; dst[1] = 0x48; dst[2] = 0x00;
                    dst[3] = m; dst[4] = 0x49; dst[5] = 0x01;
                    dst[6] = m; dst[7] = 0x4A; dst[8] = 0x02;
                    dst[9] = m; dst[10] = 0x4B; dst[11] = 0x03;
                    dst += 12;
                }
            }
        } else {
            for (std::uint32_t k = 0; k < count; ++k) {
                const std::uint8_t m = static_cast<std::uint8_t>(k * 3u);
                const std::uint8_t r = colors[k][0];
                const std::uint8_t g = colors[k][1];
                const std::uint8_t b = colors[k][2];
                const std::uint8_t a = colors[k][3];
                dst[0]  = m; dst[1]  = 0x00; dst[2]  = r; dst[3]  = g; dst[4]  = b; dst[5]  = a; dst[6]  = 0x00;
                dst[7]  = m; dst[8]  = 0x01; dst[9]  = r; dst[10] = g; dst[11] = b; dst[12] = a; dst[13] = 0x01;
                dst[14] = m; dst[15] = 0x02; dst[16] = r; dst[17] = g; dst[18] = b; dst[19] = a; dst[20] = 0x02;
                dst[21] = m; dst[22] = 0x03; dst[23] = r; dst[24] = g; dst[25] = b; dst[26] = a; dst[27] = 0x03;
                dst += 28;
                if (is_cross) {
                    dst[0]  = m; dst[1]  = 0x48; dst[2]  = r; dst[3]  = g; dst[4]  = b; dst[5]  = a; dst[6]  = 0x00;
                    dst[7]  = m; dst[8]  = 0x49; dst[9]  = r; dst[10] = g; dst[11] = b; dst[12] = a; dst[13] = 0x01;
                    dst[14] = m; dst[15] = 0x4A; dst[16] = r; dst[17] = g; dst[18] = b; dst[19] = a; dst[20] = 0x02;
                    dst[21] = m; dst[22] = 0x4B; dst[23] = r; dst[24] = g; dst[25] = b; dst[26] = a; dst[27] = 0x03;
                    dst += 28;
                }
            }
        }
    };
    if (__builtin_expect(quadBytes <= tls_window_room, 1)) {
        emit_quads(tls_window_ptr);
        tls_window_ptr += quadBytes;
        tls_window_room -= quadBytes;
    } else {
        std::uint8_t tmp[3 + 10 * 8 * 7];
        emit_quads(tmp);
        write_bytes_slow(tmp, quadBytes);
    }
}
void galaxy_gx_write_instanced_mtxs(const float* const* pos_mtxs, const float* const* nrm_mtxs,
                                    std::uint32_t count) {
    if (!count || count > 10 || !galaxy_gx_sdk_guard()) return;
    const std::uint32_t posWords = count * 12u;
    const std::uint32_t nrmWords = count * 9u;
    const std::uint32_t posCmds = (posWords + 15u) / 16u;
    const std::uint32_t nrmCmds = (nrmWords + 15u) / 16u;
    const std::size_t totalBytes =
        std::size_t{posWords + nrmWords} * 4u + std::size_t{posCmds + nrmCmds} * 5u;
    auto emit_all = [&](std::uint8_t* dst) {
        // Pack PosMtxs contiguously into XF 0x0000..
        float posFlat[120];
        for (std::uint32_t k = 0; k < count; ++k) {
            std::memcpy(posFlat + k * 12u, pos_mtxs[k], 12u * sizeof(float));
        }
        std::uint32_t off = 0;
        while (off < posWords) {
            const std::uint32_t chunk = std::min<std::uint32_t>(16u, posWords - off);
            dst[0] = 0x10;
            store_be32(dst + 1, ((chunk - 1u) << 16) | off);
            dst += 5;
            for (std::uint32_t i = 0; i < chunk; ++i) {
                store_f32(dst + i * 4, posFlat[off + i]);
            }
            dst += chunk * 4u;
            off += chunk;
        }
        // Pack NrmMtxs contiguously into XF 0x0400..
        float nrmFlat[90];
        for (std::uint32_t k = 0; k < count; ++k) {
            std::memcpy(nrmFlat + k * 9u, nrm_mtxs[k], 9u * sizeof(float));
        }
        off = 0;
        while (off < nrmWords) {
            const std::uint32_t chunk = std::min<std::uint32_t>(16u, nrmWords - off);
            dst[0] = 0x10;
            store_be32(dst + 1, ((chunk - 1u) << 16) | (0x0400u + off));
            dst += 5;
            for (std::uint32_t i = 0; i < chunk; ++i) {
                store_f32(dst + i * 4, nrmFlat[off + i]);
            }
            dst += chunk * 4u;
            off += chunk;
        }
    };
    if (__builtin_expect(totalBytes <= tls_window_room, 1)) {
        emit_all(tls_window_ptr);
        tls_window_ptr += totalBytes;
        tls_window_room -= totalBytes;
    } else {
        std::uint8_t tmp[(120 + 90) * 4 + (8 + 6) * 5];
        emit_all(tmp);
        write_bytes_slow(tmp, totalBytes);
    }
}
void galaxy_gx_flush_dirty_state(void) {
    if (!galaxy_gx_sdk_guard()) return;
    if (galaxy_gx_data->dirtyState) __GXSetDirtyState();
}
void GXSetMisc(GXMiscToken token, u32 value) {
    if (!galaxy_gx_sdk_guard()) return;
    switch (token) {
    case GX_MT_NULL: break;
    case GX_MT_XF_FLUSH:
        galaxy_gx_data->vNum = static_cast<u16>(value);
        galaxy_gx_data->vNumNot = !galaxy_gx_data->vNum;
        galaxy_gx_data->bpSentNot = 1;
        if (galaxy_gx_data->vNum) galaxy_gx_data->dirtyState |= 8;
        break;
    case GX_MT_DL_SAVE_CONTEXT:
        if (!galaxy::gx::SecondaryGxStream::active_on_thread() && current().recording()) {
            current().fail(galaxy::gx::NativeError::unsupported_state); return;
        }
        galaxy_gx_data->dlSaveContext = value != 0;
        break;
    default: object_context().fail(galaxy::gx::NativeError::unsupported_state); break;
    }
}
GXDrawSyncCallback GXSetDrawSyncCallback(GXDrawSyncCallback callback) { return current().set_draw_sync_callback(callback); }
GXDrawDoneCallback GXSetDrawDoneCallback(GXDrawDoneCallback callback) { return current().set_draw_done_callback(callback); }
void GXSetDrawSync(u16 token) { galaxy_gx_data->bpSentNot = GX_FALSE; current().signal_draw_sync(token); }
void galaxy_gx_set_effect_draw_sync(u16 token, const void* effect) {
    galaxy_gx_data->bpSentNot = GX_FALSE;
    current().signal_draw_sync(token, effect);
}
void GXSetDrawDone() { current().signal_draw_done(); }
void GXDrawDone() { current().signal_draw_done(); }
// GPU-side pipeline syncs: the CPU never waits for them, and this decoder already
// applies copies and mode changes in FIFO order.
void GXPixModeSync() { galaxy_gx_data->bpSentNot = GX_FALSE; if (!galaxy::gx::SecondaryGxStream::active_on_thread() && !current().recording()) current().pipeline_sync(); }
void GXTexModeSync() { galaxy_gx_data->bpSentNot = GX_FALSE; if (!galaxy::gx::SecondaryGxStream::active_on_thread() && !current().recording()) current().pipeline_sync(); }
GXBool GXGetCPUFifo(GXFifoObj*) { return GX_FALSE; }
void GXGetFifoPtrs(const GXFifoObj*, void**, void**) { throw std::logic_error("native renderer has no memory-mapped GPU FIFO"); }
void GXEnableBreakPt(void*) { throw std::logic_error("native renderer has no hardware FIFO breakpoints"); }
void GXDisableBreakPt() {}
void GXFlush(void) {
    if (!galaxy_gx_sdk_guard()) return;
    __GXSetDirtyState();
    for (unsigned i = 0; i < 8; ++i) galaxy_gx_write_u32(0);
    if (!galaxy::gx::SecondaryGxStream::active_on_thread() && !current().recording()) current().finish();
}
}

extern "C" {
GXFifoObj* galaxy_gx_startup_fifo(void* data,u32 size) {
    return current().initialize_startup_fifo(data,size);
}
int galaxy_gx_startup_source(const void* data,u32 bytes) {
    try {return object_context().retain_startup_source(data,bytes);}
    catch(...) {object_context().fail(galaxy::gx::NativeError::processing_exception);return 0;}
}
void GXPokeAlphaMode(GXCompare function,u8 threshold) {
    if (!galaxy_gx_sdk_guard() || !galaxy_gx_state_check(static_cast<unsigned>(function)<=7)) return;
    current().set_poke_register(3,(static_cast<u16>(function)<<8)|threshold);
}
void GXPokeAlphaRead(GXAlphaReadMode mode) {
    if (!galaxy_gx_sdk_guard() || !galaxy_gx_state_check(static_cast<unsigned>(mode)<=2)) return;
    current().set_poke_register(4,static_cast<u16>(mode)|4);
}
void GXPokeAlphaUpdate(GXBool enabled) {
    if (!galaxy_gx_sdk_guard() || !galaxy_gx_state_check(enabled<=1)) return;
    u32 reg=current().poke_registers()[1];SC_PE_CMODE0_SET_ALPHA_MASK(reg,enabled);
    current().set_poke_register(1,reg);
}
void GXPokeColorUpdate(GXBool enabled) {
    if (!galaxy_gx_sdk_guard() || !galaxy_gx_state_check(enabled<=1)) return;
    u32 reg=current().poke_registers()[1];SC_PE_CMODE0_SET_COLOR_MASK(reg,enabled);
    current().set_poke_register(1,reg);
}
void GXPokeDither(GXBool enabled) {
    if (!galaxy_gx_sdk_guard() || !galaxy_gx_state_check(enabled<=1)) return;
    u32 reg=current().poke_registers()[1];SC_PE_CMODE0_SET_DITHER_ENABLE(reg,enabled);
    current().set_poke_register(1,reg);
}
void GXPokeBlendMode(GXBlendMode type,GXBlendFactor source,GXBlendFactor destination,GXLogicOp operation) {
    if (!galaxy_gx_sdk_guard() || !galaxy_gx_state_check(static_cast<unsigned>(type)<=3 &&
        static_cast<unsigned>(source)<=7 && static_cast<unsigned>(destination)<=7 && static_cast<unsigned>(operation)<=15)) return;
    u32 reg=current().poke_registers()[1];
    SC_PE_CMODE0_SET_BLEND_ENABLE(reg,type==GX_BM_BLEND||type==GX_BM_SUBTRACT);
    SC_PE_CMODE0_SET_BLENDOP(reg,type==GX_BM_SUBTRACT);SC_PE_CMODE0_SET_LOGICOP_ENABLE(reg,type==GX_BM_LOGIC);
    SC_PE_CMODE0_SET_LOGICOP(reg,operation);SC_PE_CMODE0_SET_SFACTOR(reg,source);SC_PE_CMODE0_SET_DFACTOR(reg,destination);
    current().set_poke_register(1,reg);
}
void GXPokeDstAlpha(GXBool enabled,u8 alpha) {
    if (!galaxy_gx_sdk_guard() || !galaxy_gx_state_check(enabled<=1)) return;
    current().set_poke_register(2,alpha|(static_cast<u16>(enabled)<<8));
}
void GXPokeZMode(GXBool enabled,GXCompare function,GXBool update) {
    if (!galaxy_gx_sdk_guard() || !galaxy_gx_state_check(enabled<=1 && update<=1 && static_cast<unsigned>(function)<=7)) return;
    current().set_poke_register(0,enabled|(static_cast<u16>(function)<<1)|(static_cast<u16>(update)<<4));
}
void GXSetGPMetric(GXPerf0 first,GXPerf1 second) {
    if (!galaxy_gx_sdk_guard()) return;
    if(first!=GX_PERF0_NONE||second!=GX_PERF1_NONE) {object_context().fail(galaxy::gx::NativeError::unsupported_state);return;}
    galaxy_gx_data->perf0=first;galaxy_gx_data->perf1=second;
}
void GXClearGPMetric() {
    if (!galaxy_gx_sdk_guard()) return;
    if(galaxy_gx_data->perf0!=GX_PERF0_NONE||galaxy_gx_data->perf1!=GX_PERF1_NONE)
        object_context().fail(galaxy::gx::NativeError::unsupported_state);
}
}
