// The audio DSP: Starlet's model of the game's JAudio2 microcode (starlet::dsp) behind the SDK's
// DSP calls. JAudio's own driver (dsptask.cpp, dspproc.cpp, osdsp.cpp, osdsp_task.cpp) talks to it
// through the mailbox; its interrupt handler runs on a thread of its own under the interrupt gate.
//
// The DSP addresses game memory at physical addresses: the primary arena from 0, the secondary
// arena (its first part is the alternate ARAM that holds the wave data) and the JAudio tables after
// it. DMA converts between the microcode's big-endian words and the native layout of what it
// reaches: wave data is big-endian as loaded, voices and effect lines are native structures.
//
// Development: GALAXY_DSP_RECORD=FILE records what the CPU hands the model, for Starlet's
// tools/dsp_replay; GALAXY_DSP_STATS=1 logs the model's CPU time every 10 s.
#include "platform/native_clock.hpp"
#include "platform/native_dsp.hpp"
#include "platform/native_game_memory.hpp"
#include "platform/native_threads.hpp"
#include "compat/native_heap.hpp"

#include "starlet/dsp/microcode.hpp"
#include "starlet/dsp/recording.hpp"

#include <JSystem/JAudio2/JASDSPInterface.hpp>
#include <revolution/dsp.h>
#include <revolution/os.h>

#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

extern "C" void __DSPHandler(__OSInterrupt, OSContext*);

namespace {

using starlet::dsp::DmaData;

[[noreturn]] void contract(const char* message) {
    std::fprintf(stderr, "Native DSP contract failure: %s\n", message);
    std::fflush(nullptr);
    std::abort();
}

// The DSP control register: the DSP, ARAM and AI interrupt bits (0x80, 0x20, 0x08) are
// acknowledged by writing 1; PIINT (0x2) interrupts the DSP.
constexpr u16 kControlAcknowledge = 0xA8;
constexpr u16 kControlCpuInterrupt = 0x2;
// As the boot ROM leaves it: DSP, ARAM and AI interrupts unmasked.
constexpr u16 kBootControl = 0x0950;
// Leaving reset, the DSP loads 4 KiB from here into its instruction memory.
constexpr std::uint32_t kResetLoad = 0x01000000;
constexpr std::uint32_t kSpanAlign = 0x100000;

// Word layouts of game memory as the DSP's DMA sees it.
enum class Layout {
    BigEndian,      // bytes as the console holds them
    Native16,       // native 16-bit words; voices and effect lines by their structures
    Native32,       // native 32-bit words, high half first
};

struct Span {
    std::uintptr_t host;
    std::uint32_t dsp, size;
    Layout layout;
};

// Words of JASDsp::TChannel that are halves of a 32-bit field.
bool voice_pair_word(std::uint32_t word) {
    return (word >= 0x34 && word < 0x3C) || (word >= 0x86 && word < 0x90);
}

class AddressMap {
public:
    void build() {
        const auto arenas = galaxy::platform::game_arena_spans();
        if (!arenas.primary || !arenas.secondary) contract("DSP boot before the game arenas");
        spans_.clear();
        next_ = 0;
        add(arenas.primary, arenas.primary_end - arenas.primary, 0, Layout::Native16);
        const std::uintptr_t aram_end =
            std::min<std::uintptr_t>(arenas.secondary + galaxy::platform::reserved_aram_bytes, arenas.secondary_end);
        add(arenas.secondary, aram_end - arenas.secondary, align(next_), Layout::BigEndian);
        add(aram_end, arenas.secondary_end - aram_end, next_, Layout::Native16);
        next_ = align(next_);
        add_static(JASDsp::DSPRES_FILTER, sizeof(JASDsp::DSPRES_FILTER), Layout::Native32);
        add_static(JASDsp::DSPADPCM_FILTER, sizeof(JASDsp::DSPADPCM_FILTER), Layout::BigEndian);
    }
    void add_static(const void* data, std::size_t size, Layout layout) {
        const auto host = reinterpret_cast<std::uintptr_t>(data);
        for (const Span& span : spans_)
            if (host >= span.host && host - span.host < span.size) return;
        add(host, size, (next_ + 31) & ~31u, layout);
    }
    std::uint32_t size() const { return next_; }

