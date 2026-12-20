#include "compat/native_text.h"
#include <RFL_DataUtility.h>
#include <RFLi_Types.h>

_Static_assert(sizeof(RFLAdditionalInfo) == 0x3c, "additional info native size");
_Static_assert(offsetof(RFLAdditionalInfo, creator) == 0x16, "creator width");
_Static_assert(offsetof(RFLAdditionalInfo, createID) == 0x2c, "name widths");
_Static_assert(sizeof(RFLiCharData) == 0x4a, "raw record size only, not bitfield encoding");
_Static_assert(offsetof(RFLiCharData, name) == 2, "raw name offset");
_Static_assert(offsetof(RFLiCharData, creatorName) == 0x36, "raw creator offset");
_Static_assert(offsetof(RFLiStoreData, checksum) == 0x4a, "raw checksum offset");

int native_text_c_contract(void) {
    PetariChar16 text[8];
    if (petari_text_format(text, 8, u"%d/%ls", 7, u"é") != 3) return 1;
    if (text[0] != '7' || text[1] != '/' || text[2] != 0xe9 || text[3] != 0) return 2;
    return 0;
}
