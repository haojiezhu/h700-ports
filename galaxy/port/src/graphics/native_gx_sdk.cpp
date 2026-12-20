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
thread_local galaxy::gx::NativeGx* bound_context = nullptr;
// Cache maintenance may run on any thread; it reaches the one bound context here.
std::mutex write_report_mutex;
galaxy::gx::NativeGx* write_report_context = nullptr;
void report_cpu_write(const void* data, std::size_t bytes) {
    std::lock_guard<std::mutex> lock(write_report_mutex);
    if (write_report_context && bytes) write_report_context->note_cpu_write(data, bytes);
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
    static constexpr std::chrono::microseconds spin_limit{50};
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

extern "C" { GXData* const __GXData = &sdk_data; }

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
    RegistryMutex mutex;
    const std::thread::id owner = std::this_thread::get_id();
    std::atomic<std::thread::id> decoder{owner};
    // Views read across reader calls (draw callbacks, in-place display lists);
    // releases from threads other than the decoder wait until none remain. Counting a
    // borrow needs no lock: a release checks the count and erases under the lock, and
    // views are looked up under it, so a borrow counted after that check finds no region.
    // A waiting release counts itself first, so a return that sees none skips the notify.
    std::atomic<unsigned> borrowers{0}, release_waiters{0};
    std::condition_variable_any borrows_done;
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
    // Advanced by every region removal; regions never change once added, so a lookup
    // cached under an unchanged value is still exact. The id tells registries apart.
    std::atomic<std::uint64_t> removals{0};
    // Advanced by every region addition: memory found outside every region stays outside
    // while it is unchanged.
    std::atomic<std::uint64_t> additions{0};
    const std::uint64_t id = next_id();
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
        if (token_ && registry->owner == std::this_thread::get_id() && !registry->reading && registry->before_release)
            registry->before_release();
        std::unique_lock<RegistryMutex> lock(registry->mutex);
        if (registry->decoder.load() != std::this_thread::get_id()) {
            ++registry->release_waiters;
            registry->borrows_done.wait(lock, [&] { return registry->borrowers == 0; });
            --registry->release_waiters;
        }
        if (registry->owner == std::this_thread::get_id() && registry->reading)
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
    std::uint64_t submitted = 0, completed = 0;
    std::thread::id decode_thread = std::this_thread::get_id();
    std::uint64_t frame = 0; // Display copies so far.
    bool running_syncs = false;
    int sync_snapshot = -1; // Snapshot of the draw-sync callback running now.
    std::thread::id thread = std::this_thread::get_id();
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
    if (impl_->running_syncs || impl_->deferred_syncs.empty()) return;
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
        std::this_thread::get_id() == impl_->thread) submit_staged();
    if (this->error() != NativeError::none) return;
    if (impl_->forgiving && (error == NativeError::invalid_source || error == NativeError::missing_source ||
                             error == NativeError::wrong_encoding)) {
        report_ignored(error);
        return;
    }
    auto none = NativeError::none;
    if (impl_->error.compare_exchange_strong(none, error)) report_failure(error_name(error));
}
void NativeGx::forgive_bad_sources() noexcept { impl_->forgiving = true; }
NativeError NativeGx::error() const {
    const auto latched = impl_->error.load(std::memory_order_acquire);
    if (latched != NativeError::none) return latched;
    const auto mutation = impl_->registry->mutation_error.load(std::memory_order_acquire);
    if (mutation != NativeError::none) return mutation;
    // The decode thread latches decoder failures into error itself; without it the
    // decoder belongs to the owner, and loading threads see only latched failures.
    if (impl_->threaded || std::this_thread::get_id() != impl_->thread) return NativeError::none;
    if (impl_->decoder.status().error == Error::processing_exception) return NativeError::processing_exception;
    return impl_->decoder.status() ? NativeError::none : NativeError::decoder_failure;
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

NativeSource NativeGx::register_source(const void* source, std::size_t bytes, SourceEncoding encoding) {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    galaxy::compat::HostAllocationScope platform_allocations;
    if (error() != NativeError::none) return {};
    auto& registry = *impl_->registry;
    // Reentrancy is owner-thread state; loading threads only need a healthy context.
    if (std::this_thread::get_id() == impl_->thread && (impl_->dispatching || registry.reading)) {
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
            static_cast<const std::uint8_t*>(source), bytes, encoding, nullptr, ++registry.generations}).first;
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
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    galaxy::compat::HostAllocationScope allocations;
    if (error() != NativeError::none) return {};
    if (std::this_thread::get_id() == impl_->thread && (impl_->dispatching || impl_->registry->reading)) {
        fail(NativeError::reentrant_call); return {};
    }
    const auto key = reinterpret_cast<std::uintptr_t>(data);
    const auto found = impl_->registry->shared.find(key);
    if (found != impl_->registry->shared.end()) if (auto lease = found->second.lock()) {
        const auto region = impl_->registry->at_address(lease->token());
        if (region != impl_->registry->regions.end() && region->first == lease->token() &&
            bytes <= region->second.size && region->second.encoding == encoding)
            return lease;
        fail(NativeError::overlapping_source); return {};
    }
    auto lease = register_source(data, bytes, encoding);
    if (!lease) return {};
    auto result = std::make_shared<NativeSource>(std::move(lease));
    impl_->registry->shared.emplace(key, result);
    return result;
}
ByteView NativeGx::view(std::uint32_t address, std::size_t bytes) {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    if (error() != NativeError::none) return {};
    const auto found = impl_->registry->at_address(address);
    if (found == impl_->registry->regions.end()) return {};
    const auto& region = found->second;
    const auto offset = std::size_t{address - found->first};
    if (region.encoding != SourceEncoding::canonical_big_endian ||
        offset > region.size || bytes > region.size - offset) return {};
    return {region.data + offset, bytes};
}

