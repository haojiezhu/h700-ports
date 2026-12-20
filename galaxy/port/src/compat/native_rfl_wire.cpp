#include "RVLFaceLibInternal.h"
#include <cstring>
#include <type_traits>

static_assert(sizeof(RFLiCharData) == 74 && sizeof(RFLiHiddenCharData) == 64);
static_assert(offsetof(RFLiCharData, createID) == 24 && offsetof(RFLiCharData, creatorName) == 54);
static_assert(std::is_same<RFLCharModel, RFLiCharModel>::value);
static_assert(std::is_same<RFLMiddleDB, RFLiMiddleDB>::value);
namespace {
unsigned read(const unsigned char* p, unsigned at, unsigned shift, unsigned bits) {
    return ((unsigned(p[at]) << 8 | p[at + 1]) >> shift) & ((1u << bits) - 1);
}
void write(unsigned char* p, unsigned at, unsigned shift, unsigned bits, unsigned value) {
    auto word = unsigned(p[at]) << 8 | p[at + 1];
    const auto mask = ((1u << bits) - 1) << shift;
    word = (word & ~mask) | ((value << shift) & mask);
    p[at] = word >> 8; p[at + 1] = word;
}
}
extern "C" void galaxy_rfl_decode_char(const void* data, RFLiCharInfo* info, int hidden) {
    const auto* p = static_cast<const unsigned char*>(data);
    std::memset(info, 0, sizeof(*info));
    info->faceline.type = read(p, 32, 13, 3);
    info->faceline.color = read(p, 32, 10, 3);
    info->faceline.texture = read(p, 32, 6, 4);
    info->hair.type = read(p, 34, 9, 7);
    info->hair.color = read(p, 34, 6, 3);
    info->hair.flip = read(p, 34, 5, 1);
    info->eye.type = read(p, 40, 10, 6);
    info->eye.color = read(p, 42, 13, 3);
    info->eye.scale = read(p, 42, 9, 4);
    info->eye.rotate = read(p, 40, 5, 5);
    info->eye.x = read(p, 42, 5, 4);
    info->eye.y = read(p, 40, 0, 5);
    info->eyebrow.type = read(p, 36, 11, 5);
    info->eyebrow.color = read(p, 38, 13, 3);
    info->eyebrow.scale = read(p, 38, 9, 4);
    info->eyebrow.rotate = read(p, 36, 6, 5);
    info->eyebrow.x = read(p, 38, 0, 4);
    info->eyebrow.y = read(p, 38, 4, 5);
    info->nose.type = read(p, 44, 12, 4);
    info->nose.scale = read(p, 44, 8, 4);
    info->nose.y = read(p, 44, 3, 5);
    info->mouth.type = read(p, 46, 11, 5);
    info->mouth.color = read(p, 46, 9, 2);
    info->mouth.scale = read(p, 46, 5, 4);
    info->mouth.y = read(p, 46, 0, 5);
    info->beard.mustache = read(p, 50, 14, 2);
    info->beard.type = read(p, 50, 12, 2);
    info->beard.color = read(p, 50, 9, 3);
    info->beard.scale = read(p, 50, 5, 4);
    info->beard.y = read(p, 50, 0, 5);
    info->glass.type = read(p, 48, 12, 4);
    info->glass.color = read(p, 48, 9, 3);
    info->glass.scale = read(p, 48, 5, 4);
    info->glass.y = read(p, 48, 0, 5);
    info->mole.type = read(p, 52, 15, 1);
    info->mole.scale = read(p, 52, 11, 4);
    info->mole.x = read(p, 52, 1, 5);
    info->mole.y = read(p, 52, 6, 5);
    info->personal.sex = read(p, 0, 14, 1);
    info->personal.bmonth = read(p, 0, 10, 4);
    info->personal.bday = read(p, 0, 5, 5);
    info->personal.color = read(p, 0, 1, 4);
    info->personal.favorite = read(p, 0, 0, 1);
    info->personal.localOnly = read(p, 32, 2, 1);
    info->body.height = p[22]; info->body.build = p[23];
    std::memcpy(&info->createID, p + 24, 8);
    for (unsigned i = 0; i < 10; ++i) {
        info->personal.name[i] = read(p, 2 + i * 2, 0, 16);
        if (!hidden) info->personal.creator[i] = read(p, 54 + i * 2, 0, 16);
    }
    if (hidden) { info->personal.bmonth = 0; info->personal.bday = 0; }
}
extern "C" void galaxy_rfl_encode_char(const RFLiCharInfo* info, void* data, int hidden) {
    auto* p = static_cast<unsigned char*>(data);
    std::memset(p, 0, hidden ? 64 : 74);
    write(p, 32, 13, 3, info->faceline.type);
    write(p, 32, 10, 3, info->faceline.color);
    write(p, 32, 6, 4, info->faceline.texture);
    write(p, 34, 9, 7, info->hair.type);
    write(p, 34, 6, 3, info->hair.color);
    write(p, 34, 5, 1, info->hair.flip);
    write(p, 40, 10, 6, info->eye.type);
    write(p, 42, 13, 3, info->eye.color);
    write(p, 42, 9, 4, info->eye.scale);
    write(p, 40, 5, 5, info->eye.rotate);
    write(p, 42, 5, 4, info->eye.x);
    write(p, 40, 0, 5, info->eye.y);
    write(p, 36, 11, 5, info->eyebrow.type);
    write(p, 38, 13, 3, info->eyebrow.color);
    write(p, 38, 9, 4, info->eyebrow.scale);
    write(p, 36, 6, 5, info->eyebrow.rotate);
    write(p, 38, 0, 4, info->eyebrow.x);
    write(p, 38, 4, 5, info->eyebrow.y);
    write(p, 44, 12, 4, info->nose.type);
    write(p, 44, 8, 4, info->nose.scale);
    write(p, 44, 3, 5, info->nose.y);
    write(p, 46, 11, 5, info->mouth.type);
    write(p, 46, 9, 2, info->mouth.color);
    write(p, 46, 5, 4, info->mouth.scale);
    write(p, 46, 0, 5, info->mouth.y);
    write(p, 50, 14, 2, info->beard.mustache);
    write(p, 50, 12, 2, info->beard.type);
    write(p, 50, 9, 3, info->beard.color);
    write(p, 50, 5, 4, info->beard.scale);
    write(p, 50, 0, 5, info->beard.y);
    write(p, 48, 12, 4, info->glass.type);
    write(p, 48, 9, 3, info->glass.color);
    write(p, 48, 5, 4, info->glass.scale);
    write(p, 48, 0, 5, info->glass.y);
    write(p, 52, 15, 1, info->mole.type);
    write(p, 52, 11, 4, info->mole.scale);
    write(p, 52, 1, 5, info->mole.x);
    write(p, 52, 6, 5, info->mole.y);
    write(p, 0, 14, 1, info->personal.sex);
    write(p, 0, 10, 4, info->personal.bmonth);
    write(p, 0, 5, 5, info->personal.bday);
    write(p, 0, 1, 4, info->personal.color);
    write(p, 0, 0, 1, info->personal.favorite);
    write(p, 32, 2, 1, info->personal.localOnly);
    p[22] = info->body.height; p[23] = info->body.build;
    std::memcpy(p + 24, &info->createID, 8);
    for (unsigned i = 0; i < 10; ++i) {
        write(p, 2 + i * 2, 0, 16, info->personal.name[i]);
        if (!hidden) write(p, 54 + i * 2, 0, 16, info->personal.creator[i]);
    }
    if (hidden) { p[0] &= 0xc0; p[1] &= 0x1f; }
}
