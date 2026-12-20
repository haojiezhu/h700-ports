#include "assets/yaz0.hpp"
#include "assets/yaz0_decode.hpp"
#include <utility>

namespace galaxy::assets {

bool is_yaz0(ByteView source) { return source.size() >= 4 && source.be32(0) == 0x59617a30; }

std::size_t yaz0_decoded_size(ByteView source) {
    source.check(0, 16);
    if (!is_yaz0(source))
        throw AssetError("invalid Yaz0 magic");
    return source.be32(4);
}

std::size_t decompress_yaz0_into(ByteView source, void* destination, std::size_t capacity) {
    const auto size = yaz0_decoded_size(source);
    if (size > capacity)
        throw AssetError("Yaz0 output exceeds destination");
    std::size_t input = 16;
    detail::decode_yaz0_payload([&] { return source.u8(input++); }, static_cast<std::uint8_t*>(destination), size,
                                [] {});
    return size;
}

Bytes decompress_yaz0(ByteView source, std::size_t max_output_size) {
    const auto size = yaz0_decoded_size(source);
    if (size > max_output_size)
        throw AssetError("Yaz0 output exceeds limit");
    std::vector<std::uint8_t> output(size);
    decompress_yaz0_into(source, output.data(), output.size());
    return Bytes(std::move(output));
}

bool is_yaz0(const Bytes& source) { return is_yaz0(ByteView(source)); }
Bytes decompress_yaz0(const Bytes& source, std::size_t limit) { return decompress_yaz0(ByteView(source), limit); }

} // namespace galaxy::assets
