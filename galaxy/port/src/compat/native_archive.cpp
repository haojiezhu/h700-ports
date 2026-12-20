#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include <JSystem/JKernel/JKRMemArchive.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>

namespace {
using galaxy::assets::AssetError;
using galaxy::assets::ByteView;
using galaxy::assets::RarcView;
using galaxy::compat::native_archive_byte_limit;
struct Lock {
    OSMutex* mutex;
    explicit Lock(OSMutex* value) : mutex(value) { OSLockMutex(mutex); }
    ~Lock() { OSUnlockMutex(mutex); }
};
struct State {
    JKRArchive::RarcHeader header{};
    JKRArchive::RarcInfoBlock info{};
    const u8* source = nullptr;
    u32 source_size = 0;
    JKRHeap* source_heap = nullptr;
    u32 owned_size = 0;
    std::size_t metadata_bytes = sizeof(State);
    OSMutex mutex{};
};
State* state(const JKRMemArchive& archive) { return static_cast<State*>(archive.mNativeState); }
void report(const char* message) { std::fprintf(stderr, "Native RARC: %s\n", message); }
u32 exact_allocation_size(void* data, JKRHeap** owner = nullptr) {
    auto* heap = JKRHeap::findFromRoot(data);
    if (!heap || heap->getHeapType() != 0x45585048) return 0;
    heap->lock();
    u32 size = 0;
    for (auto* block = static_cast<JKRExpHeap*>(heap)->mHeadUsedList; block; block = block->mNext) {
        if (block->getContent() == data) { size = block->mSize; break; }
    }
    heap->unlock();
    if (size && owner) *owner = heap;
    return size;
}
bool known_resource_size(void* data, u32* size) {
    if (!data) return false;
    Lock lock(&JKRFileLoader::sVolumeListMutex);
    for (auto* link = JKRFileLoader::sVolumeList.mHead; link; link = link->mNext) {
        auto* archive = static_cast<JKRArchive*>(link->mData);
        if (archive->mLoaderType != RARC_MAGIC || archive->mMountMode != JKRArchive::MOUNT_MODE_MEM) continue;
        auto* mem = static_cast<JKRMemArchive*>(archive);
        auto* s = state(*mem);
        if (!s) continue;
        Lock cache(&s->mutex);
        for (u32 i = 0; i < archive->mInfoBlock->mNrFiles; ++i)
            if (archive->mFiles[i].mFileData == data) { *size = archive->mFiles[i].mDataSize; return true; }
    }
    return false;
}
u32 known_source_size(void* data) {
    u32 size = 0;
    if (known_resource_size(data, &size)) return size;
    return data ? exact_allocation_size(data) : 0;
}
bool duplicate_source(const void* source) {
    for (auto* link = JKRFileLoader::sVolumeList.mHead; link; link = link->mNext) {
        auto* archive = static_cast<JKRArchive*>(link->mData);
        if (archive->mLoaderType == RARC_MAGIC && archive->mMemoryIdentity == source) return true;
    }
    return false;
}
void release(JKRMemArchive& archive) {
    auto* s = state(archive);
    if (!s) return;
    if (archive.mFiles) for (u32 i = 0; i < s->info.mNrFiles; ++i)
        JKRHeap::free(archive.mFiles[i].mFileData, archive.mHeap);
    JKRHeap::free(archive.mFiles, archive.mHeap);
    JKRHeap::free(archive.mDirs, archive.mHeap);
    JKRHeap::free(archive.mStringTable, archive.mHeap);
    if (s->source_heap) JKRHeap::free(const_cast<u8*>(s->source), s->source_heap);
    OSDestroyMutex(&s->mutex);
    s->~State();
    JKRHeap::free(s, archive.mHeap);
    archive.mNativeState = nullptr;
    archive.mHeader = nullptr; archive.mInfoBlock = nullptr;
    archive.mFiles = nullptr; archive.mDirs = nullptr;
    archive.mStringTable = nullptr; archive.mFileDataStart = nullptr;
    archive.mLoaderName = nullptr; archive.mMemoryIdentity = nullptr;
}
void* allocate(JKRMemArchive& archive, std::size_t size, int alignment) {
    if (size > std::numeric_limits<u32>::max()) throw AssetError("metadata allocation overflow");
    void* result = JKRHeap::alloc(static_cast<u32>(std::max<std::size_t>(size, 1)), alignment, archive.mHeap);
    if (!result) throw std::bad_alloc();
    return result;
}
void attach(JKRMemArchive& archive) {
    archive.mLoaderType = RARC_MAGIC;
    archive.mLoaderName = archive.mStringTable + archive.mDirs[0].mNameOffset;
    archive.prependVolumeList(&archive.mLoaderLink);
    archive.mIsMounted = true;
    if (!JKRFileLoader::sCurrentVolume) {
        JKRFileLoader::sCurrentVolume = &archive;
        JKRArchive::sCurrentDirID = 0;
    }
}
ByteView original_file(const JKRMemArchive& archive, const JKRArchive::SDIFileEntry* file) {
    const auto* s = state(archive);
    return ByteView(s->source, s->source_size).subview(
        galaxy::assets::checked_add(s->header.mHeaderSize + s->header.mFileDataOffset, file->mDataOffset), file->mDataSize);
}
bool valid_file(const JKRMemArchive& archive, const JKRArchive::SDIFileEntry* file) {
    if (!state(archive) || !file) return false;
    const auto address = reinterpret_cast<std::uintptr_t>(file);
    const auto start = reinterpret_cast<std::uintptr_t>(archive.mFiles);
    const auto length = std::size_t(archive.mInfoBlock->mNrFiles) * sizeof(*file);
    return address >= start && address - start < length && (address - start) % sizeof(*file) == 0 &&
           (file->mFlag & JKRArchive::FILE_FLAG_FILE);
}
}

