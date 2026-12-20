#include "assets/bcsv.hpp"
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>

using namespace galaxy::assets;

namespace {
Bytes read_file(const char* path, std::size_t limit) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw AssetError("could not open input file");
    const auto end = input.tellg();
    if (end < 0 || static_cast<std::uintmax_t>(end) > limit ||
        static_cast<std::uintmax_t>(end) > static_cast<std::uintmax_t>(std::numeric_limits<std::streamsize>::max()))
        throw AssetError("input exceeds byte limit");
    std::vector<std::uint8_t> data(static_cast<std::size_t>(end));
    input.seekg(0);
    if (!data.empty() && !input.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size())))
        throw AssetError("could not read complete input");
    return Bytes(std::move(data));
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        std::cerr << "usage: galaxy_asset_inspect inspect|validate auto|yaz0|rarc|bcsv PATH MAX_BYTES\n";
        return 2;
    }
    try {
        const std::string action = argv[1];
        if (action != "inspect" && action != "validate") throw AssetError("unknown action");
        std::string format = argv[2];
        std::size_t consumed = 0;
        const auto parsed = std::stoull(argv[4], &consumed);
        const std::string limit_text = argv[4];
        if (limit_text.empty() || !std::all_of(limit_text.begin(), limit_text.end(), [](unsigned char c) { return c >= '0' && c <= '9'; }) ||
            consumed != limit_text.size() || parsed > std::numeric_limits<std::size_t>::max())
            throw AssetError("invalid byte limit");
        const auto limit = static_cast<std::size_t>(parsed);
        auto bytes = read_file(argv[3], limit);
        if (format == "yaz0" || (format == "auto" && is_yaz0(bytes))) {
            bytes = decompress_yaz0(bytes, limit);
            std::cout << "Yaz0: " << bytes.size() << " decoded bytes\n";
            if (format == "yaz0") return 0;
        }
        if (format == "auto") {
            if (bytes.size() >= 4 && bytes.be32(0) == 0x52415243) format = "rarc";
            else {
                const std::string path = argv[3];
                const auto dot = path.find_last_of('.');
                const auto extension = dot == std::string::npos ? "" : path.substr(dot);
                if (extension == ".bcsv" || extension == ".tbl" || extension == ".bcam") format = "bcsv";
                else throw AssetError("unrecognized format; select bcsv explicitly for tables without an extension");
            }
        }
        if (format == "rarc") {
            const RarcArchive archive(std::move(bytes));
            std::cout << "RARC: " << archive.directories().size() << " directories, " << archive.entries().size() << " entries\n";
            if (action == "inspect") {
                for (std::size_t i = 0; i < archive.entries().size(); ++i) {
                    const auto& entry = archive.entries()[i];
                    std::cout << i << '\t' << (entry.is_directory() ? "directory" : "file") << '\t'
                              << entry.size << '\t' << archive.entry_name(i) << '\n';
                }
            }
        } else if (format == "bcsv") {
            const BcsvTable table(std::move(bytes));
            std::cout << "BCSV: " << table.row_count() << " rows, " << table.fields().size() << " fields, " << table.row_size() << " bytes/row\n";
            if (action == "inspect") {
                for (const auto& field : table.fields())
                    std::cout << "hash=" << std::hex << field.hash << std::dec << " type=" << unsigned(field.type)
                              << " offset=" << field.offset << " mask=" << std::hex << field.mask << std::dec
                              << " shift=" << unsigned(field.shift) << '\n';
            }
        } else throw AssetError("unknown format");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "asset error: " << error.what() << '\n';
        return 1;
    }
}
