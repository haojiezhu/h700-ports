#pragma once

#include <cstring>

#include "starlet/gx/decoder.hpp"
#include "starlet/gx/gpu_completion.hpp"
#include "starlet/gx/efb_clear.hpp"
#include "starlet/gx/efb_peek.hpp"
#include "starlet/gx/efb_bloom.hpp"
#include "starlet/gx/display_copy.hpp"
#include "starlet/gx/texture_copy.hpp"
#include <revolution/gx/GXManage.h>
#include <revolution/gx/GXFifo.h>

#include <functional>
#include <memory>

namespace galaxy::gx {
// The Starlet GX core types this bridge's interface is written in.
using starlet::gx::ByteView;
using starlet::gx::CommandSink;
using starlet::gx::DisplayCopyBackend;
using starlet::gx::EfbBloom;
using starlet::gx::EfbBloomBackend;
using starlet::gx::EfbAlphaFill;
using starlet::gx::EfbPassBackend;
using starlet::gx::EfbClearBackend;
using starlet::gx::EfbPeekBackend;
using starlet::gx::FramebufferView;
using starlet::gx::GpuCompletionBackend;
using starlet::gx::Limits;
using starlet::gx::MemoryArrayView;
using starlet::gx::MemoryReader;
using starlet::gx::State;
using starlet::gx::Status;
using starlet::gx::TextureCopyBackend;

// Safe from a native alarm callback; the GX owner observes it at completion.
void request_gpu_abort() noexcept;


// canonical_big_endian: original GX bytes. native_*: homogeneous native-endian storage,
// serialized to big-endian words when read. Overlapping registrations are rejected.
enum class SourceEncoding { canonical_big_endian, native_u16, native_u32, native_f32 };
enum class NativeError {
    none, invalid_source, overlapping_source, source_limit, token_exhausted,
    missing_source, wrong_encoding, unsupported_state, recording_state,
    recording_overflow, reentrant_call, decoder_failure, processing_exception
};
struct NativeLimits {
    // The castle garden after Bowser's attack holds over 4096 live ranges.
    std::size_t max_sources = 16384;
    std::size_t max_source_bytes = 128 * 1024 * 1024;
    std::size_t max_recording_bytes = 16 * 1024 * 1024;
    // Exclusive end; configurable downward for exhaustion tests. Released ranges are reused.
    std::uint32_t token_end = 0x40000000;
    Limits decoder;
};
struct SourceRegistry;

class NativeSource {
public:
    NativeSource() = default;
    ~NativeSource();
    NativeSource(NativeSource&& other) noexcept;
    NativeSource& operator=(NativeSource&& other) noexcept;
    NativeSource(const NativeSource&) = delete;
    NativeSource& operator=(const NativeSource&) = delete;
    explicit operator bool() const { return token_ != 0; }
    std::uint32_t token() const { return token_; }
    void reset() noexcept;
private:
    friend class NativeGx;
    NativeSource(std::weak_ptr<SourceRegistry> registry, std::uint32_t token);
    std::weak_ptr<SourceRegistry> registry_;
    std::uint32_t token_ = 0;
};

// Register on the bound GX owner; the returned lease must expire before its bytes.
NativeSource register_bound_source(const void*, std::size_t, SourceEncoding);
NativeSource register_bound_texture_storage(void*, std::size_t);
std::shared_ptr<const NativeSource> share_bound_source(const void*, std::size_t, SourceEncoding);
std::shared_ptr<const NativeSource> share_bound_untracked_source(const void*, std::size_t, SourceEncoding);
std::uint64_t bound_source_registry_id() noexcept;
class NativeGx;
NativeGx* bound_gx_context() noexcept;
class ScopedWriteReportContext {
public:
    explicit ScopedWriteReportContext(NativeGx* context) noexcept;
    ~ScopedWriteReportContext();
    ScopedWriteReportContext(const ScopedWriteReportContext&) = delete;
    ScopedWriteReportContext& operator=(const ScopedWriteReportContext&) = delete;
private:
    NativeGx* previous_;
};
FramebufferView bound_framebuffer(const void*);
// The bound context's host bloom (NativeGx::begin_bloom); available only with a backend.
bool bound_bloom_available();
bool bound_bloom_open();
void begin_bound_bloom(const void* effect = nullptr, const EfbBloom& parameters = {}, bool per_model = false);
void end_bound_bloom();
void end_bound_bloom(const EfbBloom&);
// The open bloom shows the last picture's again: its source draws are not needed.
bool bound_bloom_repeats();
// The bound context's own passes (EfbPassBackend); without a backend the game's EFB copies stay.
bool bound_fills_by_alpha();
void fill_bound_by_alpha(const EfbAlphaFill&);
bool bound_offscreen_available();
// Draws and copies up to the end use a separate, cleared target holding columns [0, width) and the
// height rows from the returned one on.
int begin_bound_offscreen(int width, int height);
void end_bound_offscreen();

class NativeGx final : public MemoryReader {
public:
    // Borrowed sink and optional GPU backends outlive this context.
    explicit NativeGx(CommandSink& sink, NativeLimits limits = {}, GpuCompletionBackend* completion = nullptr,
                      EfbClearBackend* clear = nullptr, DisplayCopyBackend* copy = nullptr, TextureCopyBackend* texture_copy = nullptr,
                      EfbPeekBackend* peek = nullptr);
    ~NativeGx();
    NativeGx(const NativeGx&) = delete;
    NativeGx& operator=(const NativeGx&) = delete;

