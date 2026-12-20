#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include "platform/native_dvd.hpp"
#include <Game/System/FileLoader.hpp>
#include <Game/System/FileRipper.hpp>
#include <Game/Util/FileUtil.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRSolidHeap.hpp>
#include <JSystem/JUtility/JUTException.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <strings.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
JKRExpHeap* stationed_heap;
JKRHeap* paired_napa;
JKRHeap* paired_gddr;
} // namespace
void JUTException::panic_f(const char*, int, const char*, ...) { std::abort(); }
// Bootstrap bindings only; loader, DVD, archives, heaps and OS are actual implementations.
namespace MR {
JKRHeap* getCurrentHeap() { return JKRHeap::getCurrentHeap(); }
JKRExpHeap* getStationedHeapNapa() { return stationed_heap; }
JKRHeap* getHeapNapa(const JKRHeap* heap) { return heap == paired_napa || heap == paired_gddr ? paired_napa : nullptr; }
JKRHeap* getHeapGDDR3(const JKRHeap* heap) {
    return heap == paired_napa || heap == paired_gddr ? paired_gddr : nullptr;
}
bool isEqualStringCase(const char* a, const char* b) { return !::strcasecmp(a, b); }
} // namespace MR
namespace {
using Buffer = std::vector<u8>;
void require(bool condition, const char* reason) {
    if (!condition) {
        std::fprintf(stderr, "FileLoader check failed: %s\n", reason);
        std::abort();
    }
}
template <class F> void rejects(F f, const char* reason) {
    bool rejected = false;
    try {
        f();
    } catch (const std::exception&) {
        rejected = true;
    }
    require(rejected, reason);
}
template <class F> void until(F predicate, const char* reason) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate()) {
        require(std::chrono::steady_clock::now() < deadline, reason);
        std::this_thread::yield();
    }
}
void put16(Buffer& b, std::size_t at, u16 value) {
    b.at(at) = value >> 8;
    b.at(at + 1) = value;
}
void put32(Buffer& b, std::size_t at, u32 value) {
    for (unsigned i = 0; i < 4; ++i)
        b.at(at + i) = value >> (24 - 8 * i);
}
u16 hash(const std::string& s) {
    u16 value = 0;
    for (signed char c : s)
        value = 3 * value + c;
    return value;
}
Buffer archive(const char* name, const Buffer& contents) {
    Buffer strings{'r', 'o', 'o', 't', 0};
    strings.insert(strings.end(), name, name + std::strlen(name) + 1);
    const u32 data_at = (0x64 + strings.size() + 31) & ~31u;
    Buffer b(data_at + contents.size());
    put32(b, 0, 0x52415243);
    put32(b, 4, b.size());
    put32(b, 8, 32);
    put32(b, 12, data_at - 32);
    put32(b, 16, contents.size());
    put32(b, 20, contents.size());
    put32(b, 32, 1);
    put32(b, 36, 32);
    put32(b, 40, 1);
    put32(b, 44, 0x30);
    put32(b, 48, strings.size());
    put32(b, 52, 0x44);
    put16(b, 56, 1);
    put32(b, 64, 0x524f4f54);
    put16(b, 72, hash("root"));
    put16(b, 74, 1);
    put16(b, 80, 0);
    put16(b, 82, hash(name));
    put32(b, 84, 0x11000005);
    put32(b, 92, contents.size());
    std::copy(strings.begin(), strings.end(), b.begin() + 0x64);
    std::copy(contents.begin(), contents.end(), b.begin() + data_at);
    return b;
}
Buffer yaz(const Buffer& source) {
    Buffer b(16);
    std::memcpy(b.data(), "Yaz0", 4);
    put32(b, 4, source.size());
    for (std::size_t at = 0; at < source.size(); at += 8) {
        b.push_back(0xff);
        b.insert(b.end(), source.begin() + at, source.begin() + std::min(at + 8, source.size()));
    }
    return b;
}
struct Fixture {
    std::string directory;
    Buffer fst;
    std::vector<std::pair<std::string, Buffer>> files;
    Buffer child = archive("leaf.bin", {2, 4, 6});
    Buffer parent = archive("child.arc", child);
    Fixture() {
        char path[] = "/tmp/galaxy-loader-XXXXXX";
        require(mkdtemp(path), "fixture directory");
        directory = path;
        files = {{"raw", {1, 3, 5, 7, 9}},
                 {"empty", {}},
                 {"child.arc", child},
                 {"parent.arc", yaz(parent)},
                 {"bad", {'Y', 'a', 'z', '0', 0, 0, 0, 1}},
                 {"bad.arc", {0, 1, 2, 3}},
                 {"gone", {3, 2, 1}},
                 {"secondary.arc", archive("child.yaz", yaz(child))}};
        for (unsigned i = 0; i < 390; ++i)
            files.push_back({"file" + std::to_string(i), Buffer{u8(i), u8(i >> 8), 42}});
        fst.resize((files.size() + 1) * 12);
        put32(fst, 0, 0x01000000);
        put32(fst, 8, files.size() + 1);
        Buffer names{0};
        for (std::size_t i = 0; i < files.size(); ++i) {
            put32(fst, 12 * (i + 1), names.size());
            put32(fst, 12 * (i + 1) + 8, files[i].second.size());
            names.insert(names.end(), files[i].first.begin(), files[i].first.end());
            names.push_back(0);
            std::ofstream out(directory + "/" + files[i].first, std::ios::binary);
            if (!files[i].second.empty())
                out.write(reinterpret_cast<const char*>(files[i].second.data()), files[i].second.size());
            require(bool(out), "fixture file");
        }
        fst.insert(fst.end(), names.begin(), names.end());
    }
    ~Fixture() {
        for (const auto& file : files)
            unlink((directory + "/" + file.first).c_str());
        rmdir(directory.c_str());
    }
};
void load(FileLoader& loader, const char* path, JKRHeap* heap, bool jam = false, u8* provided = nullptr) {
    loader.requestLoadToMainRAM(path, provided, heap, JKRDvdRipper::ALLOC_DIRECTION_FORWARD, jam);
}
void basic_and_waiters(JKRExpHeap* heap) {
    const auto before = heap->getTotalFreeSize();
    {
        FileLoader loader;
        OSSuspendThread(loader.mLoaderThread->mThread);
        std::array<std::thread, 8> producers;
        for (auto& t : producers)
            t = std::thread([&] { load(loader, "/RaW", heap); });
        for (auto& t : producers)
            t.join();
        require(loader.mRequestedFileCount == 1 && loader.mFileHolder->mEntries.size() == 1,
                "atomic duplicate reservation");
        require(loader.isLoaded("/raw"), "pending successful reservation remains loaded");
        auto* entry = loader.mFileHolder->findEntry("/raw");
        std::atomic<unsigned> ready{0}, completed{0};
        std::array<std::thread, 8> waiters;
        for (auto& t : waiters)
            t = std::thread([&] {
                ++ready;
                entry->waitReadDone();
                ++completed;
            });
        until([&] { return ready == 8; }, "all completion waiters enter");
        OSResumeThread(loader.mLoaderThread->mThread);
        for (auto& t : waiters)
            t.join();
        require(completed == 8, "completion broadcasts to every entry waiter");
        auto* bytes = static_cast<u8*>(loader.receiveFile("/RAW"));
        require(bytes && bytes[0] == 1 && bytes[4] == 9 && entry->mContextSize == 5,
                "raw logical extent excludes padding");
        require(loader.getRequestFileInfoConst("/raw")->_88 == 2, "request done precedes entry wake");
        for (auto& t : waiters)
            t = std::thread([&] { require(loader.receiveFile("/raw") == bytes, "multiple loader receivers"); });
        for (auto& t : waiters)
            t.join();
        loader.clearRequestFileInfo(false);
        require(loader.mRequestedFileCount == 0 && loader.receiveFile("/raw") == bytes,
                "clear keeps completed resource available");
        load(loader, "/raw", heap);
        require(loader.mRequestedFileCount == 0, "completed resource suppresses duplicate after clear");
        loader.removeFile("/raw");
        require(!loader.isLoaded("/raw"), "explicit removal permits subsequent request");
        load(loader, "/raw", heap);
    }
    require(heap->getTotalFreeSize() == before, "pending destructor drains and restores allocations");
}
void ordering_and_capacity(JKRExpHeap* heap) {
    const auto before = heap->getTotalFreeSize();
    {
        FileLoader loader;
        OSSuspendThread(loader.mLoaderThread->mThread);
        load(loader, "/file0", heap);
        load(loader, "/file1", heap);
        load(loader, "/file2", heap, true);
        auto& q = loader.mLoaderThread->mQueue;
        auto* first = static_cast<RequestFileInfo*>(q.msgArray[q.firstIndex]);
        require(!std::strcmp(first->mFileName, "/file2"), "jam inserts before accepted FIFO requests");
        OSResumeThread(loader.mLoaderThread->mThread);
        loader.clearRequestFileInfo(true);
        require(loader.mRequestedFileCount == 0 && loader.isLoaded("/file0") && loader.isLoaded("/file2"),
                "active clear drains all requests");
        loader.removeHolderIfIsEqualHeap(heap);
        OSSuspendThread(loader.mLoaderThread->mThread);
        q.msgCount = 1;
        q.firstIndex = 0;
        load(loader, "/file0", heap);
        rejects([&] { load(loader, "/file1", heap); }, "queue rejection is explicit");
        require(loader.mRequestedFileCount == 1 && loader.mFileHolder->mEntries.size() == 1,
                "queue rejection rolls back entry and slot");
        OSResumeThread(loader.mLoaderThread->mThread);
        loader.clearRequestFileInfo(false);
        OSSuspendThread(loader.mLoaderThread->mThread);
        q.msgCount = 320;
        q.firstIndex = 0;
        loader.removeHolderIfIsEqualHeap(heap);
        for (unsigned i = 0; i < 320; ++i)
            load(loader, ("/file" + std::to_string(i)).c_str(), heap);
        rejects([&] { load(loader, "/file320", heap); }, "request capacity rejects before publication");
        require(loader.mRequestedFileCount == 320 && loader.mFileHolder->mEntries.size() == 320,
                "request overflow has no entry leak");
        OSResumeThread(loader.mLoaderThread->mThread);
        loader.clearRequestFileInfo(false);
        for (unsigned i = 320; i < 384; ++i)
            load(loader, ("/file" + std::to_string(i)).c_str(), heap);
        loader.clearRequestFileInfo(false);
        rejects([&] { load(loader, "/file384", heap); }, "file holder capacity bounded");
        require(loader.mRequestedFileCount == 0 && loader.mFileHolder->mEntries.size() == 384,
                "holder overflow leaves no pending slot");
        rejects([&] { load(loader, "/missing", heap); }, "missing FST entry rejected synchronously");
        const std::string long_name(128, 'a');
        rejects([&] { load(loader, long_name.c_str(), heap); }, "request file name cannot truncate");
    }
    require(heap->getTotalFreeSize() == before, "capacity cases restore heap");
}
void failures_and_borrowing(Fixture& fixture, JKRExpHeap* heap) {
    const auto before = heap->getTotalFreeSize();
    {
        FileLoader loader;
        OSSuspendThread(loader.mLoaderThread->mThread);
        load(loader, "/bad", heap);
        load(loader, "/raw", heap);
        loader.requestMountArchive("/bad.arc", heap, false);
        load(loader, "/gone", heap);
        unlink((fixture.directory + "/gone").c_str());
        OSResumeThread(loader.mLoaderThread->mThread);
        rejects([&] { loader.clearRequestFileInfo(false); }, "clear reports failed accepted work");
        require(loader.mRequestedFileCount == 0 && loader.receiveFile("/raw"),
                "failure does not skip later drain or recycling");
        require(!loader.isLoaded("/bad") && !loader.isMountedArchive("/bad.arc"),
                "failure cannot publish valid resource");
        rejects([&] { loader.receiveFile("/bad"); }, "failed file receivers share stored error");
        rejects([&] { loader.receiveArchive("/bad.arc"); }, "failed mount receiver sees error");
        rejects([&] { load(loader, "/bad", heap); }, "failed file has no implicit retry");
        require(loader.mRequestedFileCount == 0, "failed duplicate creates no request");
        loader.removeFile("/bad");
        auto* provided = static_cast<u8*>(heap->alloc(64, 32));
        load(loader, "/empty", heap, false, provided);
        require(loader.receiveFile("/empty") == provided && loader.mFileHolder->findEntry("/empty")->mContextSize == 0,
                "empty provided output identity and zero logical extent preserved");
        loader.removeFile("/empty");
        require(JKRHeap::getSize(provided, heap) >= 64, "provided output remains caller owned after removal");
        heap->free(provided);
        load(loader, "/bad", heap);
    }
    require(heap->getTotalFreeSize() == before, "failed destructor drains without throwing or leaking");
}
void receiver_cancellation_and_removal(JKRExpHeap* heap) {
    const auto before = heap->getTotalFreeSize();
    {
        FileLoader loader;
        OSSuspendThread(loader.mLoaderThread->mThread);
        load(loader, "/raw", heap);
        auto* entry = loader.mFileHolder->findEntry("/raw");
        OSThread receiver{};
        std::array<u8, 8192> stack{};
        require(OSCreateThread(
                    &receiver,
                    [](void* context) -> void* { return static_cast<FileLoader*>(context)->receiveFile("/raw"); },
                    &loader, stack.data() + stack.size(), stack.size(), 16, 0),
                "create cancellable receiver");
        OSResumeThread(&receiver);
        until(
            [&] {
                const auto token = OSDisableInterrupts();
                const bool sleeping = receiver.queue == &entry->mCompletion;
                OSRestoreInterrupts(token);
                return sleeping;
            },
            "receiver waits on pending completion while holding operation lock");
        OSCancelThread(&receiver);
        require(OSJoinThread(&receiver, nullptr), "cancelled receiver joins");
        load(loader, "/file0", heap);
        OSResumeThread(loader.mLoaderThread->mThread);
        require(loader.receiveFile("/raw") && loader.receiveFile("/file0"),
                "cancelled receiver releases locks and leaves accepted work intact");
        for (unsigned i = 0; i < 32; ++i) {
            loader.removeFile("/raw");
            OSSuspendThread(loader.mLoaderThread->mThread);
            load(loader, "/raw", heap);
            entry = loader.mFileHolder->findEntry("/raw");
            std::atomic<bool> captured{false};
            std::thread consumer([&] { captured = loader.receiveFile("/raw") != nullptr; });
            until(
                [&] {
                    const auto token = OSDisableInterrupts();
                    const bool sleeping = entry->mCompletion.head != nullptr;
                    OSRestoreInterrupts(token);
                    return sleeping;
                },
                "consumer is inside wait before removal starts");
            std::thread remover([&] { loader.removeFile("/raw"); });
            OSResumeThread(loader.mLoaderThread->mThread);
            consumer.join();
            remover.join();
            require(captured && !loader.isLoaded("/raw"), "receive captures result before competing removal");
        }
    }
    require(heap->getTotalFreeSize() == before, "cancelled receivers and receive/remove races restore heap");
}
void archives_and_solid(Fixture& fixture, JKRExpHeap* heap) {
    const auto before = heap->getTotalFreeSize();
    {
        FileLoader loader;
        loader.requestMountArchive("/parent.arc", heap, false);
        auto* parent = loader.receiveArchive("/parent.arc");
        require(parent && loader.mFileHolder->findEntry("/parent.arc")->mContextSize == fixture.parent.size(),
                "Yaz0 exact output flows through mount");
        auto* child_data = parent->getResource("child.arc");
        auto* child = loader.createAndAddArchive(child_data, heap, "/memory/child.arc");
        require(child && child->getResSize(child->getResource("leaf.bin")) == 3, "nested borrowed member archive");
        require(loader.createAndAddArchive(child_data, heap, "/MEMORY/CHILD.ARC") == child,
                "identical direct mount deduplicates");
        rejects(
            [&] { loader.createAndAddArchive(fixture.child.data(), fixture.child.size(), heap, "/memory/child.arc"); },
            "conflicting direct source rejected");
        rejects([&] { loader.removeFile("/parent.arc"); }, "mounted backing cannot be removed as ordinary file");
        loader.removeHolderIfIsEqualHeap(heap);
        require(!loader.isMountedArchive("/parent.arc") && !loader.isMountedArchive("/memory/child.arc") &&
                    !loader.isLoaded("/parent.arc"),
                "reverse archive teardown precedes backing removal");
        auto* solid = JKRSolidHeap::create(4 * 1024 * 1024, heap, false);
        require(solid, "solid heap");
        loader.requestMountArchive("/parent.arc", solid, false);
        auto* solid_archive = loader.receiveArchive("/parent.arc");
        require(solid_archive, "solid output mounts from explicit recorded size");
        auto* data = loader.receiveFile("/parent.arc");
        require(!galaxy::compat::resolve_native_resource_size(data), "solid source has no inferred allocation size");
        require(galaxy::compat::archive_memory_stats(*solid_archive).source_bytes == fixture.parent.size(),
                "serialized span not heap envelope");
        auto* secondary = loader.createAndAddArchive(fixture.files[7].second.data(), fixture.files[7].second.size(),
                                                     solid, "/secondary.arc");
        u32 decoded_size = 999;
        void* decoded = MR::decompressFileFromArchive(secondary, "child.yaz", solid, 32, &decoded_size);
        require(decoded && decoded_size == fixture.child.size(),
                "secondary decoder returns logical extent on solid heap");
        auto* decoded_archive = loader.createAndAddArchive(decoded, decoded_size, solid, "/decoded.arc");
        require(decoded_archive->getResSize(decoded_archive->getResource("leaf.bin")) == 3,
                "secondary solid archive actual resource read");
        loader.removeHolderIfIsEqualHeap(solid);
        solid->destroy();
    }
    require(heap->getTotalFreeSize() == before, "nested and solid parent allocation restoration");
    {
        std::vector<Buffer> sources(384, fixture.child);
        galaxy::compat::HeapAllocationScope scope(heap);
        ArchiveHolder holder;
        for (unsigned i = 0; i < 384; ++i)
            holder.createAndAdd(sources[i].data(), sources[i].size(), heap, ("arc" + std::to_string(i)).c_str());
        rejects([&] { holder.createAndAdd(fixture.child.data(), fixture.child.size(), heap, "overflow"); },
                "archive holder capacity bounded");
        require(holder.mEntries.size() == 384, "archive overflow no partial entry");
    }
    require(heap->getTotalFreeSize() == before, "archive holder destructor restores metadata");
}
void allocation_failures(Fixture& fixture, JKRExpHeap* heap) {
    const auto before = heap->getTotalFreeSize();
    auto* tiny = JKRExpHeap::create(8192, heap, false);
    require(tiny, "bounded failure heap");
    const auto free = tiny->getTotalFreeSize();
    rejects([&] { OSThreadWrapper thread(1024 * 1024, 1, 13, tiny); }, "stack allocation refusal throws");
    require(tiny->getTotalFreeSize() == free, "stack refusal restores heap");
    rejects([&] { OSThreadWrapper thread(1024, 1, 32, tiny); }, "native worker creation refusal throws");
    require(tiny->getTotalFreeSize() == free, "native worker refusal restores stack and record");
    rejects([&] { OSThreadWrapper thread(1024, 65536, 13, tiny); },
            "message allocation failure after worker creation throws");
    require(tiny->getTotalFreeSize() == free, "message failure cancels suspended worker and restores storage");
    const std::string long_name(65536, 'n');
    rejects(
        [&] { ArchiveHolderArchiveEntry entry(fixture.child.data(), fixture.child.size(), tiny, long_name.c_str()); },
        "archive name allocation failure rolls back mounted metadata");
    require(tiny->getTotalFreeSize() == free && !JKRFileLoader::sVolumeList.getNumLinks(),
            "name failure leaves no mounted archive");
    {
        FileHolder files;
        ArchiveHolder archives;
        std::vector<void*> allocations;
        while (void* p = tiny->alloc(32, 8))
            allocations.push_back(p);
        rejects([&] { files.add("/raw", tiny, nullptr); }, "null file entry placement allocation rejected");
        rejects([&] { archives.createAndAdd(fixture.child.data(), fixture.child.size(), tiny, "/exhausted.arc"); },
                "null archive entry placement allocation rejected");
        rejects(
            [&] {
                ArchiveHolderArchiveEntry entry(fixture.child.data(), fixture.child.size(), tiny, "/exhausted.arc");
            },
            "null archive object placement allocation rejected");
        require(!files.mEntries.size() && !archives.mEntries.size(),
                "allocation refusal never publishes a null holder entry");
        for (void* p : allocations)
            tiny->free(p);
    }
    require(tiny->getTotalFreeSize() == free, "holder allocation failure restores heap");
    tiny->destroy();
    bool record_failure_tested = false;
    for (unsigned capacity = 512; capacity < 8192 && !record_failure_tested; capacity += 64) {
        auto* partial = JKRExpHeap::create(capacity, heap, false);
        if (!partial)
            continue;
        const auto initial = partial->getTotalFreeSize();
        void* stack = partial->alloc(256, 32);
        void* record = stack ? partial->alloc(sizeof(OSThread), 32) : nullptr;
        if (stack && !record) {
            partial->free(stack);
            rejects([&] { OSThreadWrapper thread(256, 1, 13, partial); },
                    "record allocation failure after stack throws");
            require(partial->getTotalFreeSize() == initial, "record failure rolls back the already allocated stack");
            record_failure_tested = true;
        } else {
            if (record)
                partial->free(record);
            if (stack)
                partial->free(stack);
        }
        partial->destroy();
    }
    require(record_failure_tested, "deterministic partial stack-only construction case found");
    {
        FileLoader loader;
        bool mount_failure_tested = false;
        for (unsigned capacity = 768; capacity <= 3072 && !mount_failure_tested; capacity += 128) {
            auto* bounded = JKRExpHeap::create(capacity, heap, false);
            require(bounded, "bounded mount heap");
            const auto initial = bounded->getTotalFreeSize();
            try {
                loader.requestMountArchive("/child.arc", bounded, false);
                (void)loader.receiveArchive("/child.arc");
            } catch (const std::exception&) {
                auto* entry = loader.mFileHolder->findEntry("/child.arc");
                if (entry && (std::strstr(entry->mError, "ArchiveHolder") || std::strstr(entry->mError, "bad_alloc"))) {
                    require(!entry->mContext && !loader.isMountedArchive("/child.arc"),
                            "mount allocation failure publishes no partial data");
                    mount_failure_tested = true;
                }
            }
            loader.removeHolderIfIsEqualHeap(bounded);
            require(bounded->getTotalFreeSize() == initial, "worker allocation failure releases file and metadata");
            bounded->destroy();
        }
        require(mount_failure_tested, "deterministic successful-read then mount-allocation failure exercised");
    }
    require(heap->getTotalFreeSize() == before, "all constructor and worker allocation failures restore root heap");
}
void stationary_metadata(JKRExpHeap* heap) {
    const auto before = heap->getTotalFreeSize();
    auto* scene = JKRExpHeap::create(1024 * 1024, heap, false);
    require(scene, "scene heap for metadata selection");
    auto* previous = scene->becomeCurrentHeap();
    {
        FileLoader loader;
        require(JKRHeap::findFromRoot(loader.mRequestFileInfos) == heap &&
                    JKRHeap::findFromRoot(loader.mFileHolder) == heap &&
                    JKRHeap::findFromRoot(loader.mArchiveHolder) == heap &&
                    JKRHeap::findFromRoot(loader.mLoaderThread->mStack) == heap,
                "loader and worker metadata belong to stationary heap");
        load(loader, "/raw", nullptr);
        require(JKRHeap::findFromRoot(loader.receiveFile("/raw")) == scene,
                "null target heap resolves requesting current heap");
        require(JKRHeap::getCurrentHeap() == scene, "loader construction preserves global current heap");
    }
    previous->becomeCurrentHeap();
    scene->destroy();
    require(heap->getTotalFreeSize() == before, "stationary metadata and scene output both release");
}
void paired_heap_removal(JKRExpHeap* heap) {
    const auto before = heap->getTotalFreeSize();
    {
        FileLoader loader;
        paired_napa = JKRExpHeap::create(1024 * 1024, heap, false);
        paired_gddr = JKRExpHeap::create(1024 * 1024, heap, false);
        require(paired_napa && paired_gddr, "paired scene heaps");
        load(loader, "/raw", paired_napa);
        loader.requestMountArchive("/child.arc", paired_gddr, false);
        loader.receiveAllRequestedFile();
        loader.removeHolderIfIsEqualHeap(paired_napa);
        require(!loader.isLoaded("/raw") && !loader.isLoaded("/child.arc") && !loader.isMountedArchive("/child.arc"),
                "scene pair removal matches both backing and metadata heaps");
        paired_napa->destroy();
        paired_gddr->destroy();
        paired_napa = paired_gddr = nullptr;
    }
    require(heap->getTotalFreeSize() == before, "scene pair teardown restores root heap");
}
Buffer read_file(const char* path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    require(bool(f) && f.tellg() >= 0, "open corpus file");
    Buffer b(static_cast<std::size_t>(f.tellg()));
    f.seekg(0);
    require(bool(f.read(reinterpret_cast<char*>(b.data()), b.size())), "read corpus file");
    return b;
}
void corpus(int argc, char** argv, JKRExpHeap* heap) {
    galaxy::platform::DiscFilesystem fs(galaxy::assets::Bytes(read_file(argv[2])), argv[3]);
    galaxy::platform::start_native_dvd(fs);
    FileRipper::setup(128 * 1024, heap);
    const auto before = heap->getTotalFreeSize();
    {
        FileLoader loader;
        for (int i = 4; i < argc; ++i)
            loader.requestMountArchive(argv[i], heap, false);
        loader.receiveAllRequestedFile();
        for (int i = 4; i < argc; ++i) {
            auto* actual = loader.receiveArchive(argv[i]);
            require(actual, "original startup archive mount");
            auto input = galaxy::assets::Bytes(read_file((std::string(argv[3]) + argv[i]).c_str()));
            auto decoded =
                galaxy::assets::is_yaz0(input) ? galaxy::assets::decompress_yaz0(input, 64 * 1024 * 1024) : input;
            galaxy::assets::RarcArchive expected(decoded);
            require(loader.mFileHolder->findEntry(argv[i])->mContextSize == decoded.size(),
                    "original logical extent recorded");
            unsigned members = 0;
            for (std::size_t n = 0; n < expected.entries().size(); ++n) {
                if (expected.entries()[n].is_directory())
                    continue;
                auto bytes = expected.file(n);
                void* resource = actual->getIdxResource(n);
                require(resource && actual->getResSize(resource) == static_cast<s32>(bytes.size()) &&
                            (!bytes.size() || !std::memcmp(resource, bytes.data(), bytes.size())),
                        "original archive member bytes preserved");
                ++members;
            }
            std::printf("loader corpus %s decoded=%zu members=%u\n", argv[i], decoded.size(), members);
        }
        loader.removeHolderIfIsEqualHeap(heap);
    }
    require(heap->getTotalFreeSize() == before, "original corpus heap restoration");
    FileRipper::shutdown();
    galaxy::platform::stop_native_dvd();
}
} // namespace
int main(int argc, char** argv) {
    alignas(64) static std::array<u8, 96 * 1024 * 1024> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(), arena.size()), "arena");
    stationed_heap = JKRExpHeap::createRoot(arena.size(), false);
    require(stationed_heap, "root heap");
    JKRFileLoader::initializeVolumeList();
    if (argc >= 5 && !std::strcmp(argv[1], "--corpus"))
        corpus(argc, argv, stationed_heap);
    else {
        require(argc == 1, "usage: loader test [--corpus FST FILES /archives...]");
        Fixture fixture;
        galaxy::platform::DiscFilesystem fs(galaxy::assets::Bytes(fixture.fst), fixture.directory.c_str());
        galaxy::platform::start_native_dvd(fs);
        FileRipper::setup(32, stationed_heap);
        basic_and_waiters(stationed_heap);
        ordering_and_capacity(stationed_heap);
        failures_and_borrowing(fixture, stationed_heap);
        receiver_cancellation_and_removal(stationed_heap);
        archives_and_solid(fixture, stationed_heap);
        paired_heap_removal(stationed_heap);
        allocation_failures(fixture, stationed_heap);
        stationary_metadata(stationed_heap);
        FileRipper::shutdown();
        galaxy::platform::stop_native_dvd();
    }
    stationed_heap->destroy();
    std::puts("Native FileLoader contracts passed");
}
