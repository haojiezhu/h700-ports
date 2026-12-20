#include <JSystem/JAudio2/JASTrack.hpp>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>

namespace {
void require(bool ok, const char* why) { if (!ok) { std::fprintf(stderr, "track list threads: %s\n", why); std::abort(); } }

constexpr unsigned track_count = 4;
constexpr unsigned restarts = 20000;
alignas(JASTrack) unsigned char storage[track_count][sizeof(JASTrack)];
u8 sequence[32] = {0xff};  // cmdFinish: the sequence ends on its first tick.

JASTrack* track(unsigned i) { return std::launder(reinterpret_cast<JASTrack*>(storage[i])); }
void start(JASTrack* t) { t->setSeqData(sequence, 0); t->startSeq(); }
}

// The game's sounds restart a stopped track in place (JAISe::startTrack_) or release the sound and
// build a new one in the same pool slot. Both must wait until the audio thread unlinked the track.
int main() {
    for (unsigned i = 0; i < track_count; ++i) start(::new (storage[i]) JASTrack);
    std::atomic<bool> done{false};
    std::thread audio([&] { while (!done.load(std::memory_order_relaxed)) JASTrack::sTrackList.seqMain(); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    for (unsigned n = 0; n < restarts;) {
        require(std::chrono::steady_clock::now() < deadline, "stopped tracks stop coming back (corrupted list)");
        for (unsigned i = 0; i < track_count && n < restarts; ++i) {
            JASTrack* t = track(i);
            if (t->getStatus() != JASTrack::STATUS_STOPPED) continue;
            if (n++ % 2) {
                t->init();
            } else {
                t->~JASTrack();
                t = ::new (storage[i]) JASTrack;
            }
            start(t);
        }
    }
    done = true;
    audio.join();
    JASTrack::sTrackList.seqMain();
    unsigned linked = 0;
    for (auto it = JASTrack::sTrackList.mTracks.begin(); it != JASTrack::sTrackList.mTracks.end(); ++it) {
        require(++linked <= track_count, "a track is linked twice");
    }
    require(linked == 0, "finished tracks stay linked");
    std::puts("stopped tracks are unlinked before they restart or are rebuilt");
}