JKRMemArchive::JKRMemArchive() : mHeader(nullptr), mFileDataStart(nullptr), _6C(false), mNativeState(nullptr) {}
JKRMemArchive::JKRMemArchive(s32 entry, EMountDirection direction)
    : JKRArchive(entry, MOUNT_MODE_MEM), mHeader(nullptr), mFileDataStart(nullptr), _6C(false), mNativeState(nullptr) {
    if (open(entry, direction)) attach(*this);
}
JKRMemArchive::~JKRMemArchive() {
    if (mIsMounted) removeVolumeList(&mLoaderLink);
    mIsMounted = false;
    release(*this);
}
void JKRMemArchive::fixedInit(s32 entry) {
    if (mNativeState) return;
    mIsMounted = false; mMountMode = MOUNT_MODE_MEM; _34 = 1; _58 = 2;
    mEntryNum = entry;
}
bool JKRMemArchive::mountFixed(void* data, JKRMemBreakFlag ownership) {
    const auto size = known_source_size(data);
    if (!size) { report("memory mount requires an explicit span or exact live allocation/resource"); return false; }
    return mountFixed(data, size, ownership);
}
bool JKRMemArchive::mountFixed(void* data, u32 size, JKRMemBreakFlag ownership) {
    Lock lock(&sVolumeListMutex);
    if (mNativeState || mIsMounted || !data || duplicate_source(data)) return false;
    fixedInit(-1);
    if (!open(data, size, ownership)) return false;
    mMemoryIdentity = data;
    attach(*this);
    return true;
}
// BREAK_0 borrows data until unmount. BREAK_1 takes over an exact JKRExpHeap allocation and frees it at unmount.
bool JKRMemArchive::open(void* data, u32 size, JKRMemBreakFlag ownership) {
    galaxy::compat::HostAllocationScope parser_storage;
    if (mNativeState || !mHeap || !data || size < 64 || size > native_archive_byte_limit ||
        (ownership != JKR_MEM_BREAK_FLAG_0 && ownership != JKR_MEM_BREAK_FLAG_1)) return false;
    JKRHeap* source_heap = nullptr;
    u32 owned_size = 0;
    if (ownership == JKR_MEM_BREAK_FLAG_1) {
        u32 resource_size = 0;
        if (known_resource_size(data, &resource_size)) { report("cannot take ownership of another archive resource"); return false; }
        owned_size = exact_allocation_size(data, &source_heap);
        if (owned_size < size) { report("owned mount requires an exact live game allocation"); return false; }
    }
    try {
        const ByteView bytes(data, size);
        const RarcView decoded(bytes);
        auto* s = new (mHeap, 0) State;
        if (!s) return false;
        mNativeState = s;
        OSInitMutex(&s->mutex);
        s->source = static_cast<const u8*>(data);
        s->source_size = bytes.be32(4);
        s->header = {bytes.be32(0), bytes.be32(4), bytes.be32(8), bytes.be32(12), bytes.be32(16),
                     bytes.be32(20), bytes.be32(24), bytes.be32(28)};
        const auto info = bytes.subview(s->header.mHeaderSize, 32);
        s->info = {info.be32(0), info.be32(4), info.be32(8), info.be32(12), info.be32(16), info.be32(20),
                   info.be16(24), info.be16(26), info.be32(28)};
        mHeader = &s->header; mInfoBlock = &s->info;
        mDirs = static_cast<SDIDirEntry*>(allocate(*this, decoded.directories().size() * sizeof(SDIDirEntry), alignof(SDIDirEntry)));
        mFiles = static_cast<SDIFileEntry*>(allocate(*this, decoded.entries().size() * sizeof(SDIFileEntry), alignof(SDIFileEntry)));
        for (std::size_t i = 0; i < decoded.entries().size(); ++i) new (mFiles + i) SDIFileEntry{};
        mStringTable = static_cast<char*>(allocate(*this, s->info.mStringTableSize, 1));
        const auto strings = bytes.subview(s->header.mHeaderSize + s->info.mStringTableOffset, s->info.mStringTableSize);
        std::memcpy(mStringTable, strings.data(), strings.size());
        for (std::size_t i = 0; i < decoded.directories().size(); ++i) {
            const auto& d = decoded.directories()[i];
            const auto at = s->header.mHeaderSize + s->info.mDirOffset + i * 16;
            new (mDirs + i) SDIDirEntry{d.type, d.name_offset, bytes.be16(at + 8), d.entry_count, d.first_entry};
        }
        for (std::size_t i = 0; i < decoded.entries().size(); ++i) {
            const auto& e = decoded.entries()[i];
            auto& f = mFiles[i];
            f.mFileID = e.id; f.mHash = e.hash; f.mFlag = e.flags; f.mNameOffset = e.name_offset;
            f.mDataOffset = e.offset_or_directory; f.mDataSize = e.size;
        }
        s->metadata_bytes += decoded.directories().size() * sizeof(SDIDirEntry) +
                             decoded.entries().size() * sizeof(SDIFileEntry) + strings.size();
        s->source_heap = source_heap; s->owned_size = owned_size;
        mMountMode = MOUNT_MODE_MEM; _6C = ownership == JKR_MEM_BREAK_FLAG_1; _5C = 0;
        // The source is read-only even though the original public field has a mutable type.
        mFileDataStart = const_cast<u8*>(s->source + s->header.mHeaderSize + s->header.mFileDataOffset);
        return true;
    } catch (const std::exception& error) {
        report(error.what()); release(*this); mMountMode = MOUNT_MODE_0; return false;
    }
}
bool JKRMemArchive::open(s32 entry, EMountDirection direction) {
    galaxy::compat::HostAllocationScope parser_storage;
    mMountDir = direction;
    if (mNativeState || !mHeap || entry < 0) return false;
    DVDFileInfo file{};
    if (!DVDFastOpen(entry, &file)) { mMountMode = MOUNT_MODE_0; return false; }
    void* data = nullptr;
    try {
        const u32 size = file.length;
        if (size < 16 || size > native_archive_byte_limit) throw AssetError("disc archive exceeds bounded input contract");
        data = allocate(*this, size, direction == MOUNT_DIRECTION_1 ? 32 : -32);
        if (DVDReadPrio(&file, data, size, 0, 2) != static_cast<s32>(size)) throw AssetError("disc archive read failed");
        DVDClose(&file);
        ByteView bytes(data, size);
        if (bytes.be32(0) == 0x59617930) throw AssetError("Yay0 archives are unsupported");
        u32 output_size = size;
        if (galaxy::assets::is_yaz0(bytes)) {
            const auto decoded = galaxy::assets::decompress_yaz0(bytes, native_archive_byte_limit);
            void* expanded = allocate(*this, decoded.size(), direction == MOUNT_DIRECTION_1 ? 32 : -32);
            if (decoded.size()) std::memcpy(expanded, decoded.data(), decoded.size());
            JKRHeap::free(data, mHeap); data = expanded; output_size = static_cast<u32>(decoded.size());
        }
        if (!open(data, output_size, JKR_MEM_BREAK_FLAG_1)) throw AssetError("disc RARC validation failed");
        return true;
    } catch (const std::exception& error) {
        report(error.what()); DVDClose(&file); JKRHeap::free(data, mHeap); mMountMode = MOUNT_MODE_0; return false;
    }
}
// Members are copied as stored; a compressed member stays compressed.
void* JKRMemArchive::fetchResource(SDIFileEntry* file, u32* size) {
    if (size) *size = 0;
    if (!valid_file(*this, file)) return nullptr;
    auto* s = state(*this); Lock lock(&s->mutex);
    try {
        if (!file->mFileData) {
            const auto source = original_file(*this, file);
            file->mFileData = allocate(*this, source.size(), 32);
            std::memcpy(file->mFileData, source.data(), source.size());
        }
        if (size) *size = file->mDataSize;
        return file->mFileData;
    } catch (const std::exception& error) { report(error.what()); return nullptr; }
}
void* JKRMemArchive::fetchResource(void* destination, u32 capacity, SDIFileEntry* file, u32* size) {
    if (size) *size = 0;
    if (!valid_file(*this, file) || (!destination && capacity)) return nullptr;
    auto* s = state(*this); Lock lock(&s->mutex);
    const auto source = original_file(*this, file);
    const int compression = !(file->mFlag & FILE_FLAG_COMPRESSED) ? 0 : (file->mFlag & FILE_FLAG_IS_YAZ0) ? 2 : 1;
    const s32 copied = fetchResource_subroutine(const_cast<u8*>(source.data()), source.size(), static_cast<u8*>(destination), capacity, compression);
    if (copied < 0) return nullptr;
    if (size) *size = copied;
    return destination;
}
s32 JKRMemArchive::fetchResource_subroutine(u8* source, u32 source_size, u8* destination, u32 capacity, int compression) {
    galaxy::compat::HostAllocationScope parser_storage;
    if ((!source && source_size) || (!destination && capacity) || source_size > native_archive_byte_limit) return -1;
    try {
        ByteView bytes(source, source_size);
        if (compression == 0) {
            const auto count = std::min(source_size, capacity);
            if (count) std::memmove(destination, source, count);
            return count;
        }
        if (compression != 2) throw AssetError("unsupported compression (only uncompressed and Yaz0 are implemented)");
        const auto decoded = galaxy::assets::decompress_yaz0(bytes, native_archive_byte_limit);
        const auto count = std::min<std::size_t>(decoded.size(), capacity);
        if (count) std::memcpy(destination, decoded.data(), count);
        return static_cast<s32>(count);
    } catch (const std::exception& error) { report(error.what()); return -1; }
}
void JKRMemArchive::removeResourceAll() {
    auto* s = state(*this); if (!s) return;
    Lock lock(&s->mutex);
    for (u32 i = 0; i < mInfoBlock->mNrFiles; ++i) {
        JKRHeap::free(mFiles[i].mFileData, mHeap); mFiles[i].mFileData = nullptr;
    }
}
bool JKRMemArchive::removeResource(void* resource) {
    auto* s = state(*this); if (!s || !resource) return false;
    Lock lock(&s->mutex);
    auto* file = findPtrResource(resource); if (!file) return false;
    JKRHeap::free(file->mFileData, mHeap); file->mFileData = nullptr; return true;
}
bool JKRMemArchive::detachResource(void* resource) {
    auto* s = state(*this); if (!s || !resource) return false;
    Lock lock(&s->mutex);
    auto* file = findPtrResource(resource); if (!file) return false;
    file->mFileData = nullptr;
    return true;
}
// Size from the Yaz0 header; not the extent of the bytes getResource returns.
u32 JKRMemArchive::getExpandedResSize(const void* resource) const {
    auto* s = state(*this); if (!s) return UINT32_MAX;
    Lock lock(&s->mutex);
    const auto* file = findPtrResource(resource); if (!file) return UINT32_MAX;
    if (!(file->mFlag & FILE_FLAG_COMPRESSED)) return file->mDataSize;
    try {
        const auto bytes = original_file(*this, file);
        bytes.check(0, 16);
        if (!(file->mFlag & FILE_FLAG_IS_YAZ0) || !galaxy::assets::is_yaz0(bytes) || bytes.be32(4) > native_archive_byte_limit)
            throw AssetError("unsupported or invalid compressed resource header");
        return bytes.be32(4);
    } catch (const std::exception& error) { report(error.what()); return UINT32_MAX; }
}

