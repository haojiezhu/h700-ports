#include "game/native_file_ripper.hpp"
#include "assets/yaz0.hpp"
#include "assets/yaz0_decode.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include "platform/native_threads.hpp"
#include <Game/System/FileRipper.hpp>
#include <JSystem/JKernel/JKRHeap.hpp>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>

namespace {
using galaxy::assets::AssetError;
using galaxy::assets::ByteView;
using galaxy::platform::CancellationDeferral;
struct State {
    OSMutex mutex{};
    u8* buffer = nullptr;
    JKRHeap* heap = nullptr;
    std::size_t buffer_size = 0;
} state;
void report(const char* what) { std::fprintf(stderr, "Native FileRipper: %s\n", what); }
struct Lock {
    Lock() { OSLockMutex(&state.mutex); }
    ~Lock() {
        CancellationDeferral defer;
        OSUnlockMutex(&state.mutex);
    }
    Lock(const Lock&) = delete;
};
struct File {
    DVDFileInfo info{};
    explicit File(const char* path) {
        if (!path || !DVDOpen(path, &info))
            throw AssetError("cannot open disc file");
    }
    ~File() {
        CancellationDeferral defer;
        DVDClose(&info);
    }
    File(const File&) = delete;
};
class Destination {
  public:
    Destination(u8* provided, std::size_t capacity, std::size_t size, JKRHeap* heap, int alignment)
        : pointer_(provided) {
        if (size > std::size_t(std::numeric_limits<s32>::max()))
            throw AssetError("output exceeds native allocation limit");
        if (provided) {
            if (size > capacity)
                throw AssetError("output exceeds provided destination");
        } else {
            owner_ = heap ? heap : JKRHeap::getCurrentHeap();
            if (!owner_)
                throw AssetError("destination requires a game heap");
            pointer_ =
                static_cast<u8*>(galaxy::compat::try_heap_allocate(std::max<std::size_t>(size, 1), alignment, owner_));
            if (!pointer_)
                throw AssetError("destination allocation failed");
        }
    }
    ~Destination() {
        CancellationDeferral defer;
        if (owner_)
            JKRHeap::free(pointer_, owner_);
    }
    Destination(const Destination&) = delete;
    u8* get() const { return pointer_; }
    void* release() {
        owner_ = nullptr;
        return pointer_;
    }

  private:
    u8* pointer_;
    JKRHeap* owner_ = nullptr;
};
class Stream {
  public:
    // Input ends at DVDFileInfo.length, not at the 32-byte aligned transfer size.
    explicit Stream(DVDFileInfo& file) : file_(file) {
        if (file.length > u32(std::numeric_limits<s32>::max()))
            throw AssetError("input exceeds native DVD offset limit");
        if (file.length)
            refill();
    }
    ByteView prefix() const { return ByteView(state.buffer, available_); }
    void skip_header() {
        if (available_ < 16)
            throw AssetError("truncated Yaz0 header");
        consumed_ = 16;
    }
    u8 next() {
        if (consumed_ == available_)
            refill();
        return state.buffer[consumed_++];
    }
    void copy(u8* destination) {
        std::size_t written = 0;
        while (written < file_.length) {
            galaxy::platform::thread_checkpoint();
            if (consumed_ == available_)
                refill();
            const auto count = available_ - consumed_;
            std::memcpy(destination + written, state.buffer + consumed_, count);
            consumed_ += count;
            written += count;
        }
    }

  private:
    void refill() {
        if (next_offset_ >= file_.length)
            throw AssetError("truncated Yaz0 payload");
        galaxy::platform::thread_checkpoint();
        const auto count = std::min<std::size_t>(state.buffer_size, file_.length - next_offset_);
        const auto result =
            DVDReadPrio(&file_, state.buffer, static_cast<s32>(count), static_cast<s32>(next_offset_), 2);
        if (result != static_cast<s32>(count))
            throw AssetError("disc read failed");
        next_offset_ += count;
        consumed_ = 0;
        available_ = count;
    }
    DVDFileInfo& file_;
    std::size_t next_offset_ = 0, consumed_ = 0, available_ = 0;
};
int compression(ByteView source) { return source.size() >= 4 ? FileRipper::checkCompressed(source.data()) : 0; }
void* load(const char* path, u8* destination, std::size_t capacity, bool decompress, JKRHeap* heap,
           FileRipper::AllocDirection direction, u32* output_size) {
    if (!state.buffer)
        throw AssetError("FileRipper has not been set up");
    Lock lock;
    File file(path);
    Stream input(file.info);
    const auto kind = decompress ? compression(input.prefix()) : 0;
    if (kind == 1)
        throw AssetError("Yay0 decompression is unsupported");
    // Raw output is rounded up to 32 bytes with a zeroed tail, as JKR allocates it.
    const auto size = kind == 2 ? galaxy::assets::yaz0_decoded_size(input.prefix())
                                : (std::size_t(file.info.length) + 31) & ~std::size_t(31);
    Destination output(destination, capacity, size, heap, direction == FileRipper::UNK_0 ? 64 : -64);
    if (kind == 2) {
        input.skip_header();
        galaxy::assets::detail::decode_yaz0_payload([&] { return input.next(); }, output.get(), size,
                                                    [] { galaxy::platform::thread_checkpoint(); });
    } else {
        input.copy(output.get());
        if (size > file.info.length)
            std::memset(output.get() + file.info.length, 0, size - file.info.length);
    }
    galaxy::platform::thread_checkpoint();
    if (output_size) *output_size = kind == 2 ? static_cast<u32>(size) : file.info.length;
    return output.release();
}
} // namespace