    std::uint32_t to_dsp(const void* data) const {
        if (!data) return 0;
        const auto host = reinterpret_cast<std::uintptr_t>(data);
        for (const Span& span : spans_)
            if (host >= span.host && host - span.host < span.size) return span.dsp + std::uint32_t(host - span.host);
        contract("game memory outside the DSP's reach");
    }
    // The span holding [address, address + bytes), or nullptr.
    const Span* find(std::uint32_t address, std::uint32_t bytes) const {
        for (const Span& span : spans_)
            if (address >= span.dsp && address - span.dsp <= span.size && bytes <= span.size - (address - span.dsp))
                return &span;
        return nullptr;
    }

private:
    static std::uint32_t align(std::uint32_t value) { return (value + kSpanAlign - 1) & ~(kSpanAlign - 1); }
    void add(std::uintptr_t host, std::size_t size, std::uint32_t dsp, Layout layout) {
        if (!size) return;
        if (dsp + std::uint64_t(size) > 0x10000000) contract("DSP address map exceeds 256 MiB");
        spans_.push_back({host, dsp, std::uint32_t(size), layout});
        next_ = dsp + std::uint32_t(size);
    }

    std::vector<Span> spans_;
    std::uint32_t next_ = 0;
};

AddressMap address_map;
std::atomic<bool> address_map_ready{false};

// DMA between DSP words and game memory. The layout follows from the span and the data kind.
class Memory {
public:
    static bool read(std::uint32_t address, std::uint16_t* words, std::uint32_t count, DmaData data) {
        const Span* span = address_map.find(address, count * 2);
        if (!span) return false;
        if (data == DmaData::effects) return read_effects(address, words, count);
        const auto* host = reinterpret_cast<const std::uint8_t*>(span->host) + (address - span->dsp);
        switch (span->layout) {
        case Layout::BigEndian:
            for (std::uint32_t i = 0; i < count; ++i) words[i] = std::uint16_t(host[2 * i] << 8 | host[2 * i + 1]);
            return true;
        case Layout::Native32:
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::uint32_t at = (address - span->dsp) + 2 * i;
                std::uint32_t value;
                std::memcpy(&value, reinterpret_cast<const std::uint8_t*>(span->host) + (at & ~3u), 4);
                words[i] = std::uint16_t(at & 2 ? value : value >> 16);
            }
            return true;
        case Layout::Native16:
            if (data == DmaData::voice) {
                VoiceWords(address, *span).each(count, [&](std::uint32_t i, std::uint8_t* at) { std::memcpy(&words[i], at, 2); });
                return true;
            }
            if (data == DmaData::table) return false;
            std::memcpy(words, host, count * 2);
            return true;
        }
        return false;
    }
    static bool write(std::uint32_t address, const std::uint16_t* words, std::uint32_t count, DmaData data) {
        const Span* span = address_map.find(address, count * 2);
        if (!span || data == DmaData::effects || data == DmaData::table) return false;
        auto* host = reinterpret_cast<std::uint8_t*>(span->host) + (address - span->dsp);
        switch (span->layout) {
        case Layout::BigEndian:
            for (std::uint32_t i = 0; i < count; ++i) {
                host[2 * i] = std::uint8_t(words[i] >> 8);
                host[2 * i + 1] = std::uint8_t(words[i]);
            }
            return true;
        case Layout::Native32:
            return false;
        case Layout::Native16:
            if (data == DmaData::voice) {
                VoiceWords(address, *span).each(count, [&](std::uint32_t i, std::uint8_t* at) { std::memcpy(at, &words[i], 2); });
                return true;
            }
            std::memcpy(host, words, count * 2);
            return true;
        }
        return false;
    }
    // Wave data the model reads in place: only big-endian memory.
    static std::uint8_t* direct(std::uint32_t address, std::uint32_t bytes) {
        const Span* span = address_map.find(address, bytes);
        if (!span || span->layout != Layout::BigEndian) return nullptr;
        return reinterpret_cast<std::uint8_t*>(span->host) + (address - span->dsp);
    }

private:
    // The words of a voice DMA from address; the halves of 32-bit fields swap places.
    class VoiceWords {
    public:
        VoiceWords(std::uint32_t address, const Span& span)
            : host_(reinterpret_cast<std::uint8_t*>(span.host)), offset_(address - span.dsp), address_(address),
              base_(address_map.to_dsp(JASDsp::CH_BUF)) {}
        // f(i, host byte address of word i), for i in [0, count).
        template <class F> void each(std::uint32_t count, F f) const {
            constexpr std::uint32_t kWords = sizeof(JASDsp::TChannel) / 2;
            std::uint32_t i = 0;
            for (; i < count && address_ + 2 * i < base_; ++i) f(i, host_ + offset_ + 2 * i);
            if (i == count) return;
            std::uint32_t word = (address_ + 2 * i - base_) / 2 % kWords;
            for (; i < count; ++i) {
                f(i, host_ + ((offset_ + 2 * i) ^ (voice_pair_word(word) ? 2u : 0u)));
                if (++word == kWords) word = 0;
            }
        }

