#include <JSystem/JAudio2/JAUAudioArcInterpreter.hpp>
#include "assets/byte_view.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_audio_resource.hpp"
#include <exception>

namespace galaxy::compat {
namespace { thread_local const AudioResourceScope* audio_scope = nullptr; }
AudioResourceScope::AudioResourceScope(assets::ByteView bytes)
    : bytes_(bytes), previous_(audio_scope) {
    if (!bytes.data() || bytes.size() > native_archive_byte_limit)
        throw assets::AssetError("invalid audio resource source span");
    audio_scope = this;
}
AudioResourceScope::~AudioResourceScope() {
    if (audio_scope != this) std::terminate();
    audio_scope = previous_;
}
assets::ByteView audio_resource_view(const void* data) {
    const auto pointer = reinterpret_cast<std::uintptr_t>(data);
    for (auto* scope = audio_scope; scope; scope = scope->previous_) {
        const auto base = reinterpret_cast<std::uintptr_t>(scope->bytes_.data());
        if (pointer >= base && pointer - base < scope->bytes_.size())
            return scope->bytes_.subview(pointer - base, scope->bytes_.size() - (pointer - base));
    }
    const auto size = resolve_native_resource_size(data);
    if (!size) throw assets::AssetError("audio payload requires a live bounded resource");
    return assets::ByteView(data, size);
}
}
bool JAUAudioArcInterpreter::parse(const void* data, std::size_t size) {
    mBase = static_cast<const u8*>(data);
    mReadPtr = mBase;
    mNativeSize = size;
    mNativeEnded = false;
    if (!data || size < 8 || size > galaxy::compat::native_archive_byte_limit) return false;
    try {
        galaxy::compat::AudioResourceScope source(galaxy::assets::ByteView(data, size));
        if (readU32_() != 0x41415f3c) return false;
        while (readCommand_()) {}
        return mNativeEnded;
    } catch (const galaxy::assets::AssetError&) {
        return false;
    }
}
u8 JAUAudioArcInterpreter::readU8_() {
    const auto value = galaxy::assets::ByteView(mBase, mNativeSize).u8(mReadPtr - mBase);
    ++mReadPtr;
    return value;
}
u32 JAUAudioArcInterpreter::readU32_() {
    const auto value = galaxy::assets::ByteView(mBase, mNativeSize).be32(mReadPtr - mBase);
    mReadPtr += 4;
    return value;
}
const void* JAUAudioArcInterpreter::getContent_(u32 offset, u32 length) const {
    return galaxy::assets::ByteView(mBase, mNativeSize).subview(offset, length).data();
}
