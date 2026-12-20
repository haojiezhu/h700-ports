#include "jaudio_fixture.hpp"

#include "starlet/dsp/microcode.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace starlet::dsp;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

struct FakeHost : Host {
    std::vector<std::uint8_t> main = std::vector<std::uint8_t>(jaudio_fixture::kMainBytes);
    std::vector<std::uint8_t> aram_bytes = std::vector<std::uint8_t>(kAramBytes);
    std::vector<std::pair<std::uint32_t, bool>> mails;
    int interrupts = 0;
    std::atomic<int> posted{0};
    std::vector<std::string> lines;

    void send_mail(std::uint32_t mail, bool interrupt) override { mails.emplace_back(mail, interrupt); }
    void raise_interrupt() override { ++interrupts; }
    void post_interrupt() override { posted.fetch_add(1); }
    std::uint8_t* main_memory(std::uint32_t address, std::uint32_t size) override {
        return address < main.size() && size <= main.size() - address ? &main[address] : nullptr;
    }
    const std::uint8_t* aram() override { return aram_bytes.data(); }
    void log(const char* line) override { lines.emplace_back(line); }

    // Mails since the previous call.
    std::vector<std::pair<std::uint32_t, bool>> take() { return std::exchange(mails, {}); }
};

using Mails = std::vector<std::pair<std::uint32_t, bool>>;

void selection() {
    const std::uint8_t a = 'a';
    check(microcode_hash(&a, 1) == 0xE40C292Cu, "the IRAM hash is FNV-1a");
    FakeHost host;
    check(!create_microcode(0x12345678u, host), "an unknown microcode has no model");
    auto early = create_microcode(kJaudioEarlyHash, host);
    auto jasystem = create_microcode(kJasystemHash, host);
    check(early && std::strcmp(early->name(), "Jaudio (early)") == 0, "Luigi's Mansion's hash selects the early model");
    check(jasystem && std::strcmp(jasystem->name(), "JASystem") == 0, "Sunshine's hash selects JASystem");
    auto ww = create_microcode(kWindWakerHash, host);
    auto pk2 = create_microcode(kPikmin2Hash, host);
    check(ww && std::strcmp(ww->name(), "JASystem (The Wind Waker)") == 0, "The Wind Waker's hash selects its model");
    check(pk2 && std::strcmp(pk2->name(), "JASystem (Pikmin 2)") == 0, "Pikmin 2's hash selects its model");
}

void send(Microcode& m, std::initializer_list<std::uint32_t> words) {
    for (std::uint32_t w : words) m.mail(w);
}

void early_protocol() {
    FakeHost host;
    Options options;
    options.render_inline = true;
    auto m = create_microcode(kJaudioEarlyHash, host, options);
    m->start();
    check(host.take() == Mails{{0x88881111u, false}}, "early: greets with 88881111");

    send(*m, {0x80000000u});
    check(host.take() == Mails{{0x80000062u, false}}, "early: 0x80 is one mail, acked 80000062");
    send(*m, {0x81000000u, 0x100000, 0x110000, 0x112000});
    check(host.take().empty(), "early: 0x81 waits for its fifth mail");
    send(*m, {0x113000});
    check(host.take() == Mails{{0x80000064u, false}}, "early: 0x81 is five mails, acked 80000064");
    send(*m, {0x83000000u});
    check(host.take().empty(), "early: 0x83 is not acked");
    send(*m, {0x84000000u, 1});
    check(host.take().empty(), "early: 0x84 waits for its third mail");
    send(*m, {2});
    check(host.take() == Mails{{0x8000006Au, false}}, "early: 0x84 is three mails, acked 8000006A");
    check(host.lines.size() == 1, "early: an unmodelled command is reported once");
    send(*m, {0x8A000000u, 0});
    check(host.take() == Mails{{0x80000076u, false}}, "early: 0x8A is two mails, acked 80000076");
    send(*m, {0x8B000000u, 0});
    check(host.take() == Mails{{0x80000078u, false}}, "early: 0x8B is two mails, acked 80000078");
    send(*m, {0x8C000000u, 0, 0});
    check(host.take() == Mails{{0x8000007Au, false}}, "early: 0x8C is three mails, acked 8000007A");

    send(*m, {0x82031000u, 0x200000, 0x210000});
    check(host.take() == Mails{{0x80000003u, false}}, "early: a frame is acked with its sub-frame count");
    for (int n = 1; n <= 3; ++n) {
        send(*m, {0});
        check(host.take().empty() && host.interrupts == n, "early: each mail in a frame renders one interrupt");
    }
    send(*m, {0x80000000u});
    check(host.take() == Mails{{0x80000062u, false}}, "early: commands resume after the last sub-frame");
    check(host.posted.load() == 0, "early: inline renders raise the interrupt directly");
}