    private:
        std::uint8_t* host_;
        std::uint32_t offset_, address_, base_;
    };
    // The microcode's 16-word effect line: flags, ring blocks, ring address, two sends, the filter.
    static bool read_effects(std::uint32_t address, std::uint16_t* words, std::uint32_t count) {
        const std::uint32_t base = address_map.to_dsp(JASDsp::FX_BUF);
        if (address < base || (address - base) % 2 || (address - base) / 2 + count > 4 * 16) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint32_t word = (address - base) / 2 + i;
            const JASDsp::FxBuf& line = JASDsp::FX_BUF[word / 16];
            const std::uint32_t field = word % 16;
            switch (field) {
            case 0: words[i] = line._0; break;
            case 1: words[i] = line._2; break;
            case 2: words[i] = std::uint16_t(address_map.to_dsp(line._4) >> 16); break;
            case 3: words[i] = std::uint16_t(address_map.to_dsp(line._4)); break;
            case 4: words[i] = line._8; break;
            case 5: words[i] = std::uint16_t(line._A); break;
            case 6: words[i] = line._C; break;
            case 7: words[i] = std::uint16_t(line._E); break;
            default: words[i] = line._10[field - 8]; break;
            }
        }
        return true;
    }
};

class Recording {
public:
    explicit Recording(std::uint32_t main_size) : recorder_(main_size), shadow_(main_size, 0) {}
    bool open(const char* path) { return recorder_.open(path); }
    void close() { recorder_.close(); }
    starlet::dsp::Recorder& recorder() { return recorder_; }

    // The boot ROM's handshake and task upload, as the SDK's __DSP_boot_task performs it.
    void boot(const DSPTaskInfo& task, std::uint32_t hash, u16 control) {
        recorder_.main_access(kResetLoad, shadow_.data() + kResetLoad, 0x1000);
        for (u16 value : {0x0004, 0x08AC, 0x0805, 0x0844, 0x0864, 0x0854, 0x0954, 0x0954}) recorder_.control(value);
        recorder_.control(control);
        recorder_.mail_out(0x8071FEED, false);
        const std::uint32_t iram = address_map.to_dsp(task.iram_mmem_addr);
        const std::uint32_t dram = address_map.to_dsp(task.dram_mem_addr);
        for (std::uint32_t mail : {0x80F3A001u, iram, 0x80F3A002u, task.iram_length, 0x80F3C002u, task.iram_addr,
                                   0x80F3B002u, dram, 0x80F3D001u, std::uint32_t(task.dsp_vector)})
            recorder_.mail_in(mail);
        recorder_.main_access(iram, fill(iram, task.iram_length, DmaData::samples), task.iram_length);
        recorder_.microcode(hash, iram, task.iram_length, task.dsp_vector);
    }
    void read(std::uint32_t address, std::uint32_t bytes, DmaData data) {
        if (address + std::uint64_t(bytes) > shadow_.size()) return;
        recorder_.main_access(address, fill(address, bytes, data), bytes);
    }
    void write(std::uint32_t address, const std::uint16_t* words, std::uint32_t count, DmaData data) {
        if (address + std::uint64_t(count) * 2 > shadow_.size()) return;
        recorder_.main_access(address, fill(address, count * 2, data), count * 2);
        for (std::uint32_t i = 0; i < count; ++i) {
            shadow_[address + 2 * i] = std::uint8_t(words[i] >> 8);
            shadow_[address + 2 * i + 1] = std::uint8_t(words[i]);
        }
    }

private:
    // Memory as the DSP's DMA reads it, big-endian at its DSP address.
    const std::uint8_t* fill(std::uint32_t address, std::uint32_t bytes, DmaData data) {
        std::uint8_t* out = shadow_.data() + address;
        // Wave data: byte runs of any length and alignment.
        if (const std::uint8_t* wave = data == DmaData::samples ? Memory::direct(address, bytes) : nullptr) {
            std::memcpy(out, wave, bytes);
            return out;
        }
        words_.resize(bytes / 2);
        if (!Memory::read(address, words_.data(), bytes / 2, data)) return out;
        for (std::size_t i = 0; i < words_.size(); ++i) {
            out[2 * i] = std::uint8_t(words_[i] >> 8);
            out[2 * i + 1] = std::uint8_t(words_[i]);
        }
        return out;
    }

    starlet::dsp::Recorder recorder_;
    std::vector<std::uint8_t> shadow_;
    std::vector<std::uint16_t> words_;
};

