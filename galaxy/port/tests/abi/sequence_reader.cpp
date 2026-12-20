#include <JSystem/JAudio2/JASSeqReader.hpp>
#include <array>
#include <memory>
#include <stdexcept>

static void check(bool value) { if (!value) throw std::runtime_error("JAS sequence reader contract"); }
int main() {
    JASSeqReader reader;
    check(reader.getOffset() == 0 && !reader.ret() && !reader.loopEnd());
    auto exact = std::make_unique<u8[]>(3);
    exact[0] = 0x12; exact[1] = 0x34; exact[2] = 0x56;
    reader.init(exact.get());
    check(reader.get24(0) == 0x123456 && reader.read24() == 0x123456 && reader.getOffset() == 3);
    std::array<u8,16> bytes{{0xee,0x12,0x34,0x56,0x78,0,0x7f,0x81,0,0xff,0xff,0xff,0x7f}};
    reader.init(bytes.data() + 1);
    check(reader.get16(0) == 0x1234 && reader.get24(0) == 0x123456 && reader.get32(0) == 0x12345678);
    check(reader.get32(1) == 0x34567800 && reader.read16() == 0x1234 && reader.getOffset() == 2);
    reader.jump(4u); check(reader.readMidiValue() == 0 && reader.readMidiValue() == 127 && reader.readMidiValue() == 128);
    check(reader.readMidiValue() == 0x0fffffff);
    reader.jump(0u);
    for (unsigned i=0;i<8;++i) check(reader.call(i+1));
    check(!reader.call(0) && reader.getOffset() == 8 && reader.getStackPtr(8) == nullptr);
    for (unsigned i=8;i>0;--i) { check(reader.ret()); check(reader.getOffset() == i-1); }
    check(!reader.ret());
    reader.jump(3u); check(reader.loopStart(2) && reader.getLoopCount() == 2);
    reader.jump(7u); check(reader.loopEnd() && reader.getOffset() == 3 && reader.getLoopCount() == 1);
    reader.jump(7u); check(reader.loopEnd() && reader.getOffset() == 7 && reader.getLoopCount() == 0);
    reader.init(); check(reader.getOffset() == 0 && reader.getStackPtr(0) == nullptr);
}
