#include "assets/wsys.hpp"
#include "compat/native_audio_resource.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JAudio2/JASBasicWaveBank.hpp>
#include <JSystem/JAudio2/JASHeapCtrl.hpp>
#include <JSystem/JAudio2/JASSimpleWaveBank.hpp>
#include <JSystem/JAudio2/JASWSParser.hpp>
#include <JSystem/JKernel/JKRSolidHeap.hpp>
#include <memory>

namespace {
JASWaveInfo info(const galaxy::assets::WaveMetadata &v) {
    JASWaveInfo result;
    result.mFormat = v.format;
    result.mBaseKey = v.base_key;
    result.mSampleRate = v.rate;
    result.mAWStartOffs = v.start;
    result.mAWLength = v.length;
    result.mLoopFlags = v.loop ? 255 : 0;
    result.mSampleLoopStart = v.loop_start;
    result.mSampleLoopEnd = v.loop_end;
    result.mSampleCount = v.samples;
    result.mpLastSample = v.last;
    result.mpPenultSample = v.penultimate;
    return result;
}
JKRHeap *target(JKRHeap *heap) {
    if (!heap)
        heap = JASDram;
    if (!heap)
        throw std::logic_error("native WSYS requires an audio heap");
    return heap;
}
JASBasicWaveBank *basic(const galaxy::assets::WsysMetadata &data, JKRHeap *heap) {
    heap = target(heap);
    const auto before = heap->getFreeSize();
    std::unique_ptr<JASBasicWaveBank> bank(new (heap, 0) JASBasicWaveBank());
    if (!bank)
        return nullptr;
    bank->setGroupCount(data.groups.size(), heap);
    for (std::size_t i = 0; i < data.groups.size(); ++i) {
        const auto &source = data.groups[i];
        auto *group = bank->getWaveGroup(i);
        group->setWaveCount(source.waves.size(), heap);
        for (std::size_t j = 0; j < source.waves.size(); ++j)
            bank->setWaveInfo(group, j, source.waves[j].id, info(source.waves[j]));
        group->setFileName(source.filename.c_str());
    }
    bank->setWaveTableSize(data.table_size, heap);
    JASWSParser::sUsedHeapSize += before - heap->getFreeSize();
    return bank.release();
}
JASSimpleWaveBank *simple(const galaxy::assets::WsysMetadata &data, JKRHeap *heap) {
    if (data.groups.size() != 1)
        return nullptr;
    heap = target(heap);
    const auto before = heap->getFreeSize();
    std::unique_ptr<JASSimpleWaveBank> bank(new (heap, 0) JASSimpleWaveBank());
    if (!bank)
        return nullptr;
    bank->setWaveTableSize(data.table_size, heap);
    const auto &source = data.groups[0];
    for (const auto &wave : source.waves)
        bank->setWaveInfo(wave.id, info(wave));
    bank->setFileName(source.filename.c_str());
    JASWSParser::sUsedHeapSize += before - heap->getFreeSize();
    return bank.release();
}
} // namespace
u32 JASWSParser::sUsedHeapSize = 0;
u32 JASWSParser::getGroupCount(const void *source) {
    galaxy::compat::HostAllocationScope host;
    return galaxy::assets::read_wsys(galaxy::compat::audio_resource_view(source)).groups.size();
}
JASWaveBank *JASWSParser::createWaveBank(const void *source, JKRHeap *heap) {
    galaxy::compat::HostAllocationScope host;
    auto data = galaxy::assets::read_wsys(galaxy::compat::audio_resource_view(source));
    return data.groups.size() == 1 ? static_cast<JASWaveBank *>(simple(data, heap))
                                   : static_cast<JASWaveBank *>(basic(data, heap));
}
JASBasicWaveBank *JASWSParser::createBasicWaveBank(const void *source, JKRHeap *heap) {
    galaxy::compat::HostAllocationScope host;
    return basic(galaxy::assets::read_wsys(galaxy::compat::audio_resource_view(source)), heap);
}
JASSimpleWaveBank *JASWSParser::createSimpleWaveBank(const void *source, JKRHeap *heap) {
    galaxy::compat::HostAllocationScope host;
    return simple(galaxy::assets::read_wsys(galaxy::compat::audio_resource_view(source)), heap);
}
