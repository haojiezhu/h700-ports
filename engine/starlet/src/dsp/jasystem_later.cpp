// Mailbox protocol of the later JASystem DSP microcode, as The Wind Waker (GZLE01, IRAM hash
// 0xb7f560f5), Pikmin 2 (GPVE01, 0x7d3da25c), Twilight Princess (GZ2E01, 0x395266e1) and
// Super Mario Galaxy (RMGE01, 0x3591f8b3) upload it; the signal path is jaudio_dsp.cpp.
// Behaviour follows the uploaded words, checked against Dolphin's DSP LLE, and the games'
// CPU side (dspproc.c, dsptask.c, osdsp_task.c).
//
// DSP to CPU: as Sunshine's (jasystem.cpp): DCD10000 booted, DCD10004 sync, DCD10005 frame
// end raise the DSP interrupt; 0000 and 0004 are followed by an F355xxxx mail without one.
// CPU to DSP: a mail N > 0 is followed by N command words; a mail 0 by one release word,
// group in bits 16-19 and the group's 16-voice map below. A release lets the voice loop
// run up to the end of that group: the microcode renders voice v once a release of group
// v / 16 or later has come during the block.
// Commands, by bits 8-13 of the first word's high half: 1 setup, 2 render (sub-frames in
// the low byte of the high half, unsigned Q4.12 mixer level in the low half). Every other
// command, Dolby delay included (its words are not read again), is acknowledged with
// DCD10004 and F355 plus the command's high half. Twilight Princess's and Galaxy's microcode
// reads two more render words (four-channel output addresses, zero for stereo); its command 13
// (four-channel setup) is not modelled. Galaxy's adds command 14, the main-memory base of
// sample addresses.
// Render, per 80-sample block: prepare buses and effect lines, render the voices as
// releases allow, report DCD10004 / F355FF<block>, then mix and write the block. After the
// last block: DCD10005, then wait for the task action (CDD10003: continue).
//
// By default the whole protocol runs on a render thread, which also sends the DSP's mails, so
// voices render while the CPU prepares the next group, as on the console. The thread that
// delivers the mails queues each complete unit, and waits until a command other than a render
// has run: the CPU spins on a flag that the command's acknowledgement interrupt clears
// (dspproc.c), and the guest CPU takes interrupts only where its code calls in, as at that last
// mail. A render is acknowledged only after its voices. A release that leaves voices of the
// block unreleased does not wake a blocked render thread: the wake costs the guest CPU about
// 40 us on a Cortex-A53, and the thread cannot end the block before the last release anyway.
// Options::render_inline runs everything on the mail thread.
#include "jaudio.hpp"
#include "jaudio_dsp.hpp"
#include "render_wait.hpp"
#include "starlet/os/thread_name.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <deque>
#include <mutex>
#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif
#include <thread>
#include <utility>
#include <vector>

namespace starlet::dsp {
namespace {

class JasystemLater final : public Microcode {
public:
    JasystemLater(Host& host, JaudioDsp::Variant variant, const Options& options)
        : host_(host), verbosity_(options.verbosity), inline_(options.render_inline), variant_(variant),
          dsp_(host, variant, options) {}
    ~JasystemLater() override {
        if (!worker_.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
            wake_.notify_one();
        }
        worker_.join();
    }
    const char* name() const override {
        switch (variant_) {
        case JaudioDsp::Variant::WindWaker: return "JASystem (The Wind Waker)";
        case JaudioDsp::Variant::TwilightPrincess: return "JASystem (Twilight Princess)";
        case JaudioDsp::Variant::Galaxy: return "JASystem (Super Mario Galaxy)";
        default: return "JASystem (Pikmin 2)";
        }
    }

    void start() override {
        drain();
        voices_ = 0;
        dsp_.reset();
        commands_.clear();
        left_ = 0;
        released_ = 0;
        state_ = State::Idle;
        host_.send_mail(0xDCD10000u, true);
        host_.send_mail(0xF3551111u, false);
    }

    void mail(std::uint32_t value) override {
        if (left_) {
            words_.push_back(value);
            if (--left_) return;
            deliver({release_ ? Unit::Release : Unit::Command, std::move(words_)});
            words_.clear();
            return;
        }
        if ((value >> 16) == 0xCDD1) {
            deliver({Unit::Task, {value}});
            return;
        }
        const std::uint16_t count = value & 0xFFFF;
        words_.clear();
        release_ = count == 0;
        left_ = count ? count : 1;
    }

private:
    enum class State { Idle, Voices, WaitTaskAction };
    struct Unit {
        enum Kind { Command, Release, Task } kind;
        std::vector<std::uint32_t> words;
    };

