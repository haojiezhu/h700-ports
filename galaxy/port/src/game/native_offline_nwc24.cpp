#include <Game/NWC24/NWC24System.hpp>

NWC24System::NWC24System(JKRHeap*, s32)
    : _0(false), mWorkBuffer(nullptr), mVFWorkBuffer(nullptr), mSendThread(nullptr) {}

bool NWC24System::open(NWC24Err* error, s32* detail) {
    if (error) *error = NWC24_ERR_DISABLED;
    if (detail) *detail = NWC24_ERR_DISABLED;
    return false;
}

bool NWC24System::close(NWC24Err* error) {
    if (error) *error = NWC24_ERR_LIB_NOT_OPENED;
    return false;
}

bool NWC24System::send(const PetariChar16*, const PetariChar16*, const u8*, u32, const u8*, u32) {
    return false;
}

bool NWC24System::isSent(NWC24Err* error, u32* size) {
    if (error) *error = NWC24_ERR_DISABLED;
    if (size) *size = 0;
    return true;
}