MemoryArrayView NativeGx::array_view(std::uint32_t address) {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    if (error() != NativeError::none || !impl_->drawing ||
        impl_->decode_thread != std::this_thread::get_id()) return {};
    const auto found = impl_->registry->at_address(address);
    if (found == impl_->registry->regions.end()) return {};
    const auto& region = found->second;
    const auto offset = std::size_t{address - found->first};
    const auto unit = region.encoding == SourceEncoding::canonical_big_endian ? 0u :
        region.encoding == SourceEncoding::native_u16 ? 2u : 4u;
    if (offset >= region.size || (unit && offset % unit)) return {};
    // ForwardSink holds a borrow until the draw callback returns.
    MemoryArrayView array{{region.data + offset, region.size - offset}, static_cast<std::uint8_t>(unit)};
    array.generation = region.generation;
    return array;
}
ByteView NativeGx::begin_borrow(std::uint32_t address, std::size_t bytes) {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    const auto found = view(address, bytes);
    if (found.data && found.size == bytes) { ++impl_->registry->borrowers; return found; }
    return {};
}
void NativeGx::end_borrow() { impl_->registry->return_borrow(); }
std::uint64_t NativeGx::source_generation(const void* data) {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    const auto found = impl_->registry->containing(reinterpret_cast<std::uintptr_t>(data));
    return found == impl_->registry->regions.end() ? 0 : found->second.generation;
}
void NativeGx::note_cpu_write(const void* data, std::size_t bytes) {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    auto& registry = *impl_->registry;
    const auto begin = reinterpret_cast<std::uintptr_t>(data);
    registry.by_pointer.overlapping(begin, bytes, [&](SourceRegistry::Regions::iterator region) {
        region->second.generation = ++registry.generations;
        return false;
    });
}