void early_threaded() {
    FakeHost host;
    auto m = create_microcode(kJaudioEarlyHash, host);
    m->start();
    send(*m, {0x81000000u, 0x100000, 0x110000, 0x112000, 0x113000, 0x82021000u, 0x200000, 0x210000, 0, 0});
    m.reset();
    check(host.posted.load() == 2 && host.interrupts == 0, "early: a render thread posts each sub-frame's interrupt");
}

void jasystem_protocol() {
    FakeHost host;
    Options options;
    options.render_inline = true;
    auto m = create_microcode(kJasystemHash, host, options);
    m->start();
    check(host.take() == Mails{{0xDCD10000u, true}, {0xF3551111u, false}}, "jasystem: boots with DCD10000, F3551111");
    send(*m, {1, 0x80000000u});
    check(host.take() == Mails{{0xDCD10004u, true}, {0xF3558000u, false}}, "jasystem: a command is acked with its high half");
    send(*m, {5, 0x81000000u, 0x100000, 0x110000, 0x112000});
    check(host.take().empty(), "jasystem: a command runs after its last word");
    send(*m, {0x113000});
    check(host.take() == Mails{{0xDCD10004u, true}, {0xF3558100u, false}}, "jasystem: setup acked F3558100");
    send(*m, {3, 0x82021000u, 0x200000, 0x210000});
    check(host.take().empty(), "jasystem: a render waits for the voice mask");
    send(*m, {0, 0, 0});
    check(host.take() == Mails{{0xDCD10004u, true}, {0xF355FF01u, false}}, "jasystem: a block reports F355FF01");
    send(*m, {0, 0, 0});
    check(host.take() == Mails{{0xDCD10004u, true}, {0xF355FF02u, false}, {0xDCD10005u, true}},
          "jasystem: the last block ends the frame with DCD10005");
    send(*m, {1, 0x80000000u});
    check(host.take().empty(), "jasystem: commands wait for the task action after a frame");
    send(*m, {0xCDD10003u});
    check(host.take() == Mails{{0xDCD10004u, true}, {0xF3558000u, false}}, "jasystem: CDD10003 runs the queue");
}

constexpr std::uint32_t kLaterTable = 0x100000, kLaterVoices = 20;

// Voice blocks of 0x180 bytes, enabled, each a constant source (type 6) with no sends.
void later_voices(FakeHost& host) {
    for (std::uint32_t v = 0; v < kLaterVoices; ++v) {
        std::uint8_t* b = &host.main[kLaterTable + v * 0x180];
        b[1] = 1;      // 0x400 enabled
        b[0x101] = 6;  // 0x480 type
    }
}

void later_protocol(std::uint32_t hash) {
    FakeHost host;
    constexpr std::uint32_t kTable = kLaterTable, voices = kLaterVoices;
    later_voices(host);
    Options options;
    options.render_inline = true;
    auto m = create_microcode(hash, host, options);
    m->start();
    check(host.take() == Mails{{0xDCD10000u, true}, {0xF3551111u, false}}, "later: boots with DCD10000, F3551111");
    send(*m, {5, 0x81000000u | voices, kTable, 0x110000, 0x112000, 0x113000});
    check(host.take() == Mails{{0xDCD10004u, true}, {0xF3558100u, false}}, "later: setup acked F3558100");
    send(*m, {2, 0x8D00000Au, 0x120000});
    check(host.take() == Mails{{0xDCD10004u, true}, {0xF3558D00u, false}}, "later: the Dolby delay is acked");
    send(*m, {3, 0x82024000u, 0x200000, 0x210000});
    check(host.take().empty(), "later: a render waits for the voices' releases");
    send(*m, {0, 0x0000FFFFu});
    check(host.take().empty(), "later: the first group's release renders voices 0-15 only");
    send(*m, {0, 0x0001F000u});
    check(host.take() == Mails{{0xDCD10004u, true}, {0xF355FF01u, false}}, "later: a block reports F355FF01");
    send(*m, {0, 0x00030000u});
    check(host.take() == Mails{{0xDCD10004u, true}, {0xF355FF02u, false}, {0xDCD10005u, true}},
          "later: a release of a later group lets every voice before it through");
    send(*m, {1, 0x80000000u});
    check(host.take().empty(), "later: commands wait for the task action after a frame");
    send(*m, {0xCDD10003u});
    check(host.take() == Mails{{0xDCD10004u, true}, {0xF3558000u, false}}, "later: CDD10003 runs the queue");
    check(host.lines.empty(), "later: voices render without reports");
}

