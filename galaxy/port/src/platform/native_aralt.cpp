#include "platform/native_aralt.hpp"
#include "platform/native_game_memory.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRHeap.hpp>
#include <revolution/aralt.h>
#include <revolution/os.h>
#include <cstring>
#include <mutex>

namespace {
std::mutex transfer_mutex;
u8* storage;
u32 storage_size, allocation_top;
[[noreturn]] void invalid(const char* message) {
    galaxy::compat::heap_panic(__FILE__, __LINE__, message);
}
void require_initialized() { if (!storage) invalid("ARAM service not initialized"); }
}
namespace galaxy::platform {
void reset_aram_service() noexcept {
    std::lock_guard<std::mutex> lock(transfer_mutex);
    storage=nullptr; storage_size=allocation_top=0;
}
std::uint32_t checked_audio_aram_offset(const void* handle, std::uint32_t bytes) {
    std::lock_guard<std::mutex> lock(transfer_mutex);
    require_initialized();
    const auto offset = reinterpret_cast<std::uintptr_t>(handle);
    if (offset < aram_prefix || offset >= storage_size || bytes > storage_size - offset)
        invalid("invalid audio ARAM handle or extent");
    return static_cast<std::uint32_t>(offset);
}
const std::uint8_t* audio_aram_span(std::uint32_t offset, std::uint32_t bytes) {
    std::lock_guard<std::mutex> lock(transfer_mutex);
    require_initialized();
    if (offset < aram_prefix || offset > storage_size || bytes > storage_size - offset)
        invalid("audio DSP read exceeds ARAM backing span");
    return storage + offset;
}

}
extern "C" {
u32 ARGetBaseAddress() { return 0x4000; }
u32 ARInit(u32*,u32) {
    auto* begin=static_cast<u8*>(OSGetMEM2ArenaLo());
    const auto end=reinterpret_cast<std::uintptr_t>(OSGetMEM2ArenaHi());
    const auto address=reinterpret_cast<std::uintptr_t>(begin);
    if (!begin || begin!=JKRHeap::getAltAramStartAdr() || end<address ||
        end-address<ARGetBaseAddress() || end-address>UINT32_MAX) invalid("invalid ARAM backing span");
    std::lock_guard<std::mutex> lock(transfer_mutex);
    if (storage) {
        if (storage!=begin || storage_size!=end-address) invalid("ARAM backing changed while active");
        return ARGetBaseAddress();
    }
    storage=begin; storage_size=static_cast<u32>(end-address); allocation_top=ARGetBaseAddress();
    return allocation_top;
}
u32 ARGetSize() {
    std::lock_guard<std::mutex> lock(transfer_mutex);
    return storage_size;
}
u32 ARAlloc(u32 amount) {
    std::lock_guard<std::mutex> lock(transfer_mutex);
    require_initialized();
    if (amount>storage_size-allocation_top) invalid("ARAM allocation exceeds backing span");
    const auto result=allocation_top; allocation_top+=amount; return result;
}
void ARQInit() {
    std::lock_guard<std::mutex> lock(transfer_mutex);
    require_initialized();
    // Native transfers complete on the requesting thread; no interrupt queue is needed.

}
void ARStartDMA(u32 direction,std::uintptr_t source,std::uintptr_t destination,u32 length) {
    std::lock_guard<std::mutex> lock(transfer_mutex);
    require_initialized();
    if (direction>1) invalid("invalid ARAM transfer state");
    const auto offset=direction==0?destination:source;
    const auto ram=direction==0?source:destination;
    if (offset>storage_size || length>storage_size-offset || length>UINTPTR_MAX-ram || (!ram&&length))
        invalid("ARAM transfer exceeds backing span");
    if (!length) return;
    if (direction==0) std::memmove(storage+offset,reinterpret_cast<const void*>(ram),length);
    else std::memmove(reinterpret_cast<void*>(ram),storage+offset,length);
}
}
