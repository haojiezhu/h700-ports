#include "compat/native_heap.hpp"
#include <JSystem/JAudio2/JASAramStream.hpp>
#include <JSystem/JAudio2/JASResArcLoader.hpp>
#include <JSystem/JAudio2/JASWaveArcLoader.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <array>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>

namespace {
void require(bool value, const char* reason) {
    if (!value) { std::fprintf(stderr, "audio task payload check failed: %s\n", reason); std::abort(); }
}
using CommandPool = JASMemChunkPool<1024, JASThreadingModel::ObjectLevelLockable>;

template <class Payload>
Payload* copy_payload(CommandPool& pool, const Payload& producer, std::size_t bytes) {
    static_assert(std::is_trivially_copyable_v<Payload>);
    void* storage = pool.alloc(sizeof(Payload));
    require(storage, "native payload allocation");
    auto* consumer = ::new (storage) Payload{};
    std::memcpy(consumer, &producer, bytes);
    return consumer;
}

void stream_payload(CommandPool& pool) {
    alignas(JASAramStream) unsigned char identity;
    JASAramStream::TaskData producer{reinterpret_cast<JASAramStream*>(&identity), 0x8ac73159u, -47};
    auto* truncated = copy_payload(pool, producer, 0xc);
    require(truncated->_8 != producer._8, "console stream byte count omits native consumer argument");
    pool.free(truncated);
    auto* consumer = copy_payload(pool, producer, sizeof(producer));
    require(consumer->stream == producer.stream && consumer->_4 == producer._4 && consumer->_8 == producer._8,
            "stream pointer, remaining-load count and preparation count survive native copy");
    --consumer->_4;
    consumer->_8 = 19;
    auto* requeued = copy_payload(pool, *consumer, sizeof(*consumer));
    pool.free(consumer);
    require(requeued->stream == producer.stream && requeued->_4 == producer._4 - 1 && requeued->_8 == 19,
            "recursive task resubmission preserves updated native payload");
    pool.free(requeued);
}

void wave_payload(CommandPool& pool) {
    alignas(JASWaveArc) unsigned char identity;
    JASWaveArc::loadToAramCallbackParams producer{reinterpret_cast<JASWaveArc*>(&identity), -71, 0x93456780u, 0xa61c29e3u};
    auto* truncated = copy_payload(pool, producer, 0x10);
    require(truncated->_C != producer._C, "console wave byte count omits native load generation");
    pool.free(truncated);
    auto* consumer = copy_payload(pool, producer, sizeof(producer));
    require(consumer->mWavArc == producer.mWavArc && consumer->mEntryNum == producer.mEntryNum &&
            consumer->mBase == producer.mBase && consumer->_C == producer._C,
            "wave callback retains object identity, archive index, ARAM address and load generation");
    pool.free(consumer);
}

void queue_storage(JKRExpHeap* root) {
    std::array<unsigned char, 128> identities{};
    OSMessage* messages = new (root, 0) OSMessage[identities.size()];
    require(messages && JKRHeap::getSize(messages, root) >= static_cast<s32>(sizeof(OSMessage) * identities.size()),
            "queue storage reserves every native pointer slot");
    for (std::size_t i = 0; i < identities.size(); ++i) messages[i] = &identities[i];
    for (std::size_t i = 0; i < identities.size(); ++i) require(messages[i] == &identities[i], "queue retains complete native pointer values");
    JKRHeap::free(messages, root);
    const std::size_t oversized_count = static_cast<std::size_t>(INT_MAX) / sizeof(OSMessage) + 1;
    require(!(new (root, 0) OSMessage[oversized_count]), "oversized queue allocation cannot truncate to a small u32 allocation");
}
}

int main() {
    static_assert(sizeof(void*) == 8);
    static_assert(std::is_trivially_copyable_v<JASResArcLoader::TLoadResInfo>);
    static_assert(std::is_same_v<decltype(JASResArcLoader::TLoadResInfo::mCallbackArg), uintptr_t>);
    static_assert(std::is_same_v<JASResArcLoader::LoadCallback, void (*)(u32, uintptr_t)>);
    void* storage = nullptr;
    require(posix_memalign(&storage, 64, 65536) == 0, "arena storage");
    require(galaxy::compat::configure_heap_arena(storage, 65536), "arena configuration");
    auto* root = JKRExpHeap::createRoot(1, false);
    require(root, "native root");
    JASKernel::sSystemHeap = root;
    const auto initial = root->getTotalFreeSize();
    {
        CommandPool pool;
        stream_payload(pool);
        wave_payload(pool);
    }
    queue_storage(root);
    require(root->getTotalFreeSize() == initial && root->check(), "task layout fixtures return all native backing storage");
    JASKernel::sSystemHeap = nullptr;
    root->destroy();
    std::free(storage);
    std::puts("native audio producer/copy/consumer layouts and queue pointer storage passed; no scheduler execution");
}
