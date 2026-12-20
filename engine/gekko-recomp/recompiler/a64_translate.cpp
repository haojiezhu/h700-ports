#include "a64_translate.hpp"

#include "discover.hpp"
#include "gcbe/blob.h"
#include "image.hpp"
#include "program.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <unistd.h>

namespace gcbe {
namespace {
bool (*layout_probe)() = nullptr;
}

void set_layout_probe(bool (*probe)()) { layout_probe = probe; }

bool append_file_key(const std::string& path, std::vector<std::uint8_t>& key, std::string& error) {
    if (path.empty()) return true;
    std::ifstream cfg(path, std::ios::binary);
    if (!cfg) {
        error = "cannot open " + path;
        return false;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(cfg)), {});
    std::uint8_t digest[20];
    sha1(bytes.data(), bytes.size(), digest);
    key.insert(key.end(), digest, digest + sizeof digest);
    return true;
}

void source_sha1(const std::vector<std::uint8_t>& dol, const std::vector<std::uint8_t>& module_key, std::uint8_t out[20]) {
    std::vector<std::uint8_t> keyed = dol;
    keyed.insert(keyed.end(), module_key.begin(), module_key.end());
    sha1(keyed.data(), keyed.size(), out);
}

bool translate_image(const Request& request, std::vector<std::uint8_t>& blob, Stats& stats, const Progress& progress, std::string& error) {
    gcr::Image image;
    if (!(!request.dol_bytes.empty() ? image.load_dol_bytes(request.dol_bytes, error)
          : request.disc.empty()     ? image.load_dol(request.dol, error)
                                     : image.load_disc(request.disc, error)))
        return false;
    std::vector<gcr::FunctionSymbol> symbols;
    Options options = request.options;
    if (!request.explicit_layout && layout_probe) options.zero_mem = layout_probe();
    options.discovered = request.symbols.empty();
    if (options.discovered) symbols = gcr::discovered_symbols(gcr::discover_functions(image, nullptr, request.module_entries));
    else if (!gcr::load_dtk_symbols(request.symbols, symbols, error)) return false;
    gcr::Config config;
    config.wrap = request.wraps;
    if (!request.config.empty() && !gcr::load_config(request.config, config, error, options.virtual_time)) return false;
    if (config.count_calls && options.virtual_time) options.count_calls = true;
    // Set this before build_program marks callers that switch contexts. Their own
    // callers must preserve the LR saved in their frames, even across images.
    for (std::size_t i = 0; i < options.dol_count; ++i) {
        const auto& f = options.dol_functions[i];
        if ((f.abi.flags & GCBE_SAVE_CONTEXT) && !image.in_text(f.start)) config.save_context[f.start] = true;
    }
    gcr::Program program;
    gcr::ProgramOptions po;
    po.exact = request.exact;
    po.natives = request.natives;
    if (!gcr::build_program(image, symbols, config, po, program, error)) return false;
    blob.clear();
    if (!translate(program, options, blob, stats, progress, error)) return false;
    auto key = request.module_key;
    if (!append_file_key(request.config, key, error) || !append_file_key(request.symbols, key, error)) return false;
    if (config.rel_wrap.size() > (UINT32_MAX - blob.size()) / sizeof(gcbe_module_wrap)) {
        error = "too many module wrappers";
        return false;
    }
    const auto end = blob.size();
    blob.resize(end + config.rel_wrap.size() * sizeof(gcbe_module_wrap));
    auto* h = reinterpret_cast<gcbe_header*>(blob.data());
    h->file_size = static_cast<std::uint32_t>(blob.size());
    if (!key.empty()) source_sha1(image.bytes(), key, h->dol_sha1);
    for (const auto& [location, name] : config.rel_wrap) {
        gcbe_module_wrap w{location.first, location.second, {}};
        if (name.size() >= sizeof w.name) {
            error = "module wrapper name too long: " + name;
            return false;
        }
        std::memcpy(w.name, name.data(), name.size());
        std::memcpy(blob.data() + end + h->module_wrap_count++ * sizeof w, &w, sizeof w);
    }
    h->content_hash = gcbe_image_hash(blob.data(), blob.size());
    return true;
}

bool store_image(const std::string& path, const std::vector<std::uint8_t>& image, std::string& error) {
    const std::string temp = path + ".tmp";
    std::FILE* f = std::fopen(temp.c_str(), "wb");
    if (!f) {
        error = "cannot write " + temp;
        return false;
    }
    bool ok = std::fwrite(image.data(), 1, image.size(), f) == image.size();
    ok = ok && std::fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = std::fclose(f) == 0 && ok;
    if (!ok || std::rename(temp.c_str(), path.c_str()) != 0) {
        std::remove(temp.c_str());
        error = "cannot write " + path;
        return false;
    }
    return true;
}

bool translate_files(const Request& request, Stats& stats, const Progress& progress, std::string& error) {
    std::vector<std::uint8_t> image;
    return translate_image(request, image, stats, progress, error) && store_image(request.out, image, error);
}

} // namespace gcbe