bool NativeGx::copy(std::uint32_t address, std::uint8_t* output, std::size_t bytes) {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    if (error() != NativeError::none || (bytes && !output)) return false;
    auto& registry = *impl_->registry;
    const auto found = registry.at_address(address);
    if (found == registry.regions.end()) return false;
    const auto& region = found->second;
    const auto offset = std::size_t{address - found->first};
    if (offset > region.size || bytes > region.size - offset) return false;
    if (!bytes) return true;
    if (region.encoding == SourceEncoding::canonical_big_endian) {
        std::memcpy(output, region.data + offset, bytes);
        return true;
    }
    const auto unit = region.encoding == SourceEncoding::native_u16 ? 2u : 4u;
    std::size_t i = 0;
    const auto copy_byte = [&] {
        const auto position = offset + i;
        const auto start = position - position % unit;
        std::uint32_t word;
        if (unit == 2) {
            std::uint16_t short_word;
            std::memcpy(&short_word, region.data + start, 2);
            word = short_word;
        } else {
            std::memcpy(&word, region.data + start, 4);
        }
        output[i++] = static_cast<std::uint8_t>(word >> (8 * (unit - 1 - position % unit)));
    };
    while (i < bytes && (offset + i) % unit) copy_byte();
    if (unit == 2) {
        for (; bytes - i >= 2; i += 2) {
            std::uint16_t word;
            std::memcpy(&word, region.data + offset + i, 2);
            output[i] = static_cast<std::uint8_t>(word >> 8);
            output[i + 1] = static_cast<std::uint8_t>(word);
        }
    } else {
        for (; bytes - i >= 4; i += 4) {
            std::uint32_t word;
            std::memcpy(&word, region.data + offset + i, 4);
            static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "native words are serialized by byte swap");
            word = __builtin_bswap32(word);
            std::memcpy(output + i, &word, 4);
        }
    }
    while (i < bytes) copy_byte();
    return true;
}

bool NativeGx::retain_startup_source(const void* data, std::size_t size) {
    galaxy::compat::HostAllocationScope platform_allocations;
    if (!enter_sdk()) return false;
    for (const auto& source:impl_->startup_sources)
        if (source.data==data && source.size==size) return true;
    auto lease=register_source(data,size,SourceEncoding::canonical_big_endian);
    if (!lease) return false;
    impl_->startup_sources.push_back({data,size,std::move(lease)});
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
    if (error() != NativeError::none) return false;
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
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    // Reentrancy is owner-thread state; loading threads only need a healthy context.
    if (std::this_thread::get_id() == impl_->thread ? !enter_sdk() : error() != NativeError::none) return 0;
    if (!pointer_range(source, bytes)) { fail(NativeError::invalid_source); return 0; }
    const auto pointer = reinterpret_cast<std::uintptr_t>(source);
    const auto found = impl_->registry->containing(pointer);
    if (found != impl_->registry->regions.end()) {
        const auto offset = pointer - reinterpret_cast<std::uintptr_t>(found->second.data);
        if (found->second.encoding != SourceEncoding::canonical_big_endian) { fail(NativeError::wrong_encoding); return 0; }
        if (bytes > found->second.size - offset) { fail(NativeError::invalid_source); return 0; }
        const auto token = found->first + static_cast<std::uint32_t>(offset);
        // BP texture addresses hold token >> 5 in 24 bits.
        if ((token & 31) || token >= 0x20000000) { fail(NativeError::invalid_source); return 0; }
        return token;
    }
    fail(NativeError::missing_source);
    return 0;
}
void* NativeGx::canonical_pointer(std::uint32_t token, std::size_t bytes) noexcept {
    std::lock_guard<RegistryMutex> lock(impl_->registry->mutex);
    if (error() != NativeError::none) return nullptr;
    if (impl_->dispatching && std::this_thread::get_id() == impl_->thread) { fail(NativeError::reentrant_call); return nullptr; }
    auto found = impl_->registry->regions.upper_bound(token);
    if (found == impl_->registry->regions.begin()) { fail(NativeError::missing_source); return nullptr; }
    --found;
    const auto offset = std::size_t{token - found->first};
    const auto& region = found->second;
    if (region.encoding != SourceEncoding::canonical_big_endian) { fail(NativeError::wrong_encoding); return nullptr; }
    if (offset >= region.size || bytes > region.size - offset) { fail(NativeError::missing_source); return nullptr; }
    return const_cast<std::uint8_t*>(region.data + offset);
}

