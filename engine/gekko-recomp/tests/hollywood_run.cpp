// Hollywood's IPC handshake with IOS (runtime/src/wii/hollywood.cpp): a request acknowledged
// with Y2, answered with Y1, and half-word writes that leave the other half's write-1-to-clear
// bits alone. Also which physical ranges a Wii and a GameCube have.
#include "gcrt/devices.hpp"
#include "gcrt/io.hpp"
#include "gcrt/runtime.hpp"
#include "starlet/ios/ios.hpp"
#include "wii/hollywood.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++failures;
    }
}

constexpr std::uint32_t kPpcMsg = 0xCD000000u, kCtrl = 0xCD000004u, kArmMsg = 0xCD000008u;
constexpr std::uint32_t kIrqFlags = 0xCD000030u, kIrqMask = 0xCD000034u;
constexpr std::uint32_t X1 = 1, Y2 = 2, Y1 = 4, X2 = 8, IY = 0x30, kIrqIpc = 1u << 30;

class Host final : public starlet::ios::Host {
public:
    std::uint8_t* memory(std::uint32_t physical, std::uint32_t size) override {
        return gcrt::phys_ok(physical, size) ? gcrt::phys(physical) : nullptr;
    }
    void before_write(std::uint32_t, std::uint32_t) override {}
    void schedule(std::uint64_t delay_ns, std::function<void()> run) override { gcrt::schedule_in(delay_ns, std::move(run)); }
    void reply(std::uint32_t request) override { gcrt::hollywood::reply(request); }
    void log(const char* line) override { std::printf("%s\n", line); }
} host;

// Events that run schedule more; each pass runs those due by then.
void run_for(std::uint64_t ns) {
    for (int pass = 0; pass < 8; ++pass) {
        gcrt::advance_virtual_time(gcrt::now_ns() + ns);
        gcrt::run_due_events();
    }
}

void phys_ranges() {
    using gcrt::phys_ok;
    check(phys_ok(0x017FFFFC, 4) && !phys_ok(0x017FFFFD, 4) && !phys_ok(0x01800000, 1), "MEM1 ends at 24 MiB");
    check(phys_ok(0x10000000, 4) && phys_ok(0x13FFFFFC, 4), "a Wii has MEM2");
    check(!phys_ok(0x13FFFFFD, 4) && !phys_ok(0x14000000, 1) && !phys_ok(0x13FFFFFF, 0xFFFFFFFFu), "MEM2 ends at 64 MiB");
    check(phys_ok(0x90000000u, 4), "a cached MEM2 address is MEM2");
    gcrt::console = gcrt::Console::GameCube;
    check(!phys_ok(0x10000000, 4) && phys_ok(0x00000000, 4), "a GameCube has no MEM2");
    gcrt::console = gcrt::Console::Wii;
}

void handshake() {
    constexpr std::uint32_t request = 0x10001000u, path = 0x10001100u;
    std::memset(gcrt::phys(request), 0, 0x40);
    std::strcpy(reinterpret_cast<char*>(gcrt::phys(path)), "/dev/es");
    gcrt::write32(0x90001000u, 1);   // open
    gcrt::write32(0x9000100Cu, path);

    gcrt::write32(kIrqMask, kIrqIpc);
    gcrt::write32(kPpcMsg, 0xDEAD0000u);
    gcrt::write16(kPpcMsg + 2, request & 0xFFFF);
    gcrt::write16(kPpcMsg, request >> 16);
    check(gcrt::read32(kPpcMsg) == request, "PPCMSG takes half-word writes");
    gcrt::write32(kCtrl, X1 | IY);
    check((gcrt::read32(kCtrl) & (Y2 | IY)) == (Y2 | IY), "a request is acknowledged with Y2");
    check(gcrt::read32(kIrqFlags) & kIrqIpc, "Y2 interrupts Broadway");

    gcrt::write16(kCtrl, 0);
    check(gcrt::read32(kCtrl) & Y2, "a write of the high half leaves Y2");
    gcrt::write16(kCtrl + 2, Y2 | IY);
    gcrt::write32(kIrqFlags, kIrqIpc);
    check(!(gcrt::read32(kCtrl) & Y2) && !(gcrt::read32(kIrqFlags) & kIrqIpc), "Y2 and the IPC flag clear");

    run_for(1000000);
    check((gcrt::read32(kCtrl) & Y1) && gcrt::read32(kArmMsg) == request, "the reply comes with Y1 in ARMMSG");
    check(gcrt::read32(0x90001000u) == 8 && static_cast<std::int32_t>(gcrt::read32(0x90001004u)) >= 0,
          "the reply is written into the request");
    gcrt::write16(kCtrl, 0);
    check(gcrt::read32(kCtrl) & Y1, "a write of the high half leaves Y1");
    gcrt::write16(kIrqFlags + 2, 0);
    check(gcrt::read32(kIrqFlags) & kIrqIpc, "a write of the low half leaves the IPC flag");
    gcrt::write16(kCtrl + 2, Y1 | X2 | IY);
    gcrt::write32(kIrqFlags, kIrqIpc);
    check(!(gcrt::read32(kCtrl) & (Y1 | Y2)) && (gcrt::read32(kCtrl) & IY) == IY, "Y1 clears and the masks stay");
}

} // namespace

int main() {
    gcrt::console = gcrt::Console::Wii;
    gcrt::virtual_time = true;
    if (!gcrt::memory_init()) return 1;
    gcrt::io_init();
    gcrt::hollywood::init();
    phys_ranges();

    char nand[] = "/tmp/gc-hollywood-XXXXXX";
    if (!mkdtemp(nand)) return 1;
    starlet::ios::Config config;
    config.nand = nand;
    config.title.id = 0x0001000053545354ull;
    starlet::ios::start(host, config);
    handshake();
    starlet::ios::stop();
    const std::string remove = std::string("rm -rf -- '") + nand + "'";
    if (std::strncmp(nand, "/tmp/gc-hollywood-", 18) == 0 && std::system(remove.c_str()) != 0) return 1;

    if (failures) return 1;
    std::printf("hollywood: ok\n");
    return 0;
}