namespace galaxy::compat {
std::uint32_t resolve_native_resource_size(const void* data) { return known_source_size(const_cast<void*>(data)); }
assets::ByteView original_archive_resource(const JKRArchive& archive, std::uint16_t id) {
    if (archive.mLoaderType != RARC_MAGIC || archive.mMountMode != JKRArchive::MOUNT_MODE_MEM || !archive.mIsMounted)
        throw AssetError("original resource requires a mounted native memory archive");
    const auto& memory = static_cast<const JKRMemArchive&>(archive);
    auto* s = state(memory);
    if (!s) throw AssetError("original resource requires native archive metadata");
    Lock lock(&s->mutex);
    const auto* file = archive.findIdResource(id);
    if (!valid_file(memory, file) || (file->mFlag & JKRArchive::FILE_FLAG_COMPRESSED))
        throw AssetError("original resource requires an uncompressed member");
    return original_file(memory, file);
}
void materialize_archive_resources(JKRArchive& archive) {
    if (archive.mLoaderType != RARC_MAGIC || archive.mMountMode != JKRArchive::MOUNT_MODE_MEM || !archive.mIsMounted)
        throw AssetError("cache preparation requires a mounted native memory archive");
    auto& memory = static_cast<JKRMemArchive&>(archive);
    auto* s = state(memory);
    if (!s) throw AssetError("cache preparation requires native archive metadata");
    Lock lock(&s->mutex);
    for (u32 i = 0; i < s->info.mNrFiles; ++i)
        if ((archive.mFiles[i].mFlag & JKRArchive::FILE_FLAG_FILE) && !memory.fetchResource(&archive.mFiles[i], nullptr))
            throw AssetError("archive resource cache preparation failed");
}
void materialize_heap_archive_resources(JKRHeap* heap) {
    if (!heap) throw std::invalid_argument("archive cache preparation requires a heap");
    Lock lock(&JKRFileLoader::sVolumeListMutex);
    for (auto* link = JKRFileLoader::sVolumeList.mHead; link; link = link->mNext) {
        auto* archive = static_cast<JKRArchive*>(link->mData);
        if (archive->mLoaderType == RARC_MAGIC && archive->mMountMode == JKRArchive::MOUNT_MODE_MEM && archive->mHeap == heap)
            materialize_archive_resources(*archive);
    }
}
ArchiveMemoryStats archive_memory_stats(const JKRMemArchive& archive) {
    auto* s = state(archive); if (!s) return {};
    Lock lock(&s->mutex);
    std::size_t cached = 0;
    for (u32 i = 0; i < archive.mInfoBlock->mNrFiles; ++i)
        if (archive.mFiles[i].mFileData) cached += std::max<u32>(archive.mFiles[i].mDataSize, 1);
    return {s->source_size, s->owned_size, s->metadata_bytes, cached};
}
} // namespace galaxy::compat
