#pragma once
#include <cstddef>
#include <memory>
struct ResTIMG;
namespace galaxy::compat {
struct NativeTextureStorage;
std::shared_ptr<NativeTextureStorage> create_native_texture_storage(std::size_t image_bytes, const void* owner);
ResTIMG* native_texture_header(const std::shared_ptr<NativeTextureStorage>&) noexcept;
}