// The render thread sends the same mails and leaves the same memory as inline rendering.
void later_threaded(std::uint32_t hash) {
    auto run = [&](bool render_inline, Mails& mails) {
        FakeHost host;
        later_voices(host);
        Options options;
        options.render_inline = render_inline;
        auto m = create_microcode(hash, host, options);
        m->start();
        send(*m, {5, 0x81000000u | kLaterVoices, kLaterTable, 0x110000, 0x112000, 0x113000});
        for (int frame = 0; frame < 3; ++frame) {
            send(*m, {3, 0x82024000u, 0x200000, 0x210000});
            for (int block = 0; block < 2; ++block) send(*m, {0, 0x0000FFFFu, 0, 0x0001F000u});
            send(*m, {0xCDD10003u});
        }
        m.reset();
        mails = host.take();
        return jaudio_fixture::hash(host.main.data(), jaudio_fixture::kMainBytes);
    };
    Mails inline_mails, threaded_mails;
    const std::uint32_t inline_hash = run(true, inline_mails);
    const std::uint32_t threaded_hash = run(false, threaded_mails);
    check(inline_mails.size() == 2 + 2 + 3 * 5 && threaded_mails == inline_mails && threaded_hash == inline_hash,
          "later threaded: same mails and memory as inline");
}

// Luigi's Mansion's model reads only the enabled and done words of a voice the microcode skips,
// except the table's last block, which stays in data memory; with full_reads it reads every
// block whole. Main memory and data memory outside the voice loop come out the same.
void early_skipped_voices() {
    struct ReadHost final : FakeHost {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> voice_reads;
        std::vector<std::vector<std::uint16_t>> checkpoints;
        bool read_main(std::uint32_t address, std::uint16_t* words, std::uint32_t count, DmaData data) override {
            if (data == DmaData::voice) voice_reads.emplace_back(address, count);
            return Host::read_main(address, words, count, data);
        }
        void checkpoint(std::uint16_t* dram) override { checkpoints.emplace_back(dram, dram + 0x1000); }
    };
    using namespace jaudio_fixture;
    auto run = [](bool full_reads, ReadHost& host) {
        build(host.main.data(), host.aram_bytes.data(), true);
        for (std::uint32_t v : {1u, 4u, 5u, kVoices - 1}) put16(host.main.data(), kVoiceTable + v * 0x180, 0);
        Options options;
        options.render_inline = true;
        options.full_reads = full_reads;
        auto m = create_microcode(kJaudioEarlyHash, host, options);
        m->start();
        for (std::uint32_t mail : mails(true)) m->mail(mail);
    };
    ReadHost lazy, full;
    run(false, lazy);
    run(true, full);
    bool reads_ok = !lazy.voice_reads.empty();
    int short_reads = 0;
    for (std::size_t i = 0; i < lazy.voice_reads.size(); ++i) {
        const auto [address, count] = lazy.voice_reads[i];
        const std::uint32_t v = (address - kVoiceTable) / 0x180;
        const bool off = v == 1 || v == 4 || v == 5;
        if (v == kVoices - 1) reads_ok &= count == 0xC0;
        else if (count == 0xC0) reads_ok &= !off && i > 0 && lazy.voice_reads[i - 1] == std::make_pair(address, 2u);
        else {
            reads_ok &= count == 2;
            short_reads += off;
        }
    }
    reads_ok &= short_reads == 3 * int(kFrames * kBlocks);
    for (const auto& read : full.voice_reads) reads_ok &= read.second == 0xC0;
    check(reads_ok, "early: an off voice's block is read two words at a time, except the last");
    bool same = lazy.main == full.main && !lazy.checkpoints.empty() &&
                lazy.checkpoints.size() == full.checkpoints.size();
    const std::size_t per_block = kVoices + 2;
    for (std::size_t i = 0; same && i < lazy.checkpoints.size(); ++i) {
        const std::size_t at = i % per_block;
        if (at == 0 || at >= kVoices) same &= lazy.checkpoints[i] == full.checkpoints[i];
    }
    check(same, "early: skipped reads leave main memory and block data memory unchanged");
}