// The DSP interrupt: a latch that a thread of its own serves under the interrupt gate, as the
// console takes it once the CPU enables interrupts again.
class Interrupt {
public:
    void start() {
        stop_ = false;
        pending_ = false;
        thread_ = std::thread([this] { run(); });
    }
    void stop() {
        if (!thread_.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        wake_.notify_one();
        thread_.join();
    }
    void raise() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_ = true;
        }
        wake_.notify_one();
    }

    bool idle() {
        std::lock_guard<std::mutex> lock(mutex_);
        return !pending_ && !busy_;
    }

private:
    void run() {
#if defined(__linux__)
        pthread_setname_np(pthread_self(), "dsp-irq");
#endif
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return pending_ || stop_; });
            if (stop_) return;
            pending_ = false;
            busy_ = true;
            lock.unlock();
            {
                galaxy::compat::HostAllocationScope host;
                galaxy::platform::CancellationDeferral defer;
                const BOOL enabled = OSDisableInterrupts();
                __DSPHandler(0, nullptr);
                OSRestoreInterrupts(enabled);
            }
            lock.lock();
            busy_ = false;
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    bool pending_ = false, busy_ = false, stop_ = false;
    std::thread thread_;
};

class Dsp final : public starlet::dsp::Host {
public:
    // Under the interrupt gate, from DSPAddPriorTask.
    void boot(DSPTaskInfo* task) {
        galaxy::compat::HostAllocationScope host;
        if (model_) contract("DSP booted twice");
        address_map.build();
        address_map.add_static(task->iram_mmem_addr, task->iram_length, Layout::Native16);
        address_map.add_static(task->dram_mem_addr, task->dram_len, Layout::Native16);
        address_map_ready.store(true, std::memory_order_release);
        std::vector<std::uint8_t> iram(task->iram_length);
        for (std::uint32_t i = 0; i + 1 < task->iram_length; i += 2) {
            iram[i] = std::uint8_t(task->iram_mmem_addr[i / 2] >> 8);
            iram[i + 1] = std::uint8_t(task->iram_mmem_addr[i / 2]);
        }
        const std::uint32_t hash = starlet::dsp::microcode_hash(iram.data(), task->iram_length);
        if (const char* path = std::getenv("GALAXY_DSP_RECORD")) {
            recording_ = std::make_unique<Recording>(address_map.size());
            if (!recording_->open(path)) {
                std::fprintf(stderr, "galaxy: GALAXY_DSP_RECORD: cannot write %s\n", path);
                recording_.reset();
            }
        }
        starlet::dsp::Options options;
        // A recording needs every DMA between the mails that bound it.
        options.render_inline = recording_ != nullptr;
#ifdef GALAXY_TEST_STAGE
        // Test runs wait until everything is quiet, which the model's own thread cannot tell.
        if (galaxy::platform::on_test_clock()) options.render_inline = true;
#endif
        if (const char* stats = std::getenv("GALAXY_DSP_STATS")) options.verbosity = std::atoi(stats);
        if (recording_) recording_->boot(*task, hash, control_);
        model_ = starlet::dsp::create_microcode(hash, *this, options);
        if (!model_) {
            std::fprintf(stderr, "galaxy: no DSP model for microcode %08x\n", hash);
            contract("unknown DSP microcode");
        }
        interrupt_.start();
        model_->start();
    }
    // The handler thread first: its handler may wait for the model's next mail.
    void shutdown() noexcept {
        interrupt_.stop();
        {
            galaxy::compat::HostAllocationScope host;
            model_.reset();
            if (recording_) recording_->close();
            recording_.reset();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        from_dsp_.clear();
        last_read_ = 0;
        control_ = kBootControl;
        address_map_ready.store(false, std::memory_order_release);
    }

    void mail_to_dsp(std::uint32_t mail) {
        galaxy::compat::HostAllocationScope host;
        if (!model_) contract("mail to an unbooted DSP");
        if (recording_) recording_->recorder().mail_in(mail);
        model_->mail(mail);
    }
    void assert_interrupt() {
        galaxy::compat::HostAllocationScope host;
        const u16 value = u16((control_ & ~kControlAcknowledge) | kControlCpuInterrupt);
        if (recording_) recording_->recorder().control(value);
        control_ = u16(value & ~(kControlAcknowledge | kControlCpuInterrupt));
        if (model_) model_->cpu_interrupt();
    }
    // Every caller polls this in a loop. The interrupt handler polls for the mail after the one it
    // took; blocking leaves the core to the model's thread, which sends it.
    bool mail_waiting() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (from_dsp_.empty()) {
            ++pollers_;
            mail_sent_.wait_for(lock, std::chrono::microseconds(500), [this] { return !from_dsp_.empty(); });
            --pollers_;
        }
        return !from_dsp_.empty();
    }
    // A mail with the interrupt raises it when it reaches the mailbox, after the CPU has read the
    // ones before it.
    std::uint32_t read_mail() {
        bool raise = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (from_dsp_.empty()) return last_read_;
            last_read_ = from_dsp_.front().mail;
            from_dsp_.pop_front();
            raise = !from_dsp_.empty() && from_dsp_.front().interrupt;
        }
        if (raise) interrupt_.raise();
        return last_read_;
    }

    void send_mail(std::uint32_t mail, bool interrupt) override {
        if (recording_) recording_->recorder().mail_out(mail, interrupt);
        bool raise = false, poll = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            raise = interrupt && from_dsp_.empty();
            poll = pollers_ != 0;
            from_dsp_.push_back({mail, interrupt});
        }
        if (poll) mail_sent_.notify_all();
        if (raise) interrupt_.raise();
    }
    void raise_interrupt() override {
        if (recording_) recording_->recorder().interrupt();
        interrupt_.raise();
    }
    void post_interrupt() override { raise_interrupt(); }
    std::uint8_t* main_memory(std::uint32_t address, std::uint32_t size) override {
        std::uint8_t* host = Memory::direct(address, size);
        if (host && recording_) recording_->read(address, size, DmaData::samples);
        return host;
    }
    bool read_main(std::uint32_t address, std::uint16_t* words, std::uint32_t count, DmaData data) override {
        if (recording_) recording_->read(address, count * 2, data);
        return Memory::read(address, words, count, data);
    }
    bool write_main(std::uint32_t address, const std::uint16_t* words, std::uint32_t count, DmaData data) override {
        if (recording_) recording_->write(address, words, count, data);
        return Memory::write(address, words, count, data);
    }
    const std::uint8_t* aram() override { contract("the Wii's DSP has no ARAM"); }
    void log(const char* line) override { std::fprintf(stderr, "galaxy: audio: %s\n", line); }