void NativeGx::close_window() noexcept {
    if (!window_) return;
    if (window_recording_) impl_->recorded = static_cast<std::size_t>(window_ - impl_->recording);
    else impl_->staged_used = static_cast<std::size_t>(window_ - impl_->staged.data());
    window_ = nullptr; window_room_ = 0;
}
// Plain writes need no checks while no error is latched and no backend call or
// resource callback runs; every change of those, of the buffer or of its use
// closes the window first.
void NativeGx::open_window() noexcept {
    close_window();
    if (impl_->error != NativeError::none || impl_->dispatching || impl_->resource_callback) return;
    if (impl_->recording) {
        window_recording_ = true;
        window_ = impl_->recording + impl_->recorded;
        window_room_ = impl_->capacity - impl_->recorded;
    } else if (!impl_->staged.empty()) {
        window_recording_ = false;
        window_ = impl_->staged.data() + impl_->staged_used;
        window_room_ = impl_->staged.size() - impl_->staged_used;
    }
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
    {
        std::unique_lock<std::mutex> lock(impl_->jobs_mutex);
        // Bounded lag: the owner waits rather than queueing unbounded work and memory.
        impl_->jobs_done.wait(lock, [&] { return impl_->jobs.size() < 256 || impl_->stopping; });
        impl_->jobs.push_back(std::move(job));
        ++impl_->submitted;
    }
    impl_->jobs_ready.notify_one();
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
            job.lists.swap(impl_->staged_lists);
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
    if (!impl_->threaded || std::this_thread::get_id() != impl_->thread) return;
    submit_staged();
    std::unique_lock<std::mutex> lock(impl_->jobs_mutex);
    const auto target = impl_->submitted;
    impl_->jobs_done.wait(lock, [&] { return impl_->completed >= target; });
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
        std::size_t at = 0;
        for (const auto& [offset, size] : job.lists) {
            if (offset > at && !impl_->decoder.feed({job.bytes.data() + at, offset - at})) break;
            if (!impl_->decoder.call_display_list({job.bytes.data() + offset, size}, true)) break;
            at = offset + size;
        }
        if (at < job.bytes.size() && impl_->decoder.status()) impl_->decoder.feed({job.bytes.data() + at, job.bytes.size() - at});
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
    if (impl_->threaded || !impl_->bound || std::this_thread::get_id() != impl_->thread)
        throw std::logic_error("GX worker requires the bound owner thread");
    galaxy::compat::HostAllocationScope host;
    if (!finish()) throw std::runtime_error("native GX command stream failed before worker start");
    impl_->stopping = false; impl_->worker_started = false;
    impl_->threaded = true;
    impl_->worker = std::thread([this, start = std::move(start), stop = std::move(stop)] {
        galaxy::compat::HostAllocationScope host;
        impl_->decode_thread = std::this_thread::get_id();
        impl_->registry->decoder = impl_->decode_thread;
        try { start(); } catch (...) { fail(NativeError::processing_exception); }
        { std::lock_guard<std::mutex> lock(impl_->jobs_mutex); impl_->worker_started = true; }
        impl_->jobs_done.notify_all();
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(impl_->jobs_mutex);
                impl_->jobs_ready.wait(lock, [&] { return impl_->stopping || !impl_->jobs.empty(); });
                if (impl_->jobs.empty()) break;
                job = std::move(impl_->jobs.front());
                impl_->jobs.pop_front();
            }
            run_job(job);
            {
                std::lock_guard<std::mutex> lock(impl_->jobs_mutex);
                ++impl_->completed;
                if (job.bytes.capacity() >= (64u << 10) && impl_->spare.size() < 8) { job.bytes.clear(); impl_->spare.push_back(std::move(job.bytes)); }
            }
            impl_->jobs_done.notify_all();
        }
        try { stop(); } catch (...) { fail(NativeError::processing_exception); }
    });
    std::unique_lock<std::mutex> lock(impl_->jobs_mutex);
    impl_->jobs_done.wait(lock, [&] { return impl_->worker_started; });
}
void NativeGx::stop_worker() {
    if (!impl_->threaded) return;
    galaxy::compat::HostAllocationScope host;
    drain();
    { std::lock_guard<std::mutex> lock(impl_->jobs_mutex); impl_->stopping = true; }
    impl_->jobs_ready.notify_all();
    impl_->worker.join();
    impl_->threaded = false;
    impl_->decode_thread = impl_->thread;
    impl_->registry->decoder = impl_->thread;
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

namespace {
// The region each attribute last resolved to, per thread: J3D binds the same arrays draw
// after draw, and this skips the registry lock and lookup.
struct ArrayHit { std::uint64_t registry = 0, removals = 0; std::uintptr_t begin = 0, end = 0; std::uint32_t token = 0, unit = 1; };
thread_local std::array<ArrayHit, 16> array_hits;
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
    if (attribute <= 15) {
        const auto& hit = array_hits[attribute];
        if (hit.registry == registry.id && hit.removals == registry.removals.load(std::memory_order_acquire) &&
            pointer - hit.begin < hit.end - hit.begin && (pointer - hit.begin) % hit.unit == 0 && !impl_->dispatching &&
            !impl_->resource_callback && error() == NativeError::none)
            return hit.token + static_cast<std::uint32_t>(pointer - hit.begin);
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
        array_hits[attribute] = {registry.id, registry.removals.load(std::memory_order_relaxed), begin, begin + found->second.size,
                                 found->first, unit};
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
    // Held only for the lookup: staging may wait on the worker, which locks it per draw.
    std::unique_lock<RegistryMutex> lock(registry.mutex, std::defer_lock);
    galaxy::compat::HostAllocationScope platform_allocations;
    std::uint32_t token = 0;
    if (impl_->threaded && bytes && bytes <= impl_->limits.decoder.max_display_list_bytes && hit.registry == registry.id &&
        hit.stamp == (hit.registered ? registry.removals : registry.additions).load(std::memory_order_acquire) &&
        pointer - hit.begin < hit.end - hit.begin && bytes <= hit.end - pointer && !(recording() && !hit.registered) &&
        !impl_->dispatching && !impl_->resource_callback && error() == NativeError::none) {
        if (hit.registered) token = hit.token + static_cast<std::uint32_t>(pointer - hit.begin);
    } else {
        lock.lock();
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
        if (impl_->threaded) lock.unlock();
    }
    // A registered list is a FIFO call command, ordered with the staged bytes, as is a
    // worker-mode copy of an unregistered one.
    if (!recording() && !token && !impl_->threaded && !finish()) return;
    if (token || recording()) {
        const auto size = static_cast<std::uint32_t>(bytes);
        const std::uint8_t command[] = {0x40, static_cast<std::uint8_t>(token >> 24),
            static_cast<std::uint8_t>(token >> 16), static_cast<std::uint8_t>(token >> 8), static_cast<std::uint8_t>(token),
            static_cast<std::uint8_t>(size >> 24), static_cast<std::uint8_t>(size >> 16),
            static_cast<std::uint8_t>(size >> 8), static_cast<std::uint8_t>(size)};
        write({command, sizeof(command)});
    } else if (impl_->threaded) {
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
            impl_->staged_lists.emplace_back(used, bytes);
        } catch (...) { fail(NativeError::processing_exception); open_window(); return; }
        if (bytes) std::memcpy(staged.data() + used, source, bytes);
        used += bytes;
        open_window();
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
}

NativeGxBinding::NativeGxBinding(NativeGx& context) : context_(context) {
    if (context.impl_->thread != std::this_thread::get_id() || bound_context || !binding_mutex.try_lock())
        throw std::logic_error("GX SDK binding requires its owner thread and exclusive context");
    abort_requested.store(false, std::memory_order_release);
    sdk_data = context.impl_->cache;
    bound_context = &context;
    process_context.store(&context, std::memory_order_release);
    { std::lock_guard<std::mutex> lock(write_report_mutex); write_report_context = &context; }
    galaxy::platform::cpu_write_report.store(&report_cpu_write, std::memory_order_release);
    context.impl_->bound = true;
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
    context_.impl_->cache = sdk_data;
    context_.impl_->bound = false;
    galaxy::platform::cpu_write_report.store(nullptr, std::memory_order_release);
    { std::lock_guard<std::mutex> lock(write_report_mutex); write_report_context = nullptr; }
    process_context.store(nullptr, std::memory_order_release);
    bound_context = nullptr;
    binding_mutex.unlock();
}
} // namespace galaxy::gx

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
    if (!condition) current().fail(galaxy::gx::NativeError::invalid_source);
    return condition && current().error() == galaxy::gx::NativeError::none;
}
int galaxy_gx_dirty_allowed(u32 state) {
    if (state & ~u32{0x1fffff1f}) current().fail(galaxy::gx::NativeError::unsupported_state);
    return current().error() == galaxy::gx::NativeError::none;
}
int galaxy_gx_sdk_guard(void) { return current().enter_sdk(); }
int galaxy_gx_object_guard(void) {
    return bound_context ? bound_context->enter_sdk() : object_context().error() == galaxy::gx::NativeError::none;
}
void galaxy_gx_clear_efb(int x, int y, int width, int height, u8 r, u8 g, u8 b, u8 a) {
    current().clear_efb(x,y,width,height,{{r,g,b,a}});
}
void galaxy_gx_request_abort(void) { galaxy::gx::request_gpu_abort(); }
void galaxy_gx_complete_draw_syncs(void) { current().complete_draw_syncs(); }
int galaxy_gx_begin_resource_callback(void) { return current().begin_resource_callback(); }
int galaxy_gx_end_resource_callback(void) { return current().end_resource_callback(); }
void galaxy_gx_texture_unsupported(void) { current().fail(galaxy::gx::NativeError::unsupported_state); }
void galaxy_gx_texture_exception(void) { current().fail(galaxy::gx::NativeError::processing_exception); }
int galaxy_gx_texture_check(int condition) {
    if (!condition) object_context().fail(galaxy::gx::NativeError::invalid_source);
    return condition && object_context().error() == galaxy::gx::NativeError::none;
}
u32 galaxy_gx_texture_address(const void* source, u32 bytes) { return object_context().canonical_address(source, bytes); }
void* galaxy_gx_texture_pointer(u32 token, u32 bytes) { return object_context().canonical_pointer(token, bytes); }
void galaxy_gx_write_u8(std::uint8_t value) { current().put(&value, 1); }
void galaxy_gx_write_u16(std::uint16_t value) {
    const std::uint8_t bytes[] = {static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)};
    current().put(bytes, sizeof(bytes));
}
void galaxy_gx_write_u32(std::uint32_t value) {
    const std::uint8_t bytes[] = {static_cast<std::uint8_t>(value >> 24), static_cast<std::uint8_t>(value >> 16),
        static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)};
    current().put(bytes, sizeof(bytes));
}
void galaxy_gx_write_f32(float value) {
    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    std::uint32_t word;
    std::memcpy(&word, &value, 4);
    galaxy_gx_write_u32(word);
}
std::uint32_t galaxy_gx_array_address(unsigned attribute, const void* source) {
    return current().array_address(attribute, source);
}