// Main memory after the fixture, as gc-recomp's model left it before the move (dsp-record 3eb9c02).
void fixture(std::uint32_t hash, bool early, bool render_inline) {
    FakeHost host;
    jaudio_fixture::build(host.main.data(), host.aram_bytes.data(), early);
    Options options;
    options.render_inline = render_inline;
    auto m = create_microcode(hash, host, options);
    m->start();
    for (std::uint32_t mail : jaudio_fixture::mails(early)) m->mail(mail);
    m.reset();
    const std::uint32_t expected = early ? 0x131C4173u : 0xBD794E04u;
    const std::uint32_t got = jaudio_fixture::hash(host.main.data(), jaudio_fixture::kMainBytes);
    if (got != expected) std::fprintf(stderr, "fixture hash %08x, expected %08x\n", got, expected);
    std::string what = std::string(early ? "early" : "jasystem") + (render_inline ? " inline" : " threaded") +
                       ": the fixture renders as before";
    check(got == expected && host.lines.empty(), what.c_str());
}

// Each DMA names what it moves, at the address the microcode programs.
void dma_kinds() {
    struct KindHost final : FakeHost {
        struct Dma {
            std::uint32_t address, count;
            DmaData data;
            bool write;
        };
        std::vector<Dma> dmas;
        bool read_main(std::uint32_t address, std::uint16_t* words, std::uint32_t count, DmaData data) override {
            dmas.push_back({address, count, data, false});
            return Host::read_main(address, words, count, data);
        }
        bool write_main(std::uint32_t address, const std::uint16_t* words, std::uint32_t count,
                        DmaData data) override {
            dmas.push_back({address, count, data, true});
            return Host::write_main(address, words, count, data);
        }
    } host;
    using namespace jaudio_fixture;
    build(host.main.data(), host.aram_bytes.data(), false);
    Options options;
    options.render_inline = true;
    auto m = create_microcode(kJasystemHash, host, options);
    m->start();
    for (std::uint32_t mail : mails(false)) m->mail(mail);
    m.reset();
    bool ok = true;
    int voices = 0, samples = 0;
    for (const auto& d : host.dmas) {
        const bool voice = d.address >= kVoiceTable && d.address < kVoiceTable + kVoices * 0x180;
        voices += voice;
        samples += d.data == DmaData::samples;
        if (voice) ok &= d.data == DmaData::voice && (d.address - kVoiceTable) % 0x180 == 0;
        else if (d.address == kTables || d.address == kAdpcm) ok &= d.data == DmaData::table && !d.write;
        else if (d.address == kEffects) ok &= d.data == DmaData::effects && !d.write;
        else if (d.address >= kLeft && d.address < kRing) ok &= d.data == DmaData::output && d.write;
        else ok &= d.data == DmaData::samples;
    }
    ok &= voices > 0 && samples > 0 && hash(host.main.data(), kMainBytes) == 0xBD794E04u;
    check(ok, "jasystem: DMAs name voice blocks, tables, effects, samples and outputs");
}

} // namespace

int main() {
    selection();
    early_protocol();
    early_threaded();
    early_skipped_voices();
    jasystem_protocol();
    later_protocol(kWindWakerHash);
    later_protocol(kPikmin2Hash);
    later_threaded(kWindWakerHash);
    later_threaded(kPikmin2Hash);
    dma_kinds();
    for (bool render_inline : {true, false}) {
        fixture(kJaudioEarlyHash, true, render_inline);
        fixture(kJasystemHash, false, render_inline);
    }
    if (failures) return 1;
    std::printf("dsp jaudio: ok\n");
    return 0;
}
