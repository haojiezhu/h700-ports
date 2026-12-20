#include <JSystem/JAudio2/JAISoundHandles.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>

namespace {
void require(bool ok, const char* reason) {
    if (!ok) { std::fprintf(stderr, "audio identity: %s\n", reason); std::abort(); }
}
struct Sound : JAISound {
    Sound() { mHandle = nullptr; mStatus.init(); }
    s32 getNumChild() const override { std::abort(); }
    JAISoundChild* getChild(int) override { std::abort(); }
    void releaseChild(int) override { std::abort(); }
    JASTrack* getTrack() override { std::abort(); }
    JASTrack* getChildTrack(int) override { std::abort(); }
    JAITempoMgr* getTempoMgr() override { std::abort(); }
    bool JAISound_tryDie_() override { std::abort(); }
};
}
int main() {
    static_assert(sizeof(uintptr_t) == 8);
    Sound first, second;
    std::array<JAISoundHandle, 3> handles;
    handles[0].mSound = &first; handles[2].mSound = &second;
    JAISoundHandles lookup(handles.data(), handles.size());
    const uintptr_t a = (uintptr_t{1} << 40) | 0x12345678;
    const uintptr_t b = (uintptr_t{2} << 40) | 0x12345678;
    first.setUserData(a); second.setUserData(b);
    require(first.getUserData() == a && second.getUserData() == b, "sound metadata retains complete identities");
    require(lookup.getHandleUserData(a) == &handles[0], "first animation identity");
    require(lookup.getHandleUserData(b) == &handles[2], "same low bits do not alias another animation");
    require(!lookup.getHandleUserData(0x12345678), "truncated identity must not match");
    require(lookup.getFreeHandle() == &handles[1], "unattached slot remains free");
    int animation;
    first.setUserData(reinterpret_cast<uintptr_t>(&animation));
    require(lookup.getHandleUserData(reinterpret_cast<uintptr_t>(&animation)) == &handles[0], "actual native object identity");
    std::puts("native sound animation identity lookup passed; no audio playback");
}
