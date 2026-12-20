#include "assets/ibnk.hpp"
#include "compat/native_audio_resource.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JAudio2/JASBNKParser.hpp>
#include <JSystem/JAudio2/JASBasicBank.hpp>
#include <JSystem/JAudio2/JASDrumSet.hpp>
#include <JSystem/JAudio2/JASHeapCtrl.hpp>
#include <JSystem/JAudio2/JASInstRand.hpp>
#include <JSystem/JAudio2/JASInstSense.hpp>
#include <JSystem/JKernel/JKRSolidHeap.hpp>
#include <new>
#include <utility>

namespace {
template <class T, class... Args> T *object(JKRHeap *heap, Args &&...args) {
    auto *p = new (heap, 0) T(std::forward<Args>(args)...);
    if (!p)
        throw std::bad_alloc();
    return p;
}
template <class T> T *array(JKRHeap *heap, std::size_t count) {
    if (!count)
        return nullptr;
    auto *p = new (heap, 0) T[count];
    if (!p)
        throw std::bad_alloc();
    return p;
}
const JASOscillator::Point *envelope(JKRHeap *heap,
                                     const std::vector<galaxy::assets::EnvelopePoint> &source) {
    auto *points = array<JASOscillator::Point>(heap, source.size());
    for (std::size_t i = 0; i < source.size(); ++i)
        points[i] = {source[i].command, source[i].time, source[i].value};
    return points;
}
JASPtrListAdaptor<JASInstEffect> *effect(JKRHeap *heap, const galaxy::assets::BankEffect &v) {
    JASInstEffect *base;
    if (v.random) {
        auto *p = object<JASInstRand>(heap);
        p->mType = v.target;
        p->setBase(v.first);
        p->setRange(v.second);
        base = p;
    } else {
        auto *p = object<JASInstSense>(heap);
        p->mType = v.target;
        p->setParams(v.sense, v.pivot, v.first, v.second);
        base = p;
    }
    return object<JASPtrListAdaptor<JASInstEffect>>(heap, base);
}
JASBasicBank *construct(const galaxy::assets::InstrumentBankMetadata &source, JKRHeap *heap) {
    if (!heap)
        heap = JASDram;
    if (!heap)
        throw std::logic_error("native IBNK requires an audio heap");
    const auto before = heap->getFreeSize();
    auto *bank = object<JASBasicBank>(heap);
    auto *oscillators = array<JASOscillator::Data>(heap, source.oscillators.size());
    for (std::size_t i = 0; i < source.oscillators.size(); ++i) {
        const auto &v = source.oscillators[i];
        oscillators[i] = {v.target, v.rate,  envelope(heap, v.attack), envelope(heap, v.release),
                          v.scale,  v.vertex};
    }
    for (std::size_t i = 0; i < source.programs.size(); ++i) {
        if (!source.programs[i])
            continue;
        const auto &v = *source.programs[i];
        if (!v.percussion) {
            auto *inst = object<JASBasicInst>(heap);
            inst->setVolume(v.volume);
            inst->setPitch(v.pitch);
            for (std::size_t j = 0; j < v.oscillators.size(); ++j)
                inst->setOsc(j, &oscillators[v.oscillators[j]]);
            for (const auto &e : v.effects)
                inst->appendEffect(effect(heap, e));
            inst->setKeyRegionCount(v.keys.size(), heap);
            if (!v.keys.empty() && !inst->mKeymap)
                throw std::bad_alloc();
            for (std::size_t j = 0; j < v.keys.size(); ++j) {
                const auto &key = v.keys[j];
                auto *map = inst->getKeyRegion(j);
                map->setHighKey(key.high);
                map->setVeloRegionCount(key.velocities.size(), heap);
                if (!key.velocities.empty() && !map->mVelomap)
                    throw std::bad_alloc();
                for (std::size_t k = 0; k < key.velocities.size(); ++k) {
                    const auto &vel = key.velocities[k];
                    *map->getVeloRegion(k) = {vel.high, vel.wave, vel.volume, vel.pitch};
                }
            }
            bank->setInst(i, inst);
        } else {
            auto *inst = object<JASDrumSet>(heap);
            for (std::size_t j = 0; j < v.drums.size(); ++j) {
                if (!v.drums[j])
                    continue;
                const auto &d = *v.drums[j];
                auto *drum = object<JASDrumSet::TPerc>(heap);
                drum->setVolume(d.volume);
                drum->setPitch(d.pitch);
                drum->setPan(d.pan);
                drum->setRelease(d.release);
                for (const auto &e : d.effects)
                    drum->appendEffect(effect(heap, e));
                drum->setVeloRegionCount(d.velocities.size(), heap);
                if (!d.velocities.empty() && !drum->mVelomap)
                    throw std::bad_alloc();
                for (std::size_t k = 0; k < d.velocities.size(); ++k) {
                    const auto &vel = d.velocities[k];
                    *drum->getVeloRegion(k) = {vel.high, vel.wave, vel.volume, vel.pitch};
                }
                inst->setPerc(j, drum);
            }
            bank->setInst(i, inst);
        }
    }
    JASBNKParser::sUsedHeapSize += before - heap->getFreeSize();
    return bank;
}
} // namespace
JASInstParam::JASInstParam() { init(); }
u32 JASBNKParser::sUsedHeapSize = 0;
u32 JASBNKParser::getBankNumber(const void *data) {
    auto bytes = galaxy::compat::audio_resource_view(data);
    bytes.check(0, 16);
    if (bytes.be32(0) != 0x49424e4b)
        throw galaxy::assets::AssetError("invalid IBNK bank-number source");
    return bytes.be32(8);
}
JASBasicBank *JASBNKParser::createBasicBank(const void *data, JKRHeap *heap) {
    galaxy::compat::HostAllocationScope host;
    return construct(galaxy::assets::read_ibnk(galaxy::compat::audio_resource_view(data)), heap);
}
JASBank *JASBNKParser::createBank(const void *data, JKRHeap *heap) { return createBasicBank(data, heap); }
JASBasicBank *JASBNKParser::Ver1::createBasicBank(const void *data, JKRHeap *heap) {
    return JASBNKParser::createBasicBank(data, heap);
}
JASBasicBank *JASBNKParser::Ver0::createBasicBank(const void *, JKRHeap *) {
    throw galaxy::assets::AssetError("native IBNK v0 is not implemented");
}
