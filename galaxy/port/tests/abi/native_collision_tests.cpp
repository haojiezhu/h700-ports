#include "../assets/kcl_fixture.hpp"
#include "assets/kcl.hpp"
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include "game/native_collision.hpp"
#include "compat/native_heap.hpp"
#include <Game/Camera/CameraPolygonCodeUtil.hpp>
#include <Game/Map/CollisionCode.hpp>
#include <Game/Map/CollisionDirector.hpp>
#include <Game/Map/KCollision.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#undef gx

namespace {
void require(bool value, const char *reason) {
    if (!value)
        throw std::runtime_error(reason);
}
}
// Geometry-only tests have no scene camera; an unexpected dependency must fail.
namespace MR {
CollisionDirector *getCollisionDirector() { std::abort(); }
void registerCameraCode(u32) { std::abort(); }
}
u32 CollisionCode::getCameraID(const JMapInfoIter &) { std::abort(); }
namespace {
void query(KCollisionServer &server) {
    require(server.getTriangleNum() == 1, "explicit native triangle count");
    require(!server.calcFarthestVertexDistance() && std::abs(server.mMaxVertexDistance - 4) < 0.0001f,
            "real SDK bounds with absent attribute table");
    const auto *prism = server.getPrismData(0);
    auto p = server.getPos(prism, 1);
    require(std::abs(p.x - 4) < 0.0001f && std::abs(p.y) < 0.0001f, "first reconstructed vertex");
    p = server.getPos(prism, 2);
    require(std::abs(p.y - 4) < 0.0001f && std::abs(p.x) < 0.0001f, "second reconstructed vertex");
    Fxyz point;
    point.x = 1;
    point.y = 1;
    point.z = -.5f;
    float distance = 0;
    require(server.checkPoint(&point, 1, &distance) == prism && std::abs(distance - .5f) < 0.0001f,
            "actual collision point hit and distance");
    point.x = 5;
    point.y = 5;
    require(!server.checkPoint(&point, 1, &distance), "actual collision outside triangle");
}
void original(const collision_fixture::Buffer &bytes, JKRExpHeap *root, bool synthetic, bool branch = false) {
    const auto input = bytes;
    const auto before = root->getTotalFreeSize();
    const galaxy::assets::Kcl expected({bytes.data(), bytes.size()});
    for (unsigned pass = 0; pass < 3; ++pass) {
        auto *owner = JKRExpHeap::create(65536, root, false);
        require(owner, "collision resource heap");
        {
            galaxy::compat::HeapAllocationScope scope(owner);
            auto *file = galaxy::compat::load_native_collision({bytes.data(), bytes.size()}, owner);
            KCollisionServer server;
            server.init(file, nullptr);
            require(
                server.getTriangleNum() == int(expected.triangles) &&
                    (expected.positions == 0 ||
                     file->mPos[0].x ==
                         galaxy::assets::ByteView(bytes.data(), bytes.size()).be_float(expected.offsets[0])),
                "SDK native collision metadata");
            if (branch) {
                s32 shift;
                u32 x = 9, y = 9, z = 7;
                auto *list = reinterpret_cast<const u16 *>(server.searchBlock(&shift, x, y, z));
                require(shift == 4 && list[1] == 1 && list[2] == 0, "actual subdivided triangle leaf");
                x = 28;
                list = reinterpret_cast<const u16 *>(server.searchBlock(&shift, x, y, z));
                require(shift == 4 && list[1] == 0, "actual subdivided empty leaf");
            }
            if (synthetic)
                query(server);
            else {
                server.calcFarthestVertexDistance();
                require(std::isfinite(server.mMaxVertexDistance), "original SDK collision bounds finite");
            }
            for (unsigned i = 0; i < expected.triangles; ++i)
                require(server.getPrismData(i)->mPositionIndex < expected.positions,
                        "original prism indices");
        }
        const auto free = owner->getTotalFreeSize();
        bool rejected = false;
        try {
            (void)galaxy::compat::load_native_collision({bytes.data(), 55}, owner);
        } catch (const galaxy::assets::AssetError &) {
            rejected = true;
        }
        require(rejected && owner->getTotalFreeSize() == free,
                "failed native collision load releases disposer and allocation");
        owner->destroy();
        require(root->getTotalFreeSize() == before, "collision heap clear releases native payload");
    }
    require(bytes == input, "collision adapter leaves original bytes unchanged");
}
void corpus(const char *folder, JKRExpHeap *root) {
    std::size_t count = 0, triangles = 0;
    for (const auto &file : std::filesystem::directory_iterator(folder)) {
        if (file.path().extension() != ".arc")
            continue;
        std::ifstream in(file.path(), std::ios::binary);
        collision_fixture::Buffer raw(std::istreambuf_iterator<char>(in), {});
        galaxy::assets::Bytes data(std::move(raw));
        if (galaxy::assets::is_yaz0(data))
            data = galaxy::assets::decompress_yaz0(data, 32 * 1024 * 1024);
        galaxy::assets::RarcArchive archive(std::move(data));
        for (std::size_t i = 0; i < archive.entries().size(); ++i) {
            if (archive.entries()[i].is_directory() ||
                std::filesystem::path(archive.entry_name(i)).extension() != ".kcl")
                continue;
            const auto b = archive.file(i);
            collision_fixture::Buffer bytes(b.data(), b.data() + b.size());
            try {
                original(bytes, root, false);
                const galaxy::assets::Kcl mesh({bytes.data(), bytes.size()});
                triangles += mesh.triangles;
            } catch (const std::exception &e) {
                throw std::runtime_error(file.path().filename().string() + "/" +
                                         std::string(archive.entry_name(i)) + ": " + e.what());
            }
            ++count;
        }
    }
    require(count, "original SDK collision corpus nonempty");
    std::cout << "original SDK collision meshes=" << count << " triangles=" << triangles
              << "; native bounds and three clears per mesh passed\n";
}
void generated(JKRExpHeap *root) {
    const auto before = root->getTotalFreeSize();
    {
        galaxy::compat::HeapAllocationScope scope(root);
        const auto fixture = collision_fixture::fixture();
        const galaxy::assets::Kcl parsed({fixture.data(), fixture.size()});
        const auto native = parsed.native_words();
        const auto *raw = reinterpret_cast<const u8 *>(native.data());
        std::array<TVec3f, 1> positions;
        std::array<TVec3f, 4> normals;
        std::array<KC_PrismData, 2> prisms{};
        std::memcpy(positions.data(), raw + 56, 12);
        std::memcpy(normals.data(), raw + 68, 48);
        std::memcpy(&prisms[1], raw + 116, 16);
        alignas(4) std::array<u16, 4> tree{};
        const u32 link = 0x80000002;
        std::memcpy(tree.data(), &link, 4);
        tree[2] = 1;
        KCLFile file;
        file.mPos = positions.data();
        file.mNorms = normals.data();
        file.mPrisms = prisms.data();
        file.mOctree = tree.data();
        file.mThickness = 40;
        file.mMin.set(-8, -8, -8);
        file.mXMask = file.mYMask = file.mZMask = static_cast<s32>(0xffffffe0u);
        file.mBlockWidthShift = 5;
        file.mBlockXShift = file.mBlockXYShift = -1;
        file.mTriangleNum = 1;
        KCollisionServer server;
        server.init(&file, nullptr);
        query(server);
    }
    root->freeAll();
    require(root->getTotalFreeSize() == before, "generated collision teardown");
}
}
int main(int argc, char **argv) {
    try {
        alignas(64) static std::array<u8, 8 * 1024 * 1024> arena;
        require(galaxy::compat::configure_heap_arena(arena.data(), arena.size()), "collision arena");
        auto *root = JKRExpHeap::createRoot(1, false);
        require(root, "collision root");
        original(collision_fixture::fixture(), root, true);
        original(collision_fixture::branch_fixture(), root, true, true);
        generated(root);
        for (int i = 1; i < argc; ++i) {
            if (std::filesystem::is_directory(argv[i])) {
                corpus(argv[i], root);
                continue;
            }
            std::ifstream input(argv[i], std::ios::binary);
            require(bool(input), "original collision file");
            collision_fixture::Buffer bytes(std::istreambuf_iterator<char>(input), {});
            original(bytes, root, false);
        }
        root->destroy();
        std::cout
            << "native collision SDK bounds, point queries, generated mesh and repeated disposal passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