    void deliver(Unit unit) {
        if (inline_) return apply(unit);
        const std::uint32_t first = unit.words[0];
        const bool acknowledged = unit.kind == Unit::Command && ((first >> 24) & 0x3F) != 2;
        if (unit.kind == Unit::Command && ((first >> 24) & 0x3F) == 1) voices_ = first & 0xFFFF;
        const bool wake = unit.kind != Unit::Release || (((first >> 16) & 0xF) + 1u) * 16u >= voices_;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            queue_.push_back(std::move(unit));
        }
        if (!worker_.joinable()) worker_ = std::thread([this] { work(); });
        queued_.fetch_add(1);
        if (wake && worker_blocked_.load()) {
            // Once the lock has been free, a blocked worker waits on wake_; notifying after it
            // spares the worker blocking again on the mutex.
            { std::lock_guard<std::mutex> lock(mutex_); }
            wake_.notify_one();
        }
        if (acknowledged) drain();
    }

    // Waits until the render thread has applied every queued unit.
    void drain() {
        const std::uint32_t n = queued_.load(std::memory_order_relaxed);
        auto ready = [&] { return applied_.load() == n; };
        if (ready() || spin(ready)) return;
        std::unique_lock<std::mutex> lock(mutex_);
        idle_.wait(lock, ready);
    }

    void work() {
        os::name_thread("dsp-render");
#if defined(__linux__)
        // Woken on the guest CPU's core, a batch thread waits for that core instead of
        // preempting the guest mid-frame.
        sched_param param{};
        pthread_setschedparam(pthread_self(), SCHED_BATCH, &param);
#endif
        RenderWait wait;
        bool frame_end = true;   // no block waits for a release
        for (;;) {
            auto ready = [this] { return applied_.load() != queued_.load(); };
            if (!(wait.poll(frame_end) && spin(ready, kRenderPoll)) && !ready()) {
                std::unique_lock<std::mutex> lock(mutex_);
                worker_blocked_.store(true);
                wake_.wait(lock, [&] { return ready() || stop_; });
                worker_blocked_.store(false);
                if (!ready() && stop_) return;
            }
            wait.arrived();
            Unit unit;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                unit = std::move(queue_.front());
                queue_.pop_front();
            }
            apply(unit);
            frame_end = state_ != State::Voices;
            std::lock_guard<std::mutex> lock(mutex_);
            applied_.fetch_add(1);
            idle_.notify_all();
        }
    }

    void apply(Unit& unit) {
        const std::uint64_t cpu = verbosity_ >= 1 ? thread_cpu_ns() : 0;
        if (unit.kind == Unit::Release) {
            const std::uint32_t value = unit.words[0];
            const std::uint16_t group = (value >> 16) & 0xF;
            dsp_.set_group_map(group, static_cast<std::uint16_t>(value));
            released_ = (group + 1u) * 16u;
        } else if (unit.kind == Unit::Command) {
            commands_.push_back(std::move(unit.words));
        } else {
            const std::uint32_t value = unit.words[0];
            if (state_ != State::WaitTaskAction || (value & 0xFFFF) != 3) {
                if (reported_++ < 8) logf(host_, "DSP: JASystem task mail %08x not modelled", value);
                return;
            }
            state_ = State::Idle;
        }
        run();
        if (verbosity_ >= 1 && unit.kind != Unit::Task) report_cost(thread_cpu_ns() - cpu);
    }

    bool galaxy() const { return variant_ == JaudioDsp::Variant::Galaxy; }
    bool four_channel() const { return galaxy() || variant_ == JaudioDsp::Variant::TwilightPrincess; }
    void send_task(std::uint16_t low) { host_.send_mail(0xDCD10000u | low, true); }
    void send_audio(std::uint16_t low) { host_.send_mail(0xF3550000u | low, false); }

    void run() {
        for (;;) {
            if (state_ == State::Idle) {
                if (commands_.empty()) return;
                std::vector<std::uint32_t> words = std::move(commands_.front());
                commands_.pop_front();
                execute(words);
            } else if (state_ == State::Voices) {
                const std::uint32_t count = dsp_.voice_count();
                while (voice_ < count && released_ > voice_) dsp_.render_voice_at(voice_++);
                if (voice_ < count) return;
                end_block();
            } else {
                return;
            }
        }
    }