    // Borrowed, stable allocation-scoped registrations. Owner retains the memory.
    // Overlapping ranges are rejected, including differing views of one struct.
    NativeSource register_source(const void* source, std::size_t bytes, SourceEncoding encoding);
    NativeSource register_texture_storage(void*, std::size_t);
    // Shares a live registration with the same base and encoding whose extent covers the request.
    std::shared_ptr<const NativeSource> share_source(const void*, std::size_t, SourceEncoding);
    std::shared_ptr<const NativeSource> share_untracked_source(const void*, std::size_t, SourceEncoding);
    std::uint64_t registry_id() const noexcept;
    bool copy(std::uint32_t address, std::uint8_t* output, std::size_t bytes) override;
    ByteView view(std::uint32_t address, std::size_t bytes) override;
    MemoryArrayView array_view(std::uint32_t address) override;
    std::uint64_t source_generation(const void*) override;
    ByteView begin_borrow(std::uint32_t address, std::size_t bytes) override;
    void end_borrow() override;
    NativeError error() const;
    bool fast_no_error() const noexcept;
    const Status& decoder_status() const;
    const State& state() const;
    bool finish();
    void pipeline_sync();
    void clear_efb(int, int, int, int, std::array<std::uint8_t,4>);
    // Startup XFB storage remains live through context destruction. At most three buffers.
    void register_framebuffer(void*, std::size_t);
    FramebufferView framebuffer(const void*) const;
    void copy_display(void*, bool clear);
    void copy_texture(void*, bool clear);
    void peek_depth(std::uint16_t, std::uint16_t, std::uint32_t*);
    void peek_color(std::uint16_t, std::uint16_t, std::uint32_t*);
    // Host bloom (efb_bloom.hpp), ordered after the commands submitted before each
    // call. The backend outlives this context; set it before first use, owner thread.
    void set_bloom_backend(EfbBloomBackend*);
    bool bloom_available() const;
    bool bloom_open() const;
    // Only a named effect with parameters known before its source draws can repeat.
    // Finish it with end_bloom(). Anonymous blooms can still supply parameters at end.
    void begin_bloom(const void* effect = nullptr, const EfbBloom& parameters = {}, bool per_model = false);
    void end_bloom();
    void end_bloom(const EfbBloom&);
    bool bloom_repeats() const;
    // Asked once per picture: whether it may repeat the bloom of the picture before it and hand its
    // draw-sync snapshots to this picture's callbacks. Never two pictures in a row.
    void set_effect_reuse(std::function<bool()>);
    void set_pass_backend(EfbPassBackend*);
    bool fills_by_alpha() const;
    void fill_by_alpha(const EfbAlphaFill&);
    bool offscreen_available() const;
    int begin_offscreen(int width, int height);
    void end_offscreen();
    GXDrawSyncCallback set_draw_sync_callback(GXDrawSyncCallback);
    GXDrawDoneCallback set_draw_done_callback(GXDrawDoneCallback);
    void wait_until_gpu_idle();
    void signal_draw_sync(std::uint16_t token, const void* effect = nullptr);
    void signal_draw_done();
    // Waits for the GPU, then runs every deferred draw-sync callback, as the console had
    // by the end of the frame that issued them. Scene teardown needs this.
    void complete_draw_syncs();
    std::size_t source_count() const;
    std::size_t source_bytes() const;

    // SDK bridge operations; use the actual patched SDK headers at call sites.
    bool enter_sdk() noexcept;
    bool begin_resource_callback() noexcept;
    bool end_resource_callback() noexcept;
    std::uint32_t canonical_address(const void* source, std::size_t bytes) noexcept;
    void* canonical_pointer(std::uint32_t token, std::size_t bytes) noexcept;
    // Real GX reads whatever memory it is given. The game sometimes loads a texture object whose
    // source it has just freed, so players' builds report the first such call and skip it.
    void forgive_bad_sources() noexcept;
    void write(ByteView bytes) noexcept;
    // write() for the hot SDK paths: appends to the open staging or recording window.
    void put(const std::uint8_t* data, std::size_t size) noexcept;
    std::uint32_t array_address(unsigned attribute, const void* source) noexcept;
    // Records canonical bytes without executing them; end_list pads to 32 bytes and returns the size,
    // or returns 0 and fails the context on overflow. Nested calls need live canonical registrations.
    void begin_list(void* destination, std::size_t capacity) noexcept;
    std::uint32_t end_list() noexcept;
    void call_list(const void* source, std::size_t bytes) noexcept;
    void fail(NativeError error) noexcept;
    bool recording() const;
    bool retain_startup_source(const void*, std::size_t);
    // The CPU wrote [data, data+bytes): advances the generation of overlapping sources.
    void note_cpu_write(const void* data, std::size_t bytes);
    GXFifoObj* initialize_startup_fifo(void*, std::uint32_t);
    std::array<std::uint16_t, 5> poke_registers() const;
    void set_poke_register(unsigned, std::uint16_t);

