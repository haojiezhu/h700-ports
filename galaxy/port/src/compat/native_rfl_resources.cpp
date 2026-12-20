#include "RVLFaceLibInternal.h"
#include "assets/rfl.hpp"
#include "compat/native_heap.hpp"
#include <cstdio>
#include <cstdlib>
using galaxy::assets::RflBundle;
using galaxy::assets::ByteView;
namespace {
RflBundle bundle(const RFLiLoader* loader) { return RflBundle(ByteView(loader->cache, loader->cacheSize)); }
[[noreturn]] void invalid(const char* why) { std::fprintf(stderr, "Native RFL resource: %s\n", why); std::abort(); }
}
extern "C" int galaxy_rfl_resource_header(RFLiLoader* loader) {
    galaxy::compat::HostAllocationScope allocation;
    try {
        const auto resource = bundle(loader);
        loader->version = resource.version;
        for (unsigned i = 0; i < resource.archives.size(); ++i) {
            const auto& arc = resource.archives[i];
            loader->archives[i] = {arc.count, arc.largest, arc.offset};
        }
        return 1;
    } catch (const galaxy::assets::AssetError&) { return 0; }
}
extern "C" uint32_t galaxy_rfl_resource_length(const RFLiLoader* loader, unsigned arc, unsigned file) {
    galaxy::compat::HostAllocationScope allocation;
    try { return bundle(loader).file(arc, file).size(); }
    catch (const galaxy::assets::AssetError& error) { invalid(error.what()); }
}
extern "C" void* galaxy_rfl_resource_file(const RFLiLoader* loader, unsigned arc, unsigned file, void* destination) {
    galaxy::compat::HostAllocationScope allocation;
    try {
        const auto view = bundle(loader).file(arc, file);
        galaxy::assets::native_rfl_resource(view, arc, destination, view.size());
        if (arc == 1 || arc == 2 || arc == 4 || arc == 7 || arc == 10 || arc == 11 || arc == 12 || arc == 15 || arc == 17)
            galaxy_rfl_register_texture_resource(destination, view.size());
        return destination;
    } catch (const galaxy::assets::AssetError& error) { invalid(error.what()); }
}
