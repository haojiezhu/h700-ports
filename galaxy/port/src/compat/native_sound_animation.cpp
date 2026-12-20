#include "compat/native_sound_animation.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JAudio2/JAUSoundAnimator.hpp>
#include <JSystem/JKernel/JKRDisposer.hpp>
#include <JSystem/JKernel/JKRHeap.hpp>
#include <cmath>
#include <vector>

JAUSoundAnimationControl::~JAUSoundAnimationControl() = default;

namespace galaxy::compat {
namespace {
struct SoundAnimationResource final : JKRDisposer, JAUSoundAnimationControl {
    JAUSoundAnimation animation{};
    std::vector<JAUSoundAnimationSound> sounds;
    explicit SoundAnimationResource(assets::ByteView bytes) {
        HostAllocationScope host;
        bytes.check(0, 8);
        // Offset 4 is the console's 32-bit control-pointer slot, zero in the file.
        if (bytes.size() > native_archive_byte_limit || bytes.be32(4))
            throw assets::AssetError("invalid canonical sound-animation header");
        const auto count = bytes.be16(0);
        bytes.check(8, std::size_t(count) * 32);
        sounds.resize(count);
        for (unsigned i = 0; i < count; ++i) {
            const auto source = bytes.subview(8 + std::size_t(i) * 32, 32);
            auto& sound = sounds[i];
            sound.mSoundID = source.be32(0);
            sound.mNoteOnTime = source.be_float(4);
            sound.mNoteOffTime = source.be_float(8);
            sound.mBasePitch = source.be_float(12);
            sound.mFlags = source.be32(16);
            sound.mBaseVolume = source.u8(20);
            sound.mPitchDelta = static_cast<s8>(source.u8(21));
            sound.mPlayTime = source.u8(22);
            sound.mBasePan = source.u8(23);
            sound.mVolumeDelta = static_cast<s8>(source.u8(24));
            sound.mRepeatInterval = source.u8(25);
            sound._1A = static_cast<s8>(source.u8(26));
            sound._1C = source.be32(28);
            if (!std::isfinite(sound.mNoteOnTime) || !std::isfinite(sound.mNoteOffTime) ||
                !std::isfinite(sound.mBasePitch) ||
                (sound.playsAtIntervals() && !sound.playsOnlyOnce() && !sound.mRepeatInterval))
                throw assets::AssetError("invalid sound-animation event arithmetic");
        }
        animation.mNumSounds = count;
        animation.mControl = this;
    }
    u16 getNumSounds(const JAUSoundAnimation*) override { return animation.mNumSounds; }
    JAUSoundAnimationSound* getSound(const JAUSoundAnimation*, int index) override {
        if (index < 0 || std::size_t(index) >= sounds.size())
            throw assets::AssetError("sound-animation index outside event table");
        return &sounds[std::size_t(index)];
    }
};
}
const JAUSoundAnimation* load_native_sound_animation(assets::ByteView bytes, JKRHeap* heap) {
    if (!heap) throw assets::AssetError("native sound animation requires a live game heap");
    HeapAllocationScope anchor(heap);
    auto* resource = new SoundAnimationResource(bytes);
    return &resource->animation;
}
}