    // Worker mode, owner thread only. start runs first on the new decode thread
    // (make the GL context current there); stop runs last on it. Afterwards every
    // decode and backend call happens on that thread in submission order; SDK
    // calls only stage FIFO bytes. Completion waits, EFB reads and source
    // releases drain it. Stop before destroying backends or unbinding.
    void start_worker(std::function<void()> start, std::function<void()> stop);
    void stop_worker();
    // Runs call on the decode thread after everything submitted so far. Construct
    // the callable under HostAllocationScope; it must not allocate from game heaps.
    void post(std::function<void()> call);
    // post and wait for it; exceptions from call are rethrown here.
    void run_sync(const std::function<void()>& call);
    // Waits until the decode thread has processed everything submitted so far.
    void drain();
private:
    // Runs a pass backend call after the commands submitted before it.
    void pass_call(std::function<void()>);
    friend class NativeGxBinding;
    friend class SecondaryGxStream;
    NativeSource register_source_impl(const void* source, std::size_t bytes, SourceEncoding encoding, bool track_cpu_writes);
    std::shared_ptr<const NativeSource> share_source_impl(const void* data, std::size_t bytes, SourceEncoding encoding, bool track_cpu_writes);
    std::uint32_t secondary_array_address(unsigned attribute, const void* source) noexcept;
    void secondary_call_list(void* stream_impl, const void* source, std::size_t bytes) noexcept;
    // Owner-thread write window state into the stage or the recording buffer, open only
    // while plain writes need no checks; pointer and room live in TLS.
    bool window_open_ = false;
    bool window_recording_ = false;
    void open_window() noexcept;
    void close_window() noexcept;
    // Decodes the staged FIFO bytes, or queues them to the worker.
    void submit_staged() noexcept;
    struct Job;
    void push_job(Job&&);
    void run_job(Job&) noexcept;
    // Reports unregistered writable ranges to the texture-copy backend, queued to
    // the worker unless here is set (already on the decode thread).
    void release_writable(bool here = false);
    // Runs a backend operation inline, or on the worker (waiting when wait is set).
    void backend(std::function<void()> call, bool wait);
    // Runs draw-sync callbacks deferred against EFB snapshots, in token order:
    // those from earlier frames, or all of them.
    void run_deferred_syncs(bool all = false);
    // Checks an SDK peek and reads the EFB depth or colour for it; the caller
    // publishes the value to output.
    std::uint32_t peek_efb(std::uint16_t x, std::uint16_t y, const std::uint32_t* output, bool color);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Exactly one binding in the process. SDK calls, source registration and callbacks
// stay on its thread. A worker may retire a lease before freeing its backing bytes.
// Unbound SDK writers are programming errors and terminate.
// Destroy the binding before its NativeGx. Call finish at submission boundaries.
class NativeGxBinding {
public:
    explicit NativeGxBinding(NativeGx& context);
    ~NativeGxBinding();
    NativeGxBinding(const NativeGxBinding&) = delete;
    NativeGxBinding& operator=(const NativeGxBinding&) = delete;
private:
    NativeGx& context_;
};

// Secondary GX command stream recorded on the game thread (e.g. draw2D) while the
// helper thread owns the primary NativeGx context (e.g. draw3D).
class SecondaryGxStream {
public:
    SecondaryGxStream();
    ~SecondaryGxStream();
    SecondaryGxStream(const SecondaryGxStream&) = delete;
    SecondaryGxStream& operator=(const SecondaryGxStream&) = delete;

    bool active() const noexcept;
    bool begin_split_primary();
    void adopt_primary_on_helper() noexcept;
    void snapshot_gx_data_for_secondary() noexcept;
    void release_primary_on_helper(bool flush = true) noexcept;
    void enter_secondary() noexcept;
    void leave_secondary() noexcept;
    void finish_and_replay_on_primary();

    // Thread-local secondary stream dispatch helpers used by the C GX SDK wrappers.
    static bool active_on_thread() noexcept;
    static int sdk_guard() noexcept;
    static int begin_resource_callback() noexcept;
    static int end_resource_callback() noexcept;
    static void write_bytes(const void* data, std::size_t size) noexcept;
    static std::uint32_t array_address(unsigned attribute, const void* source) noexcept;
    static void call_list(const void* source, std::size_t bytes) noexcept;

private:
    friend class NativeGx;
    struct Impl;
    static __thread Impl* current_;
    std::unique_ptr<Impl> impl_;
};

} // namespace galaxy::gx
