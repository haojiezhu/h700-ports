#include "assets/bcsv.hpp"
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace galaxy::assets;
using Buffer = std::vector<std::uint8_t>;

namespace {
unsigned checks = 0;
void require(bool value, const char* message) {
    ++checks;
    if (!value) throw std::runtime_error(message);
}
template<class F> void rejects(F function, const char* message) {
    ++checks;
    try { function(); } catch (const AssetError&) { return; }
    throw std::runtime_error(message);
}
void put16(Buffer& data, std::size_t at, std::uint16_t value) {
    data.at(at) = value >> 8; data.at(at + 1) = value;
}
void put32(Buffer& data, std::size_t at, std::uint32_t value) {
    data.at(at) = value >> 24; data.at(at + 1) = value >> 16;
    data.at(at + 2) = value >> 8; data.at(at + 3) = value;
}
Buffer yaz(std::uint32_t size, std::initializer_list<std::uint8_t> stream) {
    Buffer data(16, 0);
    std::memcpy(data.data(), "Yaz0", 4); put32(data, 4, size);
    data.insert(data.end(), stream);
    return data;
}
Buffer table_fixture() {
    Buffer data(221, 0);
    put32(data, 0, 2); put32(data, 4, 8); put32(data, 8, 112); put32(data, 12, 48);
    const unsigned types[] = {0, 3, 4, 5, 2, 6, 1, 0};
    const unsigned offsets[] = {0, 0, 4, 6, 8, 12, 16, 0};
    const unsigned masks[] = {0xffffffff, 0xffffffff, 0xffff, 0xff, 0, 0, 0, 0x00ff0000};
    for (unsigned i = 0; i < 8; ++i) {
        const auto at = 16 + 12 * i;
        put32(data, at, 65 + i); put32(data, at + 4, masks[i]);
        put16(data, at + 8, offsets[i]); data[at + 10] = i == 7 ? 16 : 0; data[at + 11] = types[i];
    }
    put32(data, 112, 0xffffff80); put16(data, 116, 0xff80); data[118] = 0x80;
    put32(data, 120, 0xc0200000); put32(data, 124, 0);
    std::memcpy(data.data() + 128, "inline", 7);
    put32(data, 160, 0x00010203); put16(data, 164, 0x1234); data[166] = 0x7f;
    put32(data, 168, 0x3f800000); put32(data, 172, 6);
    std::memcpy(data.data() + 176, "other", 6);
    std::memcpy(data.data() + 208, "hello\0second", 13);
    return data;
}
Buffer archive_fixture() {
    Buffer data(0x124, 0);
    std::memcpy(data.data(), "RARC", 4);
    put32(data, 4, data.size()); put32(data, 8, 0x20); put32(data, 12, 0x100);
    put32(data, 16, 4); put32(data, 20, 4);
    put32(data, 0x20, 2); put32(data, 0x24, 0x20); put32(data, 0x28, 7);
    put32(data, 0x2c, 0x40); put32(data, 0x30, 35); put32(data, 0x34, 0xcc);
    std::memcpy(data.data() + 0x40, "ROOT", 4);
    put32(data, 0x44, 0); put16(data, 0x48, 4526); put16(data, 0x4a, 4); put32(data, 0x4c, 0);
    std::memcpy(data.data() + 0x50, "SUB ", 4);
    put32(data, 0x54, 20); put16(data, 0x58, 1484); put16(data, 0x5a, 3); put32(data, 0x5c, 4);
    const auto entry = [&](unsigned i, unsigned hash, unsigned name, unsigned flags, unsigned offset, unsigned size) {
        const auto at = 0x60 + 20 * i;
        put16(data, at, flags == 2 ? 0xffff : i); put16(data, at + 2, hash);
        put32(data, at + 4, (flags << 24) | name); put32(data, at + 8, offset); put32(data, at + 12, size);
        put32(data, at + 16, 0xdeadbeef); // Disk cache slot must never become a native pointer.
    };
    entry(0, 46, 5, 2, 0, 16); entry(1, 184, 7, 2, 0xffffffff, 16);
    entry(2, 36707, 10, 0x11, 0, 4); entry(3, 1484, 20, 2, 1, 16);
    entry(4, 46, 5, 2, 1, 16); entry(5, 184, 7, 2, 0, 16);
    entry(6, 33708, 24, 0x11, 0, 4);
    std::memcpy(data.data() + 0xec, "root\0.\0..\0hello.bin\0sub\0table.bcsv", 35);
    data[0x120] = 0xde; data[0x121] = 0xad; data[0x122] = 0xbe; data[0x123] = 0xef;
    return data;
}
void bytes_tests() {
    const Bytes bytes({0xa5, 0x12, 0x34, 0xc0, 0x20, 0, 0, 'x', 0});
    require(bytes.be16(1) == 0x1234, "unaligned big-endian halfword");
    require(bytes.be32(3) == 0xc0200000, "unaligned big-endian word");
    require(bytes.be_float(3) == -2.5f, "big-endian IEEE float");
    require(bytes.cstring(7, 2) == "x", "bounded string");
    rejects([&] { bytes.be32(6); }, "word overrun");
    rejects([&] { bytes.subview(10, 0); }, "slice offset overrun");
    rejects([&] { bytes.subview(1, std::numeric_limits<std::size_t>::max()); }, "slice count overflow");
    rejects([&] { bytes.cstring(7, 1); }, "unterminated bounded string");
    rejects([&] { Bytes{}.cstring(0, 0); }, "empty bounded string");
    rejects([&] { checked_add(std::numeric_limits<std::size_t>::max(), 1); }, "offset wrap");
    rejects([&] { checked_multiply(std::numeric_limits<std::size_t>::max(), 2); }, "count wrap");
    require(checked_multiply(0, std::numeric_limits<std::size_t>::max()) == 0, "zero count");
    const auto retained = [] { return Bytes({1, 2, 3}).subview(1, 2); }();
    require(retained.be16(0) == 0x0203, "slice owns backing after original destruction");
    auto original = Buffer{5}; const auto copied = Bytes::copy(original.data(), 1); original[0] = 7;
    require(copied.u8(0) == 5, "copy does not borrow caller memory");
    rejects([] { Bytes::copy(nullptr, 1); }, "null copy");
    require(Bytes::copy(nullptr, 0).size() == 0, "empty null copy");
}
void yaz0_tests() {
    const auto literal = yaz(3, {0xe0, 'a', 'b', 'c'});
    require(decompress_yaz0(Bytes(literal), 3).be16(1) == 0x6263, "literal stream");
    std::uint8_t direct[] = {0xa5,0xa5,0xa5,0xa5,0xa5};
    require(yaz0_decoded_size(ByteView(literal.data(), literal.size())) == 3, "bounded Yaz0 declared size");
    require(decompress_yaz0_into(ByteView(literal.data(), literal.size()), direct + 1, 3) == 3 &&
            direct[0] == 0xa5 && direct[4] == 0xa5 && !std::memcmp(direct + 1, "abc", 3), "direct output decoder and canaries");
    rejects([&] { decompress_yaz0_into(ByteView(literal.data(), literal.size()), direct + 1, 2); }, "direct output capacity");
    rejects([&] { decompress_yaz0_into(ByteView(literal.data(), literal.size()), nullptr, 3); }, "direct output null pointer");
    const auto repeat = yaz(7, {0xe0, 'a', 'b', 'c', 0x20, 0x02});
    const auto result = decompress_yaz0(Bytes(repeat), 7);
    require(std::memcmp(result.data(), "abcabca", 7) == 0, "overlapping short back-reference");
    const auto long_run = decompress_yaz0(Bytes(yaz(274, {0x80, 'x', 0, 0, 0xff})), 274);
    require(std::all_of(long_run.data(), long_run.data() + 274, [](auto c) { return c == 'x'; }), "maximum long overlapping run");
    require(decompress_yaz0(Bytes(yaz(3, {0x80, 'x', 0xf0, 0})), 3).size() == 3, "last run stops at declared size");
    require(decompress_yaz0(Bytes(yaz(0, {})), 0).size() == 0, "empty stream");
    auto distant = yaz(4099, {});
    for (unsigned group = 0; group < 512; ++group) {
        distant.push_back(0xff);
        for (unsigned i = 0; i < 8; ++i) distant.push_back(static_cast<std::uint8_t>(group * 8 + i));
    }
    distant.insert(distant.end(), {0, 0x1f, 0xff});
    const auto distance_limit = decompress_yaz0(Bytes(distant), 4099);
    require(distance_limit.u8(4096) == 0 && distance_limit.u8(4098) == 2, "maximum 4096-byte back-reference distance");

    for (std::size_t n = 0; n < repeat.size(); ++n)
        rejects([&] { decompress_yaz0(Bytes(Buffer(repeat.begin(), repeat.begin() + n)), 7); }, "truncated Yaz0");
    rejects([&] { decompress_yaz0(Bytes(literal), 2); }, "caller output cap");
    rejects([] { decompress_yaz0(Bytes(yaz(1, {0, 0x10, 0})), 1); }, "back-reference before output");
    rejects([] { decompress_yaz0(Bytes(yaz(4, {0x80, 'a', 0x10, 1})), 4); }, "distance exceeds produced output");
    rejects([] { auto bad = yaz(0xffffffff, {}); decompress_yaz0(Bytes(bad), 1024); }, "huge declared output rejected before allocation");
    auto bad = literal; bad[0] = 'X';
    rejects([&] { decompress_yaz0(Bytes(bad), 3); }, "bad Yaz0 magic");
    require(!is_yaz0(Bytes({0x59})), "short magic probe");
}
void rarc_tests() {
    const auto data = archive_fixture();
    const RarcArchive archive{Bytes(data)};
    require(archive.directories().size() == 2 && archive.entries().size() == 7, "archive tables");
    require(archive.directory_name(0) == "root", "root name");
    require(archive.find("/HELLO.BIN") == 2, "query ASCII folding");
    require(archive.find("sub/../hello.bin") == 2, "relative directory traversal");
    require(archive.find("sub/./TABLE.BCSV") == 6, "dot directory traversal");
    require(!archive.find("../hello.bin") && !archive.find("hello.bin/x") && !archive.find("sub//table.bcsv"), "invalid paths");
    const auto retained = [] { return RarcArchive(Bytes(archive_fixture())).file(2); }();
    require(retained.be32(0) == 0xdeadbeef, "file slice retains backing; disk cache ignored");
    rejects([&] { archive.file(0); }, "directory is not a file");
    rejects([&] { archive.file(7); }, "file index bound");
    rejects([&] { archive.entry_name(7); }, "name index bound");
    for (std::size_t n = 0; n < data.size(); ++n)
        rejects([&] { RarcArchive ignored{Bytes(Buffer(data.begin(), data.begin() + n))}; }, "truncated RARC");
    auto bad = data; put32(bad, 0x24, 0xffffffff);
    rejects([&] { RarcArchive ignored{Bytes(bad)}; }, "directory table offset");
    bad = data; put32(bad, 0x28, 0xffffffff);
    rejects([&] { RarcArchive ignored{Bytes(bad)}; }, "entry count outside source");
    bad = data; put32(bad, 0x4c, 0xffffffff);
    rejects([&] { RarcArchive ignored{Bytes(bad)}; }, "directory entry index");
    bad = data; put32(bad, 0x60 + 2 * 20 + 8, 0xffffffff);
    rejects([&] { RarcArchive ignored{Bytes(bad)}; }, "file offset wrap");
    bad = data; put32(bad, 0x60 + 3 * 20 + 8, 2);
    rejects([&] { RarcArchive ignored{Bytes(bad)}; }, "child directory index");
    bad = data; put32(bad, 0x60 + 2 * 20 + 4, 0x11000023);
    rejects([&] { RarcArchive ignored{Bytes(bad)}; }, "name outside string table");
    bad = data; bad[0x10e] = 'x';
    rejects([&] { RarcArchive ignored{Bytes(bad)}; }, "unterminated archive name");
    bad = data; bad[0xf6] = 'H';
    require(!RarcArchive(Bytes(bad)).find("hello.bin"), "stored names retain Petari case semantics");
    bad = data; put16(bad, 0x60 + 2 * 20 + 2, 0);
    require(!RarcArchive(Bytes(bad)).find("hello.bin"), "lookup checks stored name hash");
    bad = data; bad[0xf6] = 0x80; put16(bad, 0x60 + 2 * 20 + 2, 21883);
    require(RarcArchive(Bytes(bad)).find(std::string_view("\x80" "ello.bin", 9)) == 2, "high-bit archive bytes remain unchanged with signed target hash");

    bad = data; bad.push_back(0x12);
    require(RarcArchive(Bytes(bad)).file(2).size() == 4, "declared archive excludes outer padding");
}
void bcsv_tests() {
    const auto data = table_fixture();
    const BcsvTable table{Bytes(data)};
    require(table.row_count() == 2 && table.fields().size() == 8 && table.row_size() == 48, "BCSV layout");
    require(BcsvTable::hash_name(std::string_view("\x80\xff", 2)) == 0xfffff07fu, "signed-byte original compiler hash");
    require(BcsvTable::hash_name("abc") == 96354 && table.find_field("A") == 0 && !table.find_field("absent"), "JMap field hash");
    require(table.unsigned_value(0, 0) == 0xffffff80 && table.unsigned_value(1, 1) == 66051, "both word types");
    require(table.unsigned_value(1, 2) == 0x1234 && table.unsigned_value(1, 3) == 127, "short and byte");
    require(table.unsigned_value(0, 7) == 255 && table.unsigned_value(1, 7) == 1, "mask and shift");
    require(table.signed_value(0, 0) == -128 && table.signed_value(0, 2) == -128 && table.signed_value(0, 3) == -128, "signed extension by disk width");
    require(table.float_value(0, 4) == -2.5f && table.float_value(1, 4) == 1.0f, "typed float");
    require(table.string_value(0, 5) == "hello" && table.string_value(1, 5) == "second", "relative string offsets");
    require(table.string_value(0, 6) == "inline" && table.string_value(1, 6) == "other", "inline strings");
    const auto retained = [] { return BcsvTable(Bytes(table_fixture())).row_bytes(0); }();
    require(retained.be32(0) == 0xffffff80, "row slice owns backing");
    rejects([&] { table.signed_value(0, 1); }, "LONG_2 has no signed JMap interpretation");
    rejects([&] { table.signed_value(0, 7); }, "shifted signed rejected");
    rejects([&] { table.float_value(0, 0); }, "typed float mismatch");
    rejects([&] { table.string_value(0, 0); }, "typed string mismatch");
    rejects([&] { table.unsigned_value(0, 4); }, "typed integer mismatch");
    rejects([&] { table.unsigned_value(2, 0); }, "row bound");
    rejects([&] { table.unsigned_value(0, 8); }, "field bound");
    for (std::size_t n = 0; n < data.size(); ++n)
        rejects([&] { BcsvTable ignored{Bytes(Buffer(data.begin(), data.begin() + n))}; }, "truncated BCSV");
    auto bad = data; put32(bad, 0, 0xffffffff);
    rejects([&] { BcsvTable ignored{Bytes(bad)}; }, "negative row count");
    bad = data; put32(bad, 4, 0x7fffffff);
    rejects([&] { BcsvTable ignored{Bytes(bad)}; }, "huge field count");
    bad = data; put32(bad, 12, 0xffffffff);
    rejects([&] { BcsvTable ignored{Bytes(bad)}; }, "record size bound");
    bad = data; put32(bad, 8, 16);
    rejects([&] { BcsvTable ignored{Bytes(bad)}; }, "record table overlap");
    bad = data; put16(bad, 24, 46);
    rejects([&] { BcsvTable ignored{Bytes(bad)}; }, "field crosses row end");
    bad = data; bad[26] = 32;
    rejects([&] { BcsvTable ignored{Bytes(bad)}; }, "undefined shift rejected");
    bad = data; bad[27] = 7;
    rejects([&] { BcsvTable ignored{Bytes(bad)}; }, "unknown field type");
    bad = data; put32(bad, 124, 0xffffffff);
    rejects([&] { BcsvTable ignored{Bytes(bad)}; }, "relative string wrap or overrun");
    bad = data; std::fill(bad.begin() + 128, bad.begin() + 160, 'x');
    rejects([&] { BcsvTable ignored{Bytes(bad)}; }, "inline string cannot continue into next row");
    Buffer empty(16); put32(empty, 0, 0x7fffffff); put32(empty, 8, 16);
    require(BcsvTable(Bytes(empty)).row_count() == 0x7fffffff, "empty schema has no row iteration or payload allocation");
}
} // namespace

int main() {
    try { bytes_tests(); yaz0_tests(); rarc_tests(); bcsv_tests(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    std::cout << checks << " asset checks passed\n";
}
