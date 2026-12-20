#include "assets/u8.hpp"
#include "compat/native_archive.hpp"
#include <revolution/arc.h>
#include <algorithm>
#include <cstring>

namespace {
using galaxy::assets::AssetError;
using galaxy::assets::ByteView;
using galaxy::assets::U8View;
constexpr u32 native_tag = 0x55484e31;
U8View view(const ARCHandle* handle) {
    if (!handle || handle->nativeTag != native_tag || !handle->archiveStartAddr)
        throw AssetError("ARC handle is not initialized");
    return U8View::from_validated(ByteView(handle->archiveStartAddr, handle->archiveSize),
        {handle->fstOffset, handle->FSTLength, handle->fileOffset, handle->entryNum});
}
std::string_view path(const char* name) {
    if (!name) throw AssetError("null ARC path");
    const auto length = strnlen(name, 4097);
    if (length > 4096) throw AssetError("ARC path exceeds limit");
    return {name, length};
}
bool file_bounds(const ARCFileInfo* file) {
    if (!file || !file->handle) return false;
    const auto source = view(file->handle);
    (void)source;
    return file->startOffset >= file->handle->fileOffset && file->startOffset <= file->handle->archiveSize &&
           file->length <= file->handle->archiveSize - file->startOffset;
}
}
extern "C" BOOL ARCInitHandleBounded(void* source, u32 size, ARCHandle* handle) {
    if (!handle) return FALSE;
    *handle = {};
    try {
        U8View archive(ByteView(source, size));
        const auto layout = archive.layout();
        auto* bytes = static_cast<u8*>(source);
        handle->archiveStartAddr = source;
        handle->FSTStart = bytes + layout.fst_offset;
        handle->fileStart = bytes + layout.data_offset;
        handle->entryNum = layout.entry_count;
        handle->FSTStringStart = reinterpret_cast<char*>(bytes + layout.fst_offset + layout.entry_count * 12);
        handle->FSTLength = layout.fst_size;
        handle->currDir = 0;
        handle->archiveSize = size;
        handle->fstOffset = layout.fst_offset;
        handle->fileOffset = layout.data_offset;
        handle->nativeTag = native_tag;
        return TRUE;
    } catch (const std::exception&) { return FALSE; }
}
// U8 has no total-size field, so the bound comes from a known resource or allocation.
extern "C" BOOL ARCInitHandle(void* source, ARCHandle* handle) {
    return ARCInitHandleBounded(source, galaxy::compat::resolve_native_resource_size(source), handle);
}
extern "C" s32 ARCConvertPathToEntrynum(ARCHandle* handle, const char* name) {
    try {
        const auto found = view(handle).resolve(path(name), handle->currDir);
        return found ? static_cast<s32>(*found) : -1;
    } catch (const std::exception&) { return -1; }
}
extern "C" BOOL ARCFastOpen(ARCHandle* handle, s32 index, ARCFileInfo* file) {
    if (!file) return FALSE;
    *file = {};
    try {
        if (index < 0) return FALSE;
        const auto archive = view(handle);
        const auto entry = archive.entry(index);
        (void)archive.file(index);
        file->handle = handle; file->startOffset = entry.parent_or_offset; file->length = entry.next_or_length;
        return TRUE;
    } catch (const std::exception&) { return FALSE; }
}
extern "C" BOOL ARCOpen(ARCHandle* handle, const char* name, ARCFileInfo* file) {
    return ARCFastOpen(handle, ARCConvertPathToEntrynum(handle, name), file);
}
extern "C" void* ARCGetStartAddrInMem(ARCFileInfo* file) {
    try {
        if (!file_bounds(file)) return nullptr;
        return static_cast<u8*>(file->handle->archiveStartAddr) + file->startOffset;
    } catch (const std::exception&) { return nullptr; }
}
extern "C" u32 ARCGetLength(ARCFileInfo* file) {
    try { return file_bounds(file) ? file->length : 0; } catch (const std::exception&) { return 0; }
}
extern "C" BOOL ARCClose(ARCFileInfo* file) {
    if (!file || !file->handle) return FALSE;
    *file = {}; return TRUE;
}
extern "C" BOOL ARCChangeDir(ARCHandle* handle, const char* name) {
    const auto index = ARCConvertPathToEntrynum(handle, name);
    try {
        if (index < 0 || !view(handle).entry(index).directory) return FALSE;
        handle->currDir = index; return TRUE;
    } catch (const std::exception&) { return FALSE; }
}
extern "C" BOOL ARCGetCurrentDir(ARCHandle* handle, char* destination, u32 size) {
    if (!destination || !size) return FALSE;
    destination[0] = 0;
    try {
        const auto result = view(handle).directory_path(handle->currDir);
        const auto count = std::min<std::size_t>(result.size(), size - 1);
        std::memcpy(destination, result.data(), count); destination[count] = 0;
        return result.size() < size;
    } catch (const std::exception&) { return FALSE; }
}
extern "C" BOOL ARCOpenDir(ARCHandle* handle, const char* name, ARCDir* directory) {
    if (!directory) return FALSE;
    *directory = {};
    const auto index = ARCConvertPathToEntrynum(handle, name);
    try {
        if (index < 0) return FALSE;
        const auto record = view(handle).entry(index);
        if (!record.directory) return FALSE;
        *directory = {handle, static_cast<u32>(index), static_cast<u32>(index) + 1, record.next_or_length};
        return TRUE;
    } catch (const std::exception&) { return FALSE; }
}
extern "C" BOOL ARCReadDir(ARCDir* directory, ARCDirEntry* output) {
    if (!output) return FALSE;
    *output = {};
    if (!directory) return FALSE;
    try {
        const auto archive = view(directory->handle);
        const auto root = archive.entry(directory->entryNum);
        if (!root.directory || directory->next != root.next_or_length) return FALSE;
        while (directory->location > directory->entryNum && directory->location < directory->next) {
            const auto index = directory->location;
            const auto record = archive.entry(index);
            const auto name = archive.name(index);
            const auto next = name == "." ? index + 1 : record.directory ? record.next_or_length : index + 1;
            if (next <= index || next > directory->next) return FALSE;
            directory->location = next;
            if (name == ".") continue;
            *output = {directory->handle, index, record.directory ? TRUE : FALSE, const_cast<char*>(name.data())};
            return TRUE;
        }
    } catch (const std::exception&) {}
    return FALSE;
}
extern "C" BOOL ARCCloseDir(ARCDir* directory) {
    if (!directory || !directory->handle) return FALSE;
    *directory = {}; return TRUE;
}