    void execute(const std::vector<std::uint32_t>& w) {
        const std::uint16_t high = static_cast<std::uint16_t>(w[0] >> 16);
        const std::uint16_t extra = static_cast<std::uint16_t>(w[0]);
        auto arg = [&](std::size_t i) { return i < w.size() ? w[i] : 0u; };
        if (verbosity_ > 1) logf(host_, "DSP: JASystem command %08x (%zu words)", w[0], w.size());
        switch ((high >> 8) & 0x3F) {
        case 1:
            dsp_.setup(extra, arg(1), arg(2), arg(3), arg(4));
            break;
        case 2:
            ++frames_;
            blocks_left_ = high & 0xFF;
            block_index_ = 0;
            if (four_channel()) {
                if (((arg(3) | arg(4)) & 0x7FFF0000u) && reported_++ < 8)
                    logf(host_, "DSP: JASystem four-channel output %08x %08x not modelled", arg(3), arg(4));
                dsp_.set_four_channel(arg(3), arg(4));
            }
            dsp_.begin_frame(arg(1), arg(2), extra);
            begin_block();
            return;
        case 13:
            if (four_channel() && reported_++ < 8) logf(host_, "DSP: JASystem command %08x not modelled", w[0]);
            break;
        case 14:
            if (galaxy()) dsp_.set_sample_base(arg(1));
            break;
        case 0: case 10: case 11: case 12: case 15:
            break;
        default:
            if (reported_++ < 8) logf(host_, "DSP: JASystem command %08x not modelled", w[0]);
            break;
        }
        send_task(4);
        send_audio(high);
    }

    void begin_block() {
        if (blocks_left_ == 0) {
            send_task(5);
            state_ = State::WaitTaskAction;
            return;
        }
        dsp_.prepare_block();
        ++block_index_;
        voice_ = 0;
        state_ = State::Voices;
    }

    void end_block() {
        released_ = 0;
        send_task(4);
        send_audio(static_cast<std::uint16_t>(0xFF00 | block_index_));
        --blocks_left_;
        dsp_.finish_block();
        begin_block();
    }

    static std::uint64_t thread_cpu_ns() {
        timespec t{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return std::uint64_t(t.tv_sec) * 1000000000ull + std::uint64_t(t.tv_nsec);
    }
    // Verbosity 1: the model's CPU time per audio frame, every 10 s.
    void report_cost(std::uint64_t ns) {
        cost_ns_ += ns;
        const auto now = std::chrono::steady_clock::now();
        if (!cost_started_) cost_since_ = now, cost_started_ = true;
        if (now - cost_since_ < std::chrono::seconds(10)) return;
        if (frames_) logf(host_, "DSP: JASystem %.3f ms CPU per audio frame; %u frames in 10 s", cost_ns_ / 1e6 / frames_,
                          frames_);
        cost_ns_ = 0;
        frames_ = 0;
        cost_since_ = now;
    }

    Host& host_;
    const int verbosity_;
    const bool inline_;
    const JaudioDsp::Variant variant_;
    JaudioDsp dsp_;
    State state_ = State::Idle;
    std::deque<std::vector<std::uint32_t>> commands_;
    std::vector<std::uint32_t> words_;   // the unit being received
    std::uint32_t left_ = 0;
    bool release_ = false;
    std::uint32_t voices_ = 0;   // the voice count of the last setup, on the mail thread
    std::uint32_t released_ = 0, voice_ = 0, blocks_left_ = 0, block_index_ = 0;
    std::uint64_t cost_ns_ = 0;
    std::chrono::steady_clock::time_point cost_since_;
    bool cost_started_ = false;
    std::uint32_t frames_ = 0;
    int reported_ = 0;
    // Units from the mail thread to the render thread. Sequentially consistent: each side sets
    // its blocked flag, then checks the other's counter under the mutex.
    std::deque<Unit> queue_;
    std::atomic<std::uint32_t> queued_{0}, applied_{0};
    std::atomic<bool> worker_blocked_{false};
    std::mutex mutex_;
    std::condition_variable wake_, idle_;
    bool stop_ = false;
    std::thread worker_;
};

} // namespace

std::unique_ptr<Microcode> create_jasystem_later(Host& host, std::uint32_t hash, const Options& options) {
    const auto variant = hash == kPikmin2Hash            ? JaudioDsp::Variant::Pikmin2
                         : hash == kTwilightPrincessHash ? JaudioDsp::Variant::TwilightPrincess
                         : hash == kGalaxyHash           ? JaudioDsp::Variant::Galaxy
                                                         : JaudioDsp::Variant::WindWaker;
    return std::make_unique<JasystemLater>(host, variant, options);
}

} // namespace starlet::dsp
