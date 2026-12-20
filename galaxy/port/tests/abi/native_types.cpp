#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <type_traits>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JSupport/JSUList.hpp>
#include <revolution/mem/heapCommon.h>

static_assert(RMGJ01 == 0 && RMGE01 == 1 && RMGP01 == 2 && RMGK01 == 3);
static_assert(VERSION == RMGE01, "Native data and game code must use the pinned region");
static_assert(static_cast<char>(-1) < 0, "Petari requires signed plain char");
static_assert(sizeof(s8) == 1 && sizeof(u8) == 1);
static_assert(sizeof(s16) == 2 && sizeof(u16) == 2);
static_assert(sizeof(s32) == 4 && sizeof(u32) == 4);
static_assert(sizeof(s64) == 8 && sizeof(u64) == 8);
static_assert(std::is_signed_v<s32> && std::is_unsigned_v<u32>);
static_assert(sizeof(void*) == 8, "The first native target is 64-bit");
static_assert(sizeof(UIntPtr) == sizeof(void*));
static_assert(std::is_same_v<decltype(nullptr), std::nullptr_t>);
static_assert(sizeof(OSIOSRev) == 8);
static_assert(sizeof(JSUPtrLink::mData) == sizeof(void*));
static_assert(sizeof(JSUPtrList::mNodeCount) == 4);
static_assert(offsetof(JKRExpHeap::CMemBlock, mPrev) == 8);
static_assert(sizeof(JKRExpHeap::CMemBlock) == 24);
static_assert(alignof(JKRExpHeap::CMemBlock) == alignof(void*));

using HeapNew = void* (*)(std::size_t, JKRHeap*, int);
static_assert(std::is_same_v<decltype(static_cast<HeapNew>(&::operator new)), HeapNew>);
static_assert(std::is_same_v<decltype(static_cast<HeapNew>(&::operator new[])), HeapNew>);

struct ATTRIBUTE_ALIGN(32) AlignedRecord { u8 value; };
struct ATTRIBUTE_PACKED PackedRecord { u8 tag; u32 value; };
static_assert(alignof(AlignedRecord) == 32);
static_assert(sizeof(PackedRecord) == 5);

extern "C" int check_c_types(void);

static void require(bool condition, const char* name) {
    if (!condition) {
        std::fprintf(stderr, "ABI check failed: %s\n", name);
        std::abort();
    }
}

int main() {
    require(check_c_types() == 0, "C fixed-width header");
    alignas(32) u8 buffer[96]{};
    require(reinterpret_cast<std::uintptr_t>(buffer) > UINT32_MAX,
            "test address exercises upper 32 bits");
    require(ROUND_UP_PTR(buffer + 3, 32) == buffer + 32, "ROUND_UP_PTR");
    require(IS_ALIGNED(buffer + 32, 32), "IS_ALIGNED");
    require(GetUIntPtr(buffer) == reinterpret_cast<std::uintptr_t>(buffer), "GetUIntPtr");
    require(GetOffsetFromPtr(buffer, buffer + 63) == 63, "GetOffsetFromPtr");
    require(AddU32ToPtr(buffer, 63) == buffer + 63, "AddU32ToPtr");
    require(SubU32ToPtr(buffer + 63, 63) == buffer, "SubU32ToPtr");
    const u32 alignment = 32;
    require(RoundUpPtr(buffer + 1, alignment) == buffer + 32, "RoundUpPtr");
    require(RoundDownPtr(buffer + 63, alignment) == buffer + 32, "RoundDownPtr");
    require(ComparePtr(buffer, buffer + 63) < 0, "ComparePtr forward");
    require(ComparePtr(buffer + 63, buffer) > 0, "ComparePtr backward");
    require(ComparePtr(buffer, buffer) == 0, "ComparePtr equality");

    JKRExpHeap::CMemBlock block{};
    require(block.getContent() == &block + 1, "native heap block content offset");

    int first = 1, second = 2, third = 3;
    JSUPtrList list(true), other(true);
    JSUPtrLink a(&first), b(&second), c(&third);
    require(list.append(&a) && list.append(&b), "append");
    require(list.prepend(&c) && list.getNumLinks() == 3, "prepend and count");
    require(list.getFirstLink() == &c && list.getLastLink() == &b, "native link pointers");
    require(c.getNext() == &a && a.getNext() == &b && b.getPrev() == &a, "link order");
    require(other.append(&a) && list.getNumLinks() == 2, "transfer between lists");
    require(a.getList() == &other && a.getObjectPtr() == &first, "native object pointer");
    require(list.remove(&c) && list.remove(&b) && other.remove(&a), "remove");
    require(list.getNumLinks() == 0 && other.getNumLinks() == 0, "empty lists");
}
