#include "assets/brfnt.hpp"
#include "assets/yaz0.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include "native_font_fixture.hpp"
#include <Game/System/GameSystemFontHolder.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRMemArchive.hpp>
#include <JSystem/JUtility/JUTException.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <nw4r/ut/ResFont.h>
#include <string>
#include <vector>

void JUTException::panic_f(const char*, int, const char*, ...) { std::abort(); }
namespace {
JKRMemArchive* received_font_archive = nullptr;
}
namespace MR {
JKRMemArchive* receiveArchive(const char* path) {
    if (std::strcmp(path, "/LayoutData/Font.arc") || !received_font_archive)
        std::abort();
    return received_font_archive;
}
void getMountedArchiveAndHeap(const char*, JKRArchive**, JKRHeap**) {
    throw std::runtime_error("embedded archive loader outside font fixture");
}
void* decompressFileFromArchive(JKRArchive*, const char*, JKRHeap*, int, u32*) {
    throw std::runtime_error("embedded decompression outside font fixture");
}
} // namespace MR
namespace {
using Buffer = std::vector<u8>;
void require(bool value, const char* reason) {
    if (!value) {
        std::fprintf(stderr, "Font test failed: %s\n", reason);
        std::abort();
    }
}
using namespace font_fixture;
void lookup(nw4r::ut::ResFont& font, const u8* source) {
    require(font.GetType() == nw4r::ut::Font::TYPE_RESOURCE && font.GetEncoding() == nw4r::ut::FONT_ENCODING_UTF16,
            "native type and UTF16 reader");
    require(font.GetWidth() == 3 && font.GetHeight() == 4 && font.GetAscent() == 3 && font.GetDescent() == 1,
            "FINF dimensions");
    require(font.GetCellWidth() == 3 && font.GetCellHeight() == 3 && font.GetBaselinePos() == 2 &&
                font.GetLineFeed() == 8,
            "TGLP metrics");
    require(font.FindGlyphIndex('A') == 0 && font.FindGlyphIndex('B') == 1, "direct map endpoints");
    require(font.FindGlyphIndex('C') == 4 && font.FindGlyphIndex('D') == 0xffff && font.FindGlyphIndex('E') == 5,
            "table map and missing marker");
    require(font.FindGlyphIndex('?') == 2 && font.FindGlyphIndex(0x100) == 3 && font.FindGlyphIndex(0xffff) == 7,
            "scan map first, middle and last");
    require(!font.HasGlyph(0x101) && !font.HasGlyph('D') && font.GetGlyphIndex('D') == 2,
            "missing character alternate");
    require(font.GetCharWidths('?').left == -2 && font.GetCharWidth('?') == 2 && font.GetCharWidth(0xffff) == 5,
            "signed widths and default range gap");
    nw4r::ut::Glyph glyph{};
    font.GetGlyph(&glyph, 'A');
    require(glyph.pTexture == source + 96 && glyph.cellX == 1 && glyph.cellY == 1 && glyph.widths.left == -1,
            "first sheet original payload and glyph metrics");
    font.GetGlyph(&glyph, 'E');
    require(glyph.pTexture == source + 128 && glyph.cellX == 5 && glyph.cellY == 1 && glyph.texWidth == 8 &&
                glyph.texHeight == 8 && glyph.height == 3,
            "second sheet glyph location");
    font.GetGlyph(&glyph, 0xffff);
    require(glyph.cellX == 5 && glyph.cellY == 5 && glyph.texFormat == GX_TF_I4, "last valid cell and GX format");
    auto reader = font.GetCharStrmReader();
    const PetariChar16 text[] = {u'A', 0x100, 0};
    reader.Set(text);
    require(reader.Next() == 'A' && reader.Next() == 0x100 && reader.Next() == 0, "actual native16 character reader");
}
void semantics(JKRExpHeap* root) {
    auto b = fixture();
    const auto original = b;
    Buffer unaligned(b.size() + 1);
    std::copy(b.begin(), b.end(), unaligned.begin() + 1);
    nw4r::ut::ResFont font;
    require(!font.SetResource(reinterpret_cast<void*>(1)), "unknown legacy pointer fails without reading it");
    require(font.SetResource(unaligned.data() + 1, b.size()), "bounded unaligned resource");
    lookup(font, unaligned.data() + 1);
    require(!font.SetResource(b.data(), b.size()), "second attachment rejected");
    nw4r::ut::ResFont copied = font, assigned;
    assigned = font;
    require(copied.mFontInfo == font.mFontInfo && assigned.mFontInfo == font.mFontInfo,
            "ordinary C++ copies share native metadata");
    copied.SetLineFeed(-2);
    copied.SetDefaultCharWidths({-3, 2, -4});
    require(copied.SetAlternateChar('B'), "alternate setter");
    require(font.GetLineFeed() == -2 && assigned.GetCharWidth(0xffff) == -4 && font.GetGlyphIndex('D') == 1,
            "copied setters address shared live FINF");
    nw4r::ut::ResFont independent;
    require(independent.SetResource(unaligned.data() + 1, b.size()) && independent.mFontInfo != font.mFontInfo,
            "independent attaches own metadata");
    require(independent.GetLineFeed() == 8 && independent.GetGlyphIndex('D') == 2, "independent mutable metadata");
    require(!copied.SetAlternateChar(0x101) && copied.GetGlyphIndex('D') == 1,
            "missing alternate leaves previous value");
    font.RemoveResource();
    require(font.IsManaging(nullptr) && !font.mFontInfo && copied.GetCharWidth('A') == 3,
            "removing original retains copied metadata");
    assigned.RemoveResource();
    copied.RemoveResource();
    independent.RemoveResource();
    require(std::equal(original.begin(), original.end(), unaligned.begin() + 1),
            "source bytes never relocated or modified");
    require(font.SetResource(b.data(), b.size()), "reattach after remove");
    font.RemoveResource();
    auto* owner = JKRExpHeap::create(1024 * 1024, root, false);
    auto* temporary = JKRExpHeap::create(1024 * 1024, root, false);
    require(owner && temporary, "source and temporary heaps");
    auto* raw = static_cast<u8*>(owner->alloc(b.size(), 32));
    std::memcpy(raw, b.data(), b.size());
    const auto free_with_source = owner->getTotalFreeSize();
    temporary->becomeCurrentHeap();
    require(font.SetResource(raw) && JKRHeap::findFromRoot(font.mFontInfo) == owner,
            "legacy exact allocation bounds and source heap metadata");
    copied = font;
    font.RemoveResource();
    root->becomeCurrentHeap();
    temporary->destroy();
    lookup(copied, raw);
    copied.RemoveResource();
    require(owner->getTotalFreeSize() == free_with_source && owner->check(),
            "last copy releases all metadata to source heap");
    owner->free(raw);
    owner->destroy();
}
void malformed() {
    const auto good = fixture();
    for (std::size_t size = 0; size < good.size(); ++size) {
        nw4r::ut::ResFont font;
        require(!font.SetResource(const_cast<u8*>(good.data()), size) && font.IsManaging(nullptr),
                "truncated span rejected without attachment");
    }
    const auto reject = [&](Buffer b, const char* reason) {
        nw4r::ut::ResFont font;
        require(!font.SetResource(b.data(), b.size()) && !font.mFontInfo && font.IsManaging(nullptr), reason);
    };
    auto b = good;
    b[3] = 'U';
    reject(b, "relocated RFNU unsupported");
    b = good;
    put16(b, 6, 0x102);
    reject(b, "uninspected version rejected");
    b = good;
    put32(b, 8, b.size() + 1);
    reject(b, "file extent exceeds physical resource");
    b = good;
    put16(b, 14, 7);
    reject(b, "section count overrun");
    b = good;
    put32(b, 20, 0xfffffffcu);
    reject(b, "section extent overrun");
    b = good;
    put32(b, 32, 48);
    reject(b, "link to section header rejected");
    b = good;
    put32(b, 172, 168);
    reject(b, "cyclic width chain");
    b = good;
    put32(b, 264, 204);
    reject(b, "cyclic map chain");
    b = good;
    put32(b, 40, 228);
    reject(b, "unlinked map rejected");
    b = good;
    put16(b, 68, 0);
    reject(b, "zero grid avoids glyph division by zero");
    b = good;
    put16(b, 72, 7);
    reject(b, "glyph cells exceed sheet");
    b = good;
    put32(b, 60, 31);
    reject(b, "wrong tiled sheet extent");
    b = good;
    put32(b, 76, 100);
    reject(b, "sheet payload extends beyond section");
    b = good;
    put16(b, 66, 6);
    reject(b, "unimplemented sheet format explicit failure");
    b = good;
    put16(b, 26, 8);
    reject(b, "alternate outside capacity");
    b = good;
    put16(b, 170, 8);
    reject(b, "width range outside capacity");
    b = good;
    put16(b, 216, 7);
    reject(b, "direct range exceeds capacity");
    b = good;
    put16(b, 240, 8);
    reject(b, "table index exceeds capacity");
    b = good;
    put16(b, 274, '?');
    reject(b, "duplicate or unsorted scan codes");
    b = good;
    put16(b, 268, 4);
    reject(b, "scan count exceeds section");
    b = good;
    put16(b, 260, 3);
    reject(b, "unknown mapping method");
    b = good;
    put16(b, 262, 1);
    reject(b, "unsupported reserved map flags");
    b = good;
    b[177] = 255;
    reject(b, "glyph width exceeds sheet edge");
    b = good;
    b[29] = 4;
    reject(b, "default width exceeds final sheet column");
    b = good;
    b[44] = 0;
    reject(b, "zero font metrics");
    b = good;
    b[31] = 4;
    reject(b, "unknown encoding");
    b = good;
    put16(b, 268, 0);
    put32(b, 252, 24);
    b.resize(272);
    put32(b, 8, b.size());
    nw4r::ut::ResFont empty_scan;
    require(empty_scan.SetResource(b.data(), b.size()) && !empty_scan.HasGlyph('?'),
            "empty scan uses bounded half-open search");
    auto signed_data = good;
    signed_data[25] = 254;
    signed_data[58] = 255;
    signed_data[178] = 253;
    nw4r::ut::ResFont signed_font;
    require(signed_font.SetResource(signed_data.data(), signed_data.size()) && signed_font.GetLineFeed() == -2 &&
                signed_font.GetBaselinePos() == -1 && signed_font.GetCharWidth('A') == -3,
            "serialized signed metrics");
}
// Independent disk oracle uses a linear scan for sparse maps, never native
// structs.
u16 disk_index(const Buffer& data, u16 code) {
    auto at = read32(data.data() + 40);
    while (at) {
        const auto* p = data.data() + at;
        const auto begin = read16(p), end = read16(p + 2), method = read16(p + 4);
        if (code >= begin && code <= end) {
            if (!method)
                return read16(p + 12) + code - begin;
            if (method == 1)
                return read16(p + 12 + 2 * (code - begin));
            for (unsigned n = 0; n < read16(p + 12); ++n)
                if (read16(p + 14 + 4 * n) == code)
                    return read16(p + 16 + 4 * n);
            return 0xffff;
        }
        at = read32(p + 8);
    }
    return 0xffff;
}
void archive_corpus(JKRExpHeap* heap, const char* path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    require(bool(file), "open original font archive");
    const auto size = file.tellg();
    require(size > 0, "font archive size");
    Buffer raw(static_cast<std::size_t>(size));
    file.seekg(0);
    require(bool(file.read(reinterpret_cast<char*>(raw.data()), raw.size())), "font archive bytes");
    galaxy::assets::Bytes source(std::move(raw));
    if (galaxy::assets::is_yaz0(source))
        source = galaxy::assets::decompress_yaz0(source, galaxy::compat::native_archive_byte_limit);
    const auto before = heap->getTotalFreeSize();
    auto* archive = new (heap, 0) JKRMemArchive;
    require(archive->mountFixed(const_cast<u8*>(source.data()), source.size(), JKR_MEM_BREAK_FLAG_0),
            "actual font archive mount");
    const char* names[] = {"/MessageFont26.brfnt", "/PictureFont.brfnt", "/MenuFont64.brfnt", "/NumberFont.brfnt",
                           "/CinemaFont26.brfnt"};
    for (const char* name : names) {
        void* resource = archive->getResource(name);
        require(resource &&
                    galaxy::compat::resolve_native_resource_size(resource) == u32(archive->getResSize(resource)),
                "actual member resolver exact extent");
        nw4r::ut::ResFont font;
        require(font.SetResource(resource) && JKRHeap::findFromRoot(font.mFontInfo) == heap,
                "archive member attachment and owning heap");
        nw4r::ut::Glyph glyph{};
        font.GetGlyph(&glyph, '?');
        require(static_cast<u8*>(glyph.pTexture) >= static_cast<u8*>(resource) &&
                    static_cast<u8*>(glyph.pTexture) < static_cast<u8*>(resource) + archive->getResSize(resource),
                "actual member sheet borrow");
    }
    received_font_archive = archive;
    const auto with_resources = heap->getTotalFreeSize();
    {
        GameSystemFontHolder holder;
        holder.createFontFromFile();
        require(holder.getMessageFont() == holder.mMessageFont && holder.mPictureFont && holder.mMenuFont &&
                    holder.mNumberFont && holder.mCinemaFont,
                "actual GameSystemFontHolder publishes complete font set");
        delete holder.mMessageFont;
        delete holder.mPictureFont;
        delete holder.mMenuFont;
        delete holder.mNumberFont;
        delete holder.mCinemaFont;
    }
    require(heap->getTotalFreeSize() == with_resources, "font holder metadata released before archive");
    auto* picture = static_cast<u8*>(archive->getResource("/PictureFont.brfnt"));
    picture[0] = 'X';
    {
        GameSystemFontHolder holder;
        bool rejected = false;
        try {
            holder.createFontFromFile();
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        require(rejected && !holder.mMessageFont && !holder.mPictureFont && heap->getTotalFreeSize() == with_resources,
                "invalid second font fails before publishing and frees prior attachments");
    }
    picture[0] = 'R';
    received_font_archive = nullptr;
    archive->unmount();
    require(heap->getTotalFreeSize() == before && heap->check(), "font detachment precedes archive source release");
    std::puts("Original Font.arc: all five resources through actual JKR archive "
              "resolver passed");
}
void corpus(JKRExpHeap* heap, int count, char** paths) {
    for (int f = 0; f < count; ++f) {
        std::ifstream file(paths[f], std::ios::binary | std::ios::ate);
        require(bool(file), "open original corpus font");
        const auto size = file.tellg();
        require(size > 0, "corpus size");
        Buffer original(static_cast<std::size_t>(size));
        file.seekg(0);
        require(bool(file.read(reinterpret_cast<char*>(original.data()), original.size())), "read original corpus");
        auto* source = static_cast<u8*>(heap->alloc(original.size(), 32));
        require(source, "corpus source allocation");
        std::memcpy(source, original.data(), original.size());
        const auto before = heap->getTotalFreeSize();
        {
            nw4r::ut::ResFont font;
            require(font.SetResource(source), "actual legacy attachment of original font with resolved bounds");
            const auto metadata = before - heap->getTotalFreeSize();
            require(metadata < original.size() / 4, "metadata does not copy glyph sheets");
            const auto sheet_at = read32(original.data() + 76), sheet_size = read32(original.data() + 60);
            const auto sheets = read16(original.data() + 64);
            require(font.GetWidth() == original[45] && font.GetHeight() == original[44] &&
                        font.GetAscent() == original[46],
                    "original FINF metrics");
            unsigned mapped = 0;
            for (unsigned c = 0; c <= 0xffff; ++c) {
                const auto expected = disk_index(original, c);
                require(font.FindGlyphIndex(c) == expected && font.HasGlyph(c) == (expected != 0xffff),
                        "all original mapping codes");
                nw4r::ut::Glyph glyph{};
                font.GetGlyph(&glyph, c);
                const auto* image = static_cast<const u8*>(glyph.pTexture);
                require(image >= source + sheet_at && image < source + sheet_at + sheets * sheet_size &&
                            (image - source - sheet_at) % sheet_size == 0,
                        "all glyphs borrow complete original sheets");
                require(glyph.cellX + glyph.widths.glyphWidth <= glyph.texWidth &&
                            glyph.cellY + glyph.height <= glyph.texHeight,
                        "original glyph rectangles bounded");
                if (expected != 0xffff)
                    ++mapped;
            }
            require(!std::memcmp(source, original.data(), original.size()), "original corpus bytes unchanged");
            std::printf("font %s bytes=%zu metadata=%u mapped=%u sheets=%u\n", paths[f], original.size(), metadata,
                        mapped, sheets);
        }
        require(heap->getTotalFreeSize() == before, "corpus destructor returns metadata");
        heap->free(source);
    }
}
} // namespace
int main(int argc, char** argv) {
    alignas(64) static std::array<u8, 32 * 1024 * 1024> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(), arena.size()), "configure heap arena");
    auto* heap = JKRExpHeap::createRoot(arena.size(), false);
    require(heap, "root heap");
    JKRFileLoader::initializeVolumeList();
    semantics(heap);
    malformed();
    if (argc == 3 && !std::strcmp(argv[1], "--archive"))
        archive_corpus(heap, argv[2]);
    else if (argc > 1)
        corpus(heap, argc - 1, argv + 1);
    heap->destroy();
    std::puts("Native font actual nw4r lookup, ownership, malformed and corpus "
              "tests passed");
}
