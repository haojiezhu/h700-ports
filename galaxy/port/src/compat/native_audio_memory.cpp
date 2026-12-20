#include <JSystem/JAudio2/JASCalc.hpp>
#include <cstring>

void JASCalc::bcopy(const void* source, void* destination, u32 size) {
    if (size) std::memcpy(destination, source, size);
}
void JASCalc::bzero(void* destination, u32 size) {
    if (size) std::memset(destination, 0, size);
}
void JASCalc::bcopyfast(const void* source, void* destination, u32 size) {
    const auto bytes = size & ~u32{15};
    if (bytes) std::memcpy(destination, source, bytes);
}
void JASCalc::bzerofast(void* destination, u32 size) {
    const auto bytes = size & ~u32{15};
    if (bytes) std::memset(destination, 0, bytes);
}
