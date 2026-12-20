// Mailbox protocol of the early JAudio DSP microcode that Luigi's Mansion uploads
// (GLME01, 6112 bytes, IRAM hash 0x64d75375), and Animal Crossing's (GAFE01, 6656 bytes,
// 0xc94d7207); the signal path is jaudio_dsp.cpp.
//
// The microcode greets with 0x88881111. Commands are a header mail, whose bits 24-30 pick
// the handler, and operands: 0x80 nop (1 mail), 0x81 setup (5: voice count, voice table,
// render tables, ADPCM coefficients, effect lines), 0x82 frame (3: sub-frames and Q4.12
// mixer level, left and right PCM buffers), 0x8B table load (2). Animal Crossing's 0x8A and
// 0x8D take no operands and 0x8C (GBA key exchange, not modelled) one. Each is acked with
// 0x80000000 | its handler's address, 0x62 + 2 * command; a frame is acked with its
// sub-frame count instead, and 0x83 is not acked.
// Inside a frame, each mail renders the next 80-sample sub-frame and raises the DSP
// interrupt without a mail; the CPU answers with the next 0 after updating its voices.
// The microcode prepares each sub-frame, effect-ring reads included, before it waits for
// that sub-frame's mail: after the frame's ack, then after each sub-frame but the last.
// The render runs on a DSP thread, in parallel with the CPU as on the console, and the
// interrupt follows its end; Options::render_inline runs it on the mail thread. Each side
// wakes the other only when it is blocked: a futex wake per sub-frame costs the CPU thread
// more than the render. The CPU thread spins briefly before blocking; the render thread
// only while sub-frames follow each other quickly (render_wait.hpp).
#include "jaudio.hpp"
#include "jaudio_dsp.hpp"
#include "render_wait.hpp"
#include "starlet/os/thread_name.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace starlet::dsp {
namespace {

class JaudioEarly final : public Microcode {
public:
    JaudioEarly(Host& host, bool crossing, const Options& options)
        : host_(host), inline_(options.render_inline), crossing_(crossing),
          dsp_(host, crossing ? JaudioDsp::Variant::AnimalCrossing : JaudioDsp::Variant::Early, options) {}
    ~JaudioEarly() override {
        if (!worker_.joinable()) return;
        wait_idle();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
            wake_.notify_one();
        }
        worker_.join();
    }
    const char* name() const override { return crossing_ ? "Jaudio (Animal Crossing)" : "Jaudio (early)"; }
    void start() override {
        wait_idle();
        dsp_.reset();
        host_.send_mail(0x88881111u, false);
    }
    void mail(std::uint32_t value) override {
        wait_idle();
        if (next_ < subframes_) {
            subframe();
            return;
        }
        if (words_.empty()) expected_ = length((value >> 24) & 0x7F, crossing_);
        words_.push_back(value);
        if (words_.size() < expected_) return;
        execute();
        words_.clear();
    }

private:
    static std::size_t length(std::uint32_t opcode, bool crossing) {
        switch (opcode) {
        case 0x01: return 5;
        case 0x02: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: return 3;
        case 0x0C: return crossing ? 2 : 3;
        case 0x0A: return crossing ? 1 : 2;
        case 0x0B: return 2;
        default: return 1;
        }
    }
    void execute() {
        const std::uint32_t command = (words_[0] >> 24) & 0x7F;
        switch (command) {
        case 0x01: dsp_.setup(words_[0] & 0xFFFF, words_[1], words_[2], words_[3], words_[4]); break;
        case 0x02:
            subframes_ = (words_[0] >> 16) & 0xFF;
            next_ = 0;
            dsp_.begin_frame(words_[1], words_[2], words_[0] & 0xFFFF);
            host_.send_mail(0x80000000u | subframes_, false);
            prepare_next();
            return;
        case 0x03: return;
        case 0x00:
        case 0x0B:
            break;
        case 0x0A:
        case 0x0D:
            if (crossing_) break;
            [[fallthrough]];
        default:
            if (!reported_) logf(host_, "DSP: Jaudio command %08x not modelled", words_[0]);
            reported_ = true;
            break;
        }
        host_.send_mail(0x80000062u + 2 * command, false);
    }
    void render() {
        dsp_.render_voices();
        dsp_.finish_block();
    }
    void prepare_next() {
        if (next_ < subframes_) dsp_.prepare_block();
    }
    void subframe() {
        ++next_;
        if (inline_) {
            render();
            host_.raise_interrupt();
            prepare_next();
            return;
        }
        if (!worker_.joinable()) worker_ = std::thread([this] { work(); });
        job_.store(true);
        if (worker_blocked_.load()) {
            std::lock_guard<std::mutex> lock(mutex_);
            wake_.notify_one();
        }
    }
    void work() {
        os::name_thread("dsp-render");
        RenderWait wait;
        bool frame_end = true;
        for (;;) {
            const auto ready = [this] { return job_.load(); };
            if (!(wait.poll(frame_end) && spin(ready, kRenderPoll)) && !ready()) {
                std::unique_lock<std::mutex> lock(mutex_);
                worker_blocked_.store(true);
                wake_.wait(lock, [this] { return job_.load() || stop_; });
                worker_blocked_.store(false);
                if (stop_) return;
            }
            wait.arrived();
            frame_end = next_ >= subframes_;
            render();
            host_.post_interrupt();
            prepare_next();
            job_.store(false);
            if (cpu_blocked_.load()) {
                std::lock_guard<std::mutex> lock(mutex_);
                idle_.notify_all();
            }
        }
    }
    // The voice and frame state belongs to the render until it ends.
    void wait_idle() {
        if (!job_.load() || spin([this] { return !job_.load(); })) return;
        std::unique_lock<std::mutex> lock(mutex_);
        cpu_blocked_.store(true);
        idle_.wait(lock, [this] { return !job_.load(); });
        cpu_blocked_.store(false);
    }
    Host& host_;
    const bool inline_, crossing_;
    std::mutex mutex_;
    std::condition_variable wake_, idle_;
    // Sequentially consistent: a side sets its blocked flag, then checks the other's flag
    // under the mutex, so a wake is never lost between a spin and a block.
    std::atomic<bool> job_{false}, worker_blocked_{false}, cpu_blocked_{false};
    bool stop_ = false;
    std::thread worker_;
    JaudioDsp dsp_;
    std::vector<std::uint32_t> words_;
    std::size_t expected_ = 1;
    std::uint32_t subframes_ = 0, next_ = 0;
    bool reported_ = false;
};

} // namespace

std::unique_ptr<Microcode> create_jaudio_early(Host& host, std::uint32_t hash, const Options& options) {
    return std::make_unique<JaudioEarly>(host, hash == kAnimalCrossingHash, options);
}

} // namespace starlet::dsp
