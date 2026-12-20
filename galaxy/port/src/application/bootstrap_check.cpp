#include "application/native_boot.hpp"
#include "assets/rarc.hpp"
#include <JSystem/JKernel/JKRArchive.hpp>
#include "platform/native_game_memory.hpp"
#include "platform/embedded_assets.hpp"
#include <JSystem/JKernel/JKRDisposer.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <Game/System/HeapMemoryWatcher.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <revolution/dvd.h>
#include <revolution/os.h>
#include <array>
#include <atomic>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <sys/resource.h>

namespace {
void require(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }
struct Video : galaxy::platform::VideoBackend {
    unsigned retraces = 0;
    void retrace(const galaxy::platform::VideoOutput& output) override {
        require(!output.configured && output.black, "check must not request display ownership");
        ++retraces;
    }
};
unsigned disposed = 0;
std::atomic<unsigned> alarms_fired{0};
void alarm_callback(OSAlarm*, OSContext*) { ++alarms_fired; }
struct Consumer : JKRDisposer {
    OSAlarm pending{};
    Consumer() {
        OSCreateAlarm(&pending); OSSetAlarm(&pending, OSMillisecondsToTicks(10000), alarm_callback);
    }
    ~Consumer() override {
        require(!pending.handler, "alarm service quiesces before disposing borrowed heap storage");
        OSCancelAlarm(&pending);
        (void)VIGetRetraceCount();
        require(DVDConvertPathToEntrynum("/LayoutData/TitleLogo.arc") >= 0, "DVD remains live during heap disposal");
        require(galaxy::platform::embedded_asset(galaxy::platform::EmbeddedAsset::story_progress).size() != 0,
                "embedded storage remains live during heap disposal");
        ++disposed;
    }
};
void check() {
    DVDInit(); VIInit();
    require(!JKRFileLoader::getGlbResource("missing-bootstrap-resource", nullptr), "archive volume service initialized");
    HeapMemoryWatcher::createRootHeap();
    require(JKRHeap::sRootHeap && HeapMemoryWatcher::sRootHeapGDDR3, "Petari root heap startup");
    (void)new (JKRHeap::sRootHeap, 0) Consumer;
    auto* bytes = JKRHeap::sRootHeap->alloc(4096, 32);
    require(bytes, "root allocation"); JKRHeap::sRootHeap->free(bytes);
    DVDFileInfo file{};
    require(DVDOpen("/LayoutData/TitleLogo.arc", &file), "open actual title archive");
    alignas(32) std::array<unsigned char, 32> header{};
    const auto read = DVDReadPrio(&file, header.data(), header.size(), 0, 2);
    const bool closed = DVDClose(&file);
    require(read == static_cast<int>(header.size()) && closed, "DVD worker read/close");
    require((header[0]=='Y' && header[1]=='a' && header[2]=='z' && header[3]=='0') ||
            (header[0]=='R' && header[1]=='A' && header[2]=='R' && header[3]=='C'), "original title archive header");
    const auto free_before = JKRHeap::sRootHeap->getTotalFreeSize();
    require(DVDOpen("/AudioRes/Seqs/JaiSeq.arc", &file), "original sequence archive");
    std::vector<u8> sequence_bytes(file.length);
    require(DVDReadPrio(&file, sequence_bytes.data(), sequence_bytes.size(), 0, 2) == static_cast<s32>(sequence_bytes.size()), "sequence archive bytes");
    DVDClose(&file);
    const galaxy::assets::RarcView sequence({sequence_bytes.data(), sequence_bytes.size()});
    auto* sequence_archive = JKRArchive::mount("/AudioRes/Seqs/JaiSeq.arc", JKRArchive::MOUNT_MODE_MEM, JKRHeap::sRootHeap, JKRArchive::MOUNT_DIRECTION_1);
    require(sequence_archive, "native resident sequence archive mount");
    unsigned sequences = 0;
    for (std::size_t i = 0; i < sequence.entries().size(); ++i) {
        const auto& entry = sequence.entries()[i];
        if (entry.is_directory()) continue;
        const auto expected = sequence.file(i);
        const auto* actual = sequence_archive->getResource(entry.id);
        require(actual && sequence_archive->getResSize(actual) == expected.size() && !std::memcmp(actual, expected.data(), expected.size()), "original sequence bytes preserved");
        ++sequences;
    }
    sequence_archive->unmount();
    require(JKRHeap::sRootHeap->getTotalFreeSize() == free_before, "sequence archive ownership released");
    std::printf("sequence_archive=PASS entries=%u source_bytes=%zu\n", sequences, sequence_bytes.size());
    const auto count_before = alarms_fired.load();
    OSAlarm one_shot{}; OSCreateAlarm(&one_shot);
    OSSetAlarm(&one_shot, OSMillisecondsToTicks(1), alarm_callback);
    const auto before = OSGetTime();
    VIWaitForRetrace(); VIWaitForRetrace();
    require(OSGetTime() > before, "monotonic game clock");
    OSCancelAlarm(&one_shot); require(alarms_fired.load() == count_before + 1, "bootstrap owns actual alarm callback service");
}
}
int main(int argc, char** argv) {
    if (argc != 3) { std::fprintf(stderr, "usage: galaxy_bootstrap_check EXTRACTED_DISC EMBEDDED\n"); return 2; }
    try {
        struct FailingVideo : Video {
            std::uint64_t monotonic_ns() override { throw std::runtime_error("injected backend failure"); }
        } failing;
        bool rolled_back = false;
        try { galaxy::application::NativeBoot boot(argv[1], argv[2], failing); }
        catch (const std::runtime_error& error) { rolled_back = std::string(error.what()) == "injected backend failure"; }
        require(rolled_back && !JKRHeap::sRootHeap, "failed video startup rolls back DVD/assets/arenas");
        Video video;
        // Two lifetimes also exercise worker join, arena release and clock reuse.
        for (unsigned i = 0; i < 2; ++i) {
            galaxy::application::NativeBoot boot(argv[1], argv[2], video);
            bool duplicate = false;
            try { galaxy::application::NativeBoot second(argv[1], argv[2], video); }
            catch (const std::logic_error&) { duplicate = true; }
            require(duplicate, "duplicate application startup rejected");
            check();
        }
        require(!JKRHeap::sRootHeap && disposed == 2, "application shutdown disposes consumers and releases roots");
        rusage usage{}; require(!getrusage(RUSAGE_SELF, &usage), "memory measurement");
#ifdef __APPLE__
        const auto peak_kib = usage.ru_maxrss / 1024;
#else
        const auto peak_kib = usage.ru_maxrss;
#endif
        std::printf("platform_startup=PASS rollback=PASS lifetimes=2 retraces=%u arenas_mib=96 peak_rss_kib=%ld game_boot=NOT_TESTED display=UNTOUCHED audio=UNTOUCHED\n", video.retraces, peak_kib);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "startup failed: %s\n", error.what()); return 1;
    }
}
