#include "assets/bmg.hpp"
#include "compat/message_tags.hpp"
#include <Game/NPC/TalkMessageInfo.hpp>
#include <Game/NPC/TalkNodeCtrl.hpp>
#include <Game/Screen/MessageTagSkipTagProcessor.hpp>
#include <Game/Screen/ReplaceTagProcessor.hpp>
#include <Game/System/MessageHolder.hpp>
#include <Game/Util/MessageUtil.hpp>
#include <Game/Util/StringUtil.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <nw4r/lyt/pane.h>
using namespace galaxy::assets;
void exercise_system_textbox(const PetariChar16*);
namespace {
void check(bool result) {
    if (!result) {
        std::fputs("native message check failed\n", stderr);
        std::abort();
    }
}
template <class F> void rejects(F action) {
    bool rejected = false;
    try {
        action();
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    check(rejected);
}
void put16(std::vector<std::uint8_t>& out, std::size_t at, unsigned value) {
    out.at(at) = value >> 8;
    out.at(at + 1) = value;
}
void put32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
    put16(out, at, value >> 16);
    put16(out, at + 2, value);
}
std::uint32_t hash(const char* s) {
    std::uint32_t v = 0;
    while (*s)
        v = v * 31 + *s++;
    return v;
}
std::vector<std::uint8_t> ids() {
    std::vector<std::uint8_t> b(54);
    put32(b, 0, 1);
    put32(b, 4, 2);
    put32(b, 8, 40);
    put32(b, 12, 8);
    put32(b, 16, hash("MessageId"));
    put32(b, 20, 0xffffffff);
    b[27] = 6;
    put32(b, 28, hash("Index"));
    put32(b, 32, 0xffffffff);
    put16(b, 36, 4);
    std::memcpy(b.data() + 48, "Entry", 6);
    return b;
}
std::vector<std::uint8_t> fixture(const std::vector<PetariChar16>& text, bool flow = false, bool padded = false) {
    const auto dat_size = (8 + text.size() * 2 + 31) / 32 * 32;
    const auto prefix = 64 + dat_size;
    std::vector<std::uint8_t> b(prefix + (flow ? 64 + (padded ? 32 : 24) : 0));
    std::memcpy(b.data(), "MESGbmg1", 8);
    put32(b, 8, prefix);
    put32(b, 12, flow ? 4 : 2);
    b[16] = 2;
    std::memcpy(b.data() + 32, "INF1", 4);
    put32(b, 36, 32);
    put16(b, 40, 1);
    put16(b, 42, 12);
    put16(b, 44, 1);
    put32(b, 48, 2);
    put16(b, 52, 0x1234);
    for (int i = 0; i < 6; ++i)
        b[54 + i] = i + 1;
    std::memcpy(b.data() + 64, "DAT1", 4);
    put32(b, 68, dat_size);
    for (std::size_t i = 0; i < text.size(); ++i)
        put16(b, 72 + i * 2, text[i]);
    if (flow) {
        std::memcpy(b.data() + prefix, "FLW1", 4);
        put32(b, prefix + 4, 64);
        put16(b, prefix + 8, 3);
        put16(b, prefix + 10, 2);
        b[prefix + 16] = 1;
        put16(b, prefix + 20, 1);
        b[prefix + 24] = 2;
        put16(b, prefix + 28, 0x1234);
        put16(b, prefix + 30, 0);
        b[prefix + 32] = 3;
        put16(b, prefix + 34, 1);
        put32(b, prefix + 36, 0x11223344);
        put16(b, prefix + 40, 2);
        put16(b, prefix + 42, 0xffff);
        std::memcpy(b.data() + prefix + 64, "FLI1", 4);
        put32(b, prefix + 68, 32);
        put16(b, prefix + 72, 1);
        b[prefix + 74] = 8;
    }
    return b;
}
std::vector<std::uint8_t> read(const char* path) {
    std::ifstream in(path, std::ios::binary);
    check(bool(in));
    return {std::istreambuf_iterator<char>(in), {}};
}
u32 arguments(PetariChar16* output, const PetariChar16* format, ...) {
    va_list args;
    va_start(args, format);
    auto result = ReplaceTagProcessor::ReplaceArgs(output, format, args);
    va_end(args);
    return result;
}
void corpus(int argc, char** argv) {
    std::size_t files = 0, messages = 0;
    check(argc % 2 == 1);
    for (int file = 1; file < argc; file += 2) {
        auto b = read(argv[file]), i = read(argv[file + 1]);
        BmgFile decoded{Bytes(b), Bytes(i)};
        MessageData actual(b.data(), b.size(), i.data(), i.size());
        std::fill(b.begin(), b.end(), 0);
        std::fill(i.begin(), i.end(), 0);
        for (const auto& id : decoded.identifiers()) {
            TalkMessageInfo info;
            check(actual.getMessageDirect(&info, id.first.c_str()));
            const auto* text = reinterpret_cast<const PetariChar16*>(info._0);
            const auto& record = decoded.messages()[id.second];
            check(std::memcmp(text, decoded.text(id.second), (record.units + 1) * 2) == 0);
            check(info.mCameraSetID == record.camera);
            std::size_t at = 0;
            while (at < record.units) {
                if (text[at] != 0x1a) {
                    ++at;
                    continue;
                }
                MessageEditorMessageTag tag(text + at + 1);
                const auto bytes = tag.getTagLength() + 2;
                check(bytes / 2 + at <= record.units);
                for (int n = 0; n < tag.getParamLength(); ++n)
                    check(tag.getParam8(n) == galaxy::text::tag_byte(text + at + 1, n + 4));
                if (tag.isGroupTagId(255, 2)) {
                    PetariChar16 ruby[32];
                    const auto count = (tag.getParamLength() - 2) / 2;
                    tag.copyParamText(ruby, 32, 1, count);
                    check(ruby[count] == 0);
                }
                at += bytes / 2;
            }
            if (decoded.nodes().empty())
                exercise_system_textbox(text);
            ++messages;
        }
        for (std::size_t n = 0; n < decoded.nodes().size(); ++n) {
            const auto& expected = decoded.nodes()[n];
            auto* node = actual.getNode(n);
            check(node && node->mNodeType == expected.type);
            check(expected.type == 3 ? node->mUnknown == expected.argument
                                     : (node->mNextIdx == expected.next && node->mNextGroup == expected.next_group));
        }
        ++files;
    }
    check(files > 0);
    std::printf("native MessageData corpus: %zu files, %zu messages\n", files, messages);
}
} // namespace
const nw4r::ut::detail::RuntimeTypeInfo nw4r::lyt::Pane::typeInfo(nullptr);
namespace MR {
bool isPlayerLuigi() { return false; }
} // namespace MR
void exercise_textbox_lifecycle();
int main(int argc, char** argv) {
    exercise_textbox_lifecycle();
    auto i = ids();
    auto b = fixture({0, u'A', 0x00e9, 0x3042, 0xd83d, 0xde00, 0}, true);
    MessageData data(b.data(), b.size(), i.data(), i.size());
    TalkMessageInfo info;
    check(data.getMessageDirect(&info, "Entry"));
    check(petari_text_compare(reinterpret_cast<const PetariChar16*>(info._0), u"Aéあ😀") == 0);
    check(info.mCameraSetID == 0x1234 && info._6 == 1 && info.mCameraType == 2 && info.mTalkType == 3 &&
          info.mBalloonType == 4 && info._A == 5 && info._B == 6);
    check(data.getNode(1)->mNextIdx == 0x1234 && data.getNode(2)->mUnknown == 0x11223344);
    check(data.getBranchNode(0) == data.getNode(2) && !data.getBranchNode(1) && !data.getNode(65535));
    check(!data.getMessage(&info, 0, 1) && !data.findNode("Missing") && !data.getMessageDirect(&info, "Missing"));
    auto full = fixture({0, u'A', 0}, true, true);
    put32(full, 8, full.size());
    BmgFile padded{Bytes(full), Bytes(i)};
    auto invalid = b;
    invalid[16] = 1;
    rejects([&] { BmgFile f{Bytes(invalid), Bytes(i)}; });
    invalid = b;
    put32(invalid, 12, 3);
    rejects([&] { BmgFile f{Bytes(invalid), Bytes(i)}; });
    invalid = b;
    invalid[112] = 4;
    rejects([&] { BmgFile f{Bytes(invalid), Bytes(i)}; });
    auto bad_ids = i;
    put32(bad_ids, 44, 1);
    rejects([&] { BmgFile f{Bytes(b), Bytes(bad_ids)}; });
    invalid = b;
    invalid.pop_back();
    rejects([&] { BmgFile f{Bytes(invalid), Bytes(i)}; });
    invalid = b;
    invalid.push_back(0);
    rejects([&] { BmgFile f{Bytes(invalid), Bytes(i)}; });
    invalid = b;
    put32(invalid, 8, 123);
    rejects([&] { BmgFile f{Bytes(invalid), Bytes(i)}; });
    invalid = b;
    put32(invalid, 36, 0xffffffe0);
    rejects([&] { BmgFile f{Bytes(invalid), Bytes(i)}; });
    invalid = b;
    put32(invalid, 48, 1);
    rejects([&] { BmgFile f{Bytes(invalid), Bytes(i)}; });
    invalid = b;
    put16(invalid, 42, 8);
    rejects([&] { BmgFile f{Bytes(invalid), Bytes(i)}; });
    auto malformed = fixture({0, 0x1a, 0x0503, 0, 0});
    rejects([&] { BmgFile f{Bytes(malformed), Bytes(i)}; });
    malformed = fixture({0, 0x1a, 0x08ff, 0, 0x0c00, 0});
    rejects([&] { BmgFile f{Bytes(malformed), Bytes(i)}; });
    malformed = fixture({0, 0x1a, 0x0aff, 2, 0x2030, 0x8800, 0});
    rejects([&] { BmgFile f{Bytes(malformed), Bytes(i)}; });
    malformed = fixture({0, 0x1a, 0xfe03, 0, 0});
    rejects([&] { BmgFile f{Bytes(malformed), Bytes(i)}; });
    PetariChar16 picture[256]{};
    MR::addPictureFontTag(picture, '0' + 3);
    MessageEditorMessageTag tag(picture + 1);
    check(tag.getGroup() == 3 && tag.getTag() == 3 && tag.getSkipLength() == 2);
    check(MR::getStringLengthWithMessageTag(picture) == 3);
    check(MR::countMessageFigure(-2147483647 - 1) == 10);
    auto* end = MR::addNumberFontTag(picture, u"%04d", 17);
    MessageEditorMessageTag number(picture + 1);
    check(number.isGroupTagId(10, 0) && number.getTagLength() == 12 && end == picture + 7);
    check(number.getParam16(0) == u'0' && number.getParam16(3) == u'7');
    const PetariChar16 ruby[] = {0x0aff, 2, 0x0130, 0x8800};
    MessageEditorMessageTag ruby_tag(ruby);
    PetariChar16 ruby_text[2];
    ruby_tag.copyParamText(ruby_text, 2, 1, 1);
    check(ruby_tag.getParam8(0) == 1 && ruby_text[0] == 0x3088 && ruby_text[1] == 0);
    rejects([&] { ruby_tag.getParamPtr(1); });
    rejects([&] { ruby_tag.getParam32(1); });
    rejects([&] { ruby_tag.getParam16(-1); });
    const PetariChar16 plain[] = {u'A', 0};
    check(!MR::isMessageEditorNextTag(plain));
    const PetariChar16 format[] = {u'X', 0x1a, 0x0e06, 5, 0, 0, 0, 1, u'/', 0x1a, 0x0e06, 0, 0, 0, 0, 0, 0};
    check(arguments(picture, format, 7, 42) == 5 && petari_text_compare(picture, u"X42/7") == 0);
    const PetariChar16 strings[] = {0x1a, 0x0e07, 0, 0, 0, 0, 1, u'/', 0x1a, 0x0e07, 0, 0, 0, 0, 0, 0};
    arguments(picture, strings, u"あ", u"é");
    check(petari_text_compare(picture, u"é/あ") == 0);
    PetariChar16 bound[] = {0x1a, 0x0e07, 0, 0, 0, 0, 0, 0};
    auto before = std::array<PetariChar16, 8>{};
    std::memcpy(before.data(), bound, sizeof(bound));
    galaxy::text::ArgumentBindings bindings;
    bindings.bind(bound, 7, bound + 1, u"あいう");
    check(MR::countMessageChar(bound, &bindings) == 3 && std::memcmp(bound, before.data(), sizeof(bound)) == 0);
    bindings.clear();
    check(MR::countMessageChar(bound, &bindings) == 0);
    if (argc > 1)
        corpus(argc, argv);
}
