#include "compat/native_text.h"
#include <Game/Map/FileSelectFunc.hpp>
#include <Game/Map/FileSelectIconID.hpp>
#include <Game/Util/MessageUtil.hpp>
#include <RVLFaceLib.h>
#include <nw4r/ut/CharStrmReader.h>
#include <cstddef>
#include <cstdio>
#include <cstdlib>

static_assert(sizeof(RFLAdditionalInfo) == 0x3c);
static_assert(offsetof(RFLAdditionalInfo, creator) == 0x16);
static_assert(offsetof(RFLAdditionalInfo, createID) == 0x2c);
static_assert(sizeof(RFLiCharData) == 0x4a);
static_assert(offsetof(RFLiStoreData, checksum) == 0x4a);

namespace {
void require(bool value) { if (!value) std::abort(); }
}
namespace MR {
const PetariChar16* getGameMessageDirect(const char*) { return u"Mario"; }
}
extern "C" RFLErrcode RFLGetAdditionalInfo(RFLAdditionalInfo* info, RFLDataSource, RFLMiddleDB*, u16) {
    petari_text_copy(info->name, u"あいうえおかきくけこ");
    return RFLErrcode_Success;
}

int main() {
    struct GuardedName { PetariChar16 before; PetariChar16 name[11]; PetariChar16 after; } value{0x1234, {}, 0xabcd};
    FileSelectIconID icon;
    FileSelectFunc::copyMiiName(value.name, icon);
    require(value.before == 0x1234 && value.after == 0xabcd && petari_text_compare(value.name, u"Mario") == 0);
    icon.setMiiIndex(7);
    FileSelectFunc::copyMiiName(value.name, icon);
    require(value.before == 0x1234 && value.after == 0xabcd && petari_text_length(value.name) == 10 && value.name[10] == 0);
    nw4r::ut::CharStrmReader reader(&nw4r::ut::CharStrmReader::ReadNextCharUTF16);
    const PetariChar16 text[] = u"Aéあ😀";
    const u16 expected[] = {0x41, 0xe9, 0x3042, 0xd83d, 0xde00, 0};
    reader.Set(text);
    for (size_t i = 0; i < 6; ++i) {
        require(reader.Next() == expected[i]);
        require(reader.GetCurrentPos() == text + i + 1);
    }
}