private:
    struct Mail {
        std::uint32_t mail;
        bool interrupt;
    };

    std::unique_ptr<starlet::dsp::Microcode> model_;
    std::unique_ptr<Recording> recording_;
    Interrupt interrupt_;

public:
    bool idle() { return interrupt_.idle(); }
    std::mutex mutex_;
    std::deque<Mail> from_dsp_;
    std::condition_variable mail_sent_;
    unsigned pollers_ = 0;
    std::uint32_t last_read_ = 0;
    u16 control_ = kBootControl;
};

// Never destroyed: audio threads may still use it while the process exits.
Dsp& dsp = *new Dsp();

thread_local OSContext* current_context = nullptr;

} // namespace

namespace galaxy::platform {
void dsp_memory_fence(const void*, std::size_t) { std::atomic_thread_fence(std::memory_order_seq_cst); }
std::uint32_t dsp_address(const void* pointer) {
    if (!address_map_ready.load(std::memory_order_acquire)) contract("DSP address before the DSP boots");
    return address_map.to_dsp(pointer);
}
void shutdown_native_dsp() noexcept { dsp.shutdown(); }
#ifdef GALAXY_TEST_STAGE
bool native_dsp_idle() { return dsp.idle(); }
#endif
}

// The SDK's DSP calls. JAudio runs only its own task, so tasks never switch.
DSPTaskInfo* __DSP_curr_task;
DSPTaskInfo* __DSP_first_task;

extern "C" {
void DSPInit(void) {}
u32 DSPCheckMailToDSP(void) { return 0; }
u32 DSPCheckMailFromDSP(void) { return dsp.mail_waiting() ? 1 : 0; }
u32 DSPReadMailFromDSP(void) { return dsp.read_mail(); }
void DSPSendMailToDSP(u32 mail) { dsp.mail_to_dsp(mail); }
void DSPAssertInt(void) { dsp.assert_interrupt(); }
void __DSP_boot_task(DSPTaskInfo* task) { dsp.boot(task); }
void __DSP_exec_task(DSPTaskInfo*, DSPTaskInfo*) { contract("DSP task switching is not modelled"); }
void __DSP_remove_task(DSPTaskInfo*) { contract("DSP task switching is not modelled"); }

// For __DSPHandler's interrupt context; natively there is no FPU state to save.
void OSClearContext(OSContext* context) {
    context->mode = 0;
    context->state = 0;
}
void OSSetCurrentContext(OSContext* context) { current_context = context; }
OSContext* OSGetCurrentContext(void) { return current_context; }
}