void FileRipper::setup(u32 size, JKRHeap* heap) {
    if (state.buffer || size < 32 || size % 32 || size > u32(std::numeric_limits<s32>::max()))
        throw AssetError("FileRipper setup requires a fresh buffer of 32-byte units");
    auto* owner = heap ? heap : JKRHeap::getCurrentHeap();
    if (!owner)
        throw AssetError("FileRipper setup requires a game heap");
    auto* buffer = static_cast<u8*>(galaxy::compat::try_heap_allocate(size, 64, owner));
    if (!buffer)
        throw AssetError("FileRipper buffer allocation failed");
    OSInitMutex(&state.mutex);
    state.buffer = buffer;
    state.heap = owner;
    state.buffer_size = size;
}
void FileRipper::shutdown() {
    if (!state.buffer)
        return;
    CancellationDeferral defer;
    OSDestroyMutex(&state.mutex);
    JKRHeap::free(state.buffer, state.heap);
    state.buffer = nullptr;
    state.heap = nullptr;
    state.buffer_size = 0;
}
s32 FileRipper::checkCompressed(const u8* data) {
    if (data[0] == 'Y' && data[1] == 'a' && data[3] == '0') {
        if (data[2] == 'y')
            return 1;
        if (data[2] == 'z')
            return 2;
    }
    return 0;
}
void* FileRipper::loadToMainRAM(const char* path, u8* destination, bool decompress, JKRHeap* heap,
                                AllocDirection direction) {
    return loadToMainRAM(path, destination, decompress, heap, direction, nullptr);
}
void* FileRipper::loadToMainRAM(const char* path, u8* destination, bool decompress, JKRHeap* heap,
                                AllocDirection direction, u32* output_size) {
    if (output_size) *output_size = 0;
    const auto capacity = destination ? galaxy::compat::resolve_native_resource_size(destination) : 0;
    if (destination && !capacity) {
        report("unknown provided destination capacity");
        return nullptr;
    }
    return loadToMainRAM(path, destination, capacity, decompress, heap, direction, output_size);
}
void* FileRipper::loadToMainRAM(const char* path, u8* destination, std::size_t capacity, bool decompress, JKRHeap* heap,
                                AllocDirection direction) {
    return loadToMainRAM(path, destination, capacity, decompress, heap, direction, nullptr);
}
void* FileRipper::loadToMainRAM(const char* path, u8* destination, std::size_t capacity, bool decompress, JKRHeap* heap,
                                AllocDirection direction, u32* output_size) {
    if (output_size) *output_size = 0;
    try {
        return load(path, destination, capacity, decompress, heap, direction, output_size);
    } catch (const AssetError& error) {
        report(error.what());
        galaxy::platform::thread_checkpoint();
        return nullptr;
    }
}
namespace galaxy::platform {
void* decompress_archive_member(const void* source, std::size_t size, JKRHeap* heap, int alignment) {
    return decompress_archive_member(source, size, heap, alignment, nullptr);
}
void* decompress_archive_member(const void* source, std::size_t size, JKRHeap* heap, int alignment, std::uint32_t* extent) {
    if (extent) *extent = 0;
    try {
        const ByteView input(source, size);
        const auto kind = compression(input);
        if (kind == 1)
            throw AssetError("Yay0 archive member is unsupported");
        const auto output_size = kind == 2 ? assets::yaz0_decoded_size(input) : size;
        Destination output(nullptr, 0, output_size, heap, alignment);
        if (kind == 2) {
            std::size_t at = 16;
            assets::detail::decode_yaz0_payload([&] { return input.u8(at++); }, output.get(), output_size,
                                                [] { thread_checkpoint(); });
        } else if (size)
            std::memcpy(output.get(), source, size);
        thread_checkpoint();
        if (extent) *extent = static_cast<std::uint32_t>(output_size);
        return output.release();
    } catch (const AssetError& error) {
        report(error.what());
        galaxy::platform::thread_checkpoint();
        return nullptr;
    }
}
} // namespace galaxy::platform