void __GXSendFlushPrim(void) {
    if (!galaxy_gx_sdk_guard()) return;
    galaxy_gx_write_u8(GX_TRIANGLESTRIP);
    galaxy_gx_write_u16(sdk_data.vNum);
    const auto bytes = std::uint32_t{sdk_data.vNum} * sdk_data.vLim;
    for (std::uint32_t i = 0; i < bytes; i += 4) galaxy_gx_write_u32(0);
    sdk_data.bpSentNot = 1;
}
void GXBegin(GXPrimitive primitive, GXVtxFmt format, u16 count) {
    if (!galaxy_gx_sdk_guard()) return;
    __GXSetDirtyState();
    if (!galaxy_gx_sdk_guard()) return;
    if (!sdk_data.vNumNot && !sdk_data.bpSentNot) __GXSendFlushPrim();
    galaxy_gx_write_u8(static_cast<std::uint8_t>(primitive | format));
    galaxy_gx_write_u16(count);
}
void GXBeginDisplayList(void* list, u32 bytes) {
    if (!galaxy_gx_sdk_guard()) return;
    __GXSetDirtyState();
    current().begin_list(list, bytes);
}
u32 GXEndDisplayList(void) {
    if (current().recording() && galaxy_gx_sdk_guard()) __GXSetDirtyState();
    return current().end_list();
}
void GXCallDisplayList(const void* list, u32 bytes) {
    if (!galaxy_gx_sdk_guard()) return;
    __GXSetDirtyState();
    if (!galaxy_gx_sdk_guard()) return;
    if (!sdk_data.vNumNot && !sdk_data.bpSentNot) __GXSendFlushPrim();
    current().call_list(list, bytes);
}
void GXSetMisc(GXMiscToken token, u32 value) {
    if (!galaxy_gx_sdk_guard()) return;
    switch (token) {
    case GX_MT_NULL: break;
    case GX_MT_XF_FLUSH:
        sdk_data.vNum = static_cast<u16>(value);
        sdk_data.vNumNot = !sdk_data.vNum;
        sdk_data.bpSentNot = 1;
        if (sdk_data.vNum) sdk_data.dirtyState |= 8;
        break;
    case GX_MT_DL_SAVE_CONTEXT:
        if (current().recording()) {
            current().fail(galaxy::gx::NativeError::unsupported_state); return;
        }
        sdk_data.dlSaveContext = value != 0;
        break;
    default: current().fail(galaxy::gx::NativeError::unsupported_state); break;
    }
}
GXDrawSyncCallback GXSetDrawSyncCallback(GXDrawSyncCallback callback) { return current().set_draw_sync_callback(callback); }
GXDrawDoneCallback GXSetDrawDoneCallback(GXDrawDoneCallback callback) { return current().set_draw_done_callback(callback); }
void GXSetDrawSync(u16 token) { sdk_data.bpSentNot = GX_FALSE; current().signal_draw_sync(token); }
void galaxy_gx_set_effect_draw_sync(u16 token, const void* effect) {
    sdk_data.bpSentNot = GX_FALSE;
    current().signal_draw_sync(token, effect);
}
void GXSetDrawDone() { current().signal_draw_done(); }
void GXDrawDone() { current().signal_draw_done(); }
// GPU-side pipeline syncs: the CPU never waits for them, and this decoder already
// applies copies and mode changes in FIFO order.
void GXPixModeSync() { sdk_data.bpSentNot = GX_FALSE; if (!current().recording()) current().finish(); }
void GXTexModeSync() { sdk_data.bpSentNot = GX_FALSE; if (!current().recording()) current().finish(); }
GXBool GXGetCPUFifo(GXFifoObj*) { return GX_FALSE; }
void GXGetFifoPtrs(const GXFifoObj*, void**, void**) { throw std::logic_error("native renderer has no memory-mapped GPU FIFO"); }
void GXEnableBreakPt(void*) { throw std::logic_error("native renderer has no hardware FIFO breakpoints"); }
void GXDisableBreakPt() {}
void GXFlush(void) {
    if (!galaxy_gx_sdk_guard()) return;
    __GXSetDirtyState();
    for (unsigned i = 0; i < 8; ++i) galaxy_gx_write_u32(0);
    if (!current().recording()) current().finish();
}
}

extern "C" {
GXFifoObj* galaxy_gx_startup_fifo(void* data,u32 size) {
    return current().initialize_startup_fifo(data,size);
}
int galaxy_gx_startup_source(const void* data,u32 bytes) {
    try {return current().retain_startup_source(data,bytes);}
    catch(...) {current().fail(galaxy::gx::NativeError::processing_exception);return 0;}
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
    if(first!=GX_PERF0_NONE||second!=GX_PERF1_NONE) {current().fail(galaxy::gx::NativeError::unsupported_state);return;}
    sdk_data.perf0=first;sdk_data.perf1=second;
}
void GXClearGPMetric() {
    if (!galaxy_gx_sdk_guard()) return;
    if(sdk_data.perf0!=GX_PERF0_NONE||sdk_data.perf1!=GX_PERF1_NONE)
        current().fail(galaxy::gx::NativeError::unsupported_state);
}
}
