// Wii boot: what the system menu, the apploader and IOS leave before the DOL's entry point.
// Low-memory globals after WiiBrew's Memory Map page. IOS is starlet::ios, reached through
// Hollywood's IPC registers.
#include "wii/wii.hpp"

#include "gcrt/devices.hpp"
#include "gcrt/gx.hpp"
#include "gcrt/runtime.hpp"
#include "starlet/ios/ios.hpp"
#include "wii/hollywood.hpp"

#include <cerrno>
#include <cstdlib>
#include <stdexcept>
#include <sys/stat.h>

namespace gcrt {
namespace {

std::uint32_t be32(const std::uint8_t* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3];
}

class IosHost final : public starlet::ios::Host {
public:
    RemoteSource remotes;

    std::uint8_t* memory(std::uint32_t physical, std::uint32_t size) override {
        return phys_ok(physical, size) ? phys(physical) : nullptr;
    }
    void before_write(std::uint32_t physical, std::uint32_t size) override {
        physical &= 0x3FFFFFFFu;
        gx_before_dma(physical, size, true);
        ram_will_write(physical, size);
    }
    void schedule(std::uint64_t delay_ns, std::function<void()> run) override { schedule_in(delay_ns, std::move(run)); }
    void reply(std::uint32_t request) override { hollywood::reply(request); }
    starlet::ios::Remote remote(int n) override { return remotes ? remotes(n) : RemoteState{}; }
    void log(const char* line) override { gcrt::log("%s\n", line); }
};
IosHost ios_host;

} // namespace

constexpr std::uint64_t kSingleLayerSize = 0x118240000ull;

bool wii_boot(const std::uint8_t* boot_bin, const std::string& saves, RemoteSource remotes, std::string& error) {
    starlet::ios::Config config;
    try {
        config.title = starlet::ios::read_title(*disc_image());
    } catch (const starlet::disc::DiscError& e) {
        error = e.what();
        return false;
    }
    const std::uint32_t ios_version = config.title.ios();

    write32(0x80000018, 0x5D1C9EA3);      // Wii disc magic
    write32(0x80003100, kRamSize);        // MEM1: physical and simulated size, end
    write32(0x80003104, kRamSize);
    write32(0x80003108, 0x81800000);
    write32(0x8000310C, 0);               // MEM1 arena: zero makes OSInit take the linker's and 0x34
    write32(0x80003110, 0);
    write32(0x80003118, kMem2Size);       // MEM2: physical and simulated size, end
    write32(0x8000311C, kMem2Size);
    // The end of the games' MEM2 depends on the IOS: 36 takes 2 MiB less for itself, which Super
    // Smash Bros. Brawl's heaps need.
    const std::uint32_t mem2_end = ios_version == 36 ? 0x93600000u : 0x93400000u;
    write32(0x80003120, mem2_end);
    write32(0x80003124, 0x90000800);      // MEM2 arena
    write32(0x80003128, mem2_end - 0x20000);
    write32(0x80003130, mem2_end - 0x20000);   // IOS IPC heap
    write32(0x80003134, mem2_end);
    write32(0x80003138, 0x00000011);      // Hollywood revision
    write32(0x80003140, ios_version << 16 | 0xFFFF);   // running IOS: version, revision
    write32(0x80003144, 0x00062507);      // its build date
    write32(0x80003158, 0x0000FF16);      // GDDR vendor
    write32(0x8000315C, 0x80);            // legacy DI mode off
    write32(0x80003180, be32(boot_bin));  // game ID
    write32(0x80003184, 0x80000000u);     // launched from a disc
    write32(0x80003188, ios_version << 16 | 0xFFFF);
    write8(0x8000319C, disc_size() > kSingleLayerSize ? 0x81 : 0x80);   // disc layers

    std::string nand = (saves.empty() ? std::string("saves") : saves);
    mkdir(nand.c_str(), 0755);
    nand += "/nand";
    if (mkdir(nand.c_str(), 0755) != 0 && errno != EEXIST) {
        error = "cannot create the NAND folder " + nand;
        return false;
    }
    hollywood::init();
    log("gcrt: Wii title %016llx, IOS%u, NAND in %s\n", (unsigned long long)config.title.id, ios_version, nand.c_str());
    config.nand = nand;
    config.disc = disc_image();
    config.volume = disc_volume();
    if (const char* v = std::getenv("GCRT_IOS_TRACE")) config.verbosity = std::atoi(v);
    config.trace_bluetooth = std::getenv("GCRT_BT_TRACE") != nullptr;
    ios_host.remotes = std::move(remotes);
    try {
        starlet::ios::start(ios_host, std::move(config));
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
    return true;
}

} // namespace gcrt
