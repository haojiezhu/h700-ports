#include "Game/Camera/CameraAnim.hpp"
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include "compat/native_camera_animation.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>
using galaxy::assets::ByteView;
using Buffer = std::vector<u8>;
namespace {
void check(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}
void put(Buffer &b, std::size_t at, u32 n) {
    for (unsigned i = 0; i < 4; ++i)
        b.at(at + i) = n >> ((3 - i) * 8);
}
void floating(Buffer &b, std::size_t at, float value) {
    u32 n;
    std::memcpy(&n, &value, 4);
    put(b, at, n);
}
Buffer fixture(unsigned mode) {
    const bool key = mode != 0;
    const unsigned stride = mode == 1 ? 3 : mode == 2 ? 4 : 1;
    const unsigned samples = key ? 2 : 3, info = key ? 96 : 64, values = 8 * samples * stride;
    Buffer b(32 + info + 4 + values * 4);
    put(b, 0, 0x414e444f);
    put(b, 4, key ? 0x434b414e : 0x43414e4d);
    put(b, 8, 1);
    put(b, 12, 2);
    put(b, 16, 1);
    put(b, 24, key ? 31 : 3);
    put(b, 28, info);
    put(b, 32 + info, values * 4);
    for (unsigned c = 0; c < 8; ++c) {
        const auto at = 32 + c * (key ? 12 : 8), base = c * samples * stride;
        put(b, at, samples);
        put(b, at + 4, base);
        if (key)
            put(b, at + 8, mode - 1);
        for (unsigned i = 0; i < samples; ++i) {
            const auto v = 32 + info + 4 + (base + i * stride) * 4;
            if (key) {
                floating(b, v, i * 30.f);
                floating(b, v + 4, c * 100.f + i * 30);
                floating(b, v + 8, 30);
                if (stride == 4)
                    floating(b, v + 12, 30);
            } else
                floating(b, v, c * 100.f + i * 10);
        }
    }
    return b;
}
void native_fields(ByteView source, u8 *native) {
    const auto info = source.be32(4) == 0x434b414e ? 96u : 64u;
    check(!std::memcmp(native, "ANDN", 4), "converted camera animation marked");
    for (unsigned i = 4; i < 8; ++i)
        check(native[i] == source.u8(i), "camera type unchanged");
    for (std::size_t at = 8; at < 32 + info; at += 4) {
        u32 n;
        std::memcpy(&n, native + at, 4);
        check(n == source.be32(at), "native camera header/components");
    }
    const auto at = 32 + std::size_t(source.be32(28));
    const auto bytes = source.be32(at);
    for (std::size_t i = 0; i <= bytes; i += 4) {
        u32 n;
        std::memcpy(&n, native + at + i, 4);
        check(n == source.be32(at + i), "native camera float bits");
    }
}
void sample(ByteView source, u8 *native, float time, std::array<float, 8> &values) {
    const auto offset = source.be32(28);
    CamAnmDataAccessor linear;
    KeyCamAnmDataAccessor key;
    BaseCamAnmDataAccessor *accessor =
        source.be32(4) == 0x434b414e ? static_cast<BaseCamAnmDataAccessor *>(&key) : &linear;
    accessor->set(native + 32, native + 32 + offset + 4);
    TVec3f pos, watch;
    accessor->getPos(&pos, time);
    accessor->getWatchPos(&watch, time);
    values = {pos.x, pos.y, pos.z, watch.x, watch.y, watch.z, accessor->getTwist(time), accessor->getFovy(time)};
    for (auto f : values)
        check(std::isfinite(f), "finite primary camera accessor output");
}
template <class F> void rejects(F f) {
    bool threw = false;
    try {
        f();
    } catch (const galaxy::assets::AssetError &) {
        threw = true;
    }
    check(threw, "invalid camera input must reject");
}
void fixtures(JKRHeap *heap) {
    const auto before = heap->getTotalFreeSize();
    for (unsigned mode = 0; mode < 3; ++mode) {
        const auto b = fixture(mode);
        const ByteView source(b.data(), b.size());
        auto file = b;
        auto *native = galaxy::compat::native_camera_animation(file.data(), file.size());
        check(native == file.data(), "camera animation converted in place");
        native_fields(source, native);
        const auto converted = file;
        check(galaxy::compat::native_camera_animation(file.data(), file.size()) == file.data() && file == converted,
              "a converted camera animation is left as it is");
        check(galaxy::compat::native_camera_animation_frames({file.data(), file.size()}) ==
                  galaxy::compat::native_camera_animation_frames(source),
              "frames read alike before and after conversion");
        for (float time : std::array<float, 3>{0, mode ? 15.f : .5f, mode ? 30.f : 2.f}) {
            std::array<float, 8> values;
            sample(source, native, time, values);
            for (unsigned i = 0; i < 8; ++i)
                check(std::fabs(values[i] - (i * 100.f + (mode ? time : time * 10))) < .0001f,
                      "primary linear/Hermite camera values including final key");
        }
        auto convert = [](Buffer bad, std::size_t size) {
            const auto original = bad;
            try {
                galaxy::compat::native_camera_animation(bad.data(), size);
            } catch (...) {
                check(bad == original, "rejected camera animation left unchanged");
                throw;
            }
        };
        for (std::size_t n = 0; n < b.size(); ++n)
            rejects([&] { convert(b, n); });
        auto bad = b;
        put(bad, 28, 0x60000000);
        rejects([&] { convert(bad, bad.size()); });
        bad = b;
        put(bad, 36, 0xffffffff);
        rejects([&] { convert(bad, bad.size()); });
        bad = b;
        put(bad, 32 + source.be32(28) + 4, 0x7fc00000);
        rejects([&] { convert(bad, bad.size()); });
        check(heap->getTotalFreeSize() == before, "camera conversion allocates nothing from game heaps");
    }
}
void corpus(const char *root, JKRHeap *heap) {
    unsigned archives = 0, animations = 0;
    std::size_t total = 0;
    for (const auto &path : std::filesystem::recursive_directory_iterator(root)) {
        if (path.path().extension() != ".arc")
            continue;
        std::ifstream file(path.path(), std::ios::binary);
        Buffer raw{std::istreambuf_iterator<char>(file), {}};
        galaxy::assets::Bytes bytes(std::move(raw));
        if (galaxy::assets::is_yaz0(bytes))
            bytes = galaxy::assets::decompress_yaz0(bytes, 32 * 1024 * 1024);
        if (bytes.size() < 4 || bytes.be32(0) != 0x52415243) continue;
        galaxy::assets::RarcArchive archive(std::move(bytes));
        ++archives;
        for (unsigned i = 0; i < archive.entries().size(); ++i) {
            if (archive.entries()[i].is_directory())
                continue;
            auto data = archive.file(i);
            if (data.size() < 32)
                continue;
            const ByteView source(data);
            if (source.be32(0) != 0x414e444f)
                continue;
            Buffer file(source.data(), source.data() + source.size());
            auto *native = galaxy::compat::native_camera_animation(file.data(), file.size());
            native_fields(source, native);
            const auto frames = galaxy::compat::native_camera_animation_frames(source);
            for (float time : {0.f, (frames - 1) * .5f, float(frames - 1)}) {
                std::array<float, 8> values;
                sample(source, native, time, values);
            }
            ++animations;
            total += source.size();
            std::printf("CAMERA archive=%s name=%.*s frames=%u bytes=%zu\n", path.path().filename().string().c_str(),
                        int(archive.entry_name(i).size()), archive.entry_name(i).data(), frames, source.size());
        }
    }
    std::printf("CAMERA_CORPUS archives=%u animations=%u bytes=%zu\n", archives, animations, total);
}
} // namespace
int main(int argc, char **argv) {
    try {
        alignas(64) static std::array<u8, 8 << 20> arena;
        check(galaxy::compat::configure_heap_arena(arena.data(), arena.size()), "camera test arena");
        auto *heap = JKRExpHeap::createRoot(1, false);
        check(heap, "camera test heap");
        fixtures(heap);
        if (argc == 2)
            corpus(argv[1], heap);
        heap->destroy();
        check(galaxy::compat::reset_heap_arena_configuration(), "camera heap shutdown");
        std::puts("native camera animation contracts passed");
    } catch (const std::exception &e) {
        std::fprintf(stderr, "camera animation: %s\n", e.what());
        return 1;
    }
}
