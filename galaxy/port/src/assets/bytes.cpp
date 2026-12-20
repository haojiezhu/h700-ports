#include "assets/bytes.hpp"

#include <cstring>
#include <limits>
#include <utility>

namespace galaxy::assets {

Bytes::Bytes() : Bytes(std::vector<std::uint8_t>{}) {}

Bytes::Bytes(std::vector<std::uint8_t> data)
    : storage_(std::make_shared<const std::vector<std::uint8_t>>(std::move(data))),
      size_(storage_->size()) {}

Bytes Bytes::copy(const void* data, std::size_t size) {
    if (size == 0) return Bytes{};
    if (data == nullptr) throw AssetError("null byte source");
    const auto* begin = static_cast<const std::uint8_t*>(data);
    return Bytes(std::vector<std::uint8_t>(begin, begin + size));
}

const std::uint8_t* Bytes::data() const noexcept {
    if (storage_->empty()) return nullptr;
    return storage_->data() + start_;
}

void Bytes::check(std::size_t offset, std::size_t count) const {
    if (offset > size_ || count > size_ - offset)
        throw AssetError("byte range outside resource");
}

Bytes Bytes::subview(std::size_t offset, std::size_t count) const {
    check(offset, count);
    Bytes result = *this;
    result.start_ += offset;
    result.size_ = count;
    return result;
}

std::uint8_t Bytes::u8(std::size_t offset) const {
    check(offset, 1);
    return data()[offset];
}

std::uint16_t Bytes::be16(std::size_t offset) const {
    check(offset, 2);
    return static_cast<std::uint16_t>((std::uint16_t(data()[offset]) << 8) |
                                      data()[offset + 1]);
}

std::uint32_t Bytes::be32(std::size_t offset) const {
    check(offset, 4);
    const auto* p = data() + offset;
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
           (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}

float Bytes::be_float(std::size_t offset) const {
    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    const auto bits = be32(offset);
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

std::string_view Bytes::cstring(std::size_t offset, std::size_t limit) const {
    check(offset, limit);
    if (limit == 0) throw AssetError("unterminated resource string");
    const auto* begin = reinterpret_cast<const char*>(data() + offset);
    const auto* end = static_cast<const char*>(std::memchr(begin, 0, limit));
    if (end == nullptr) throw AssetError("unterminated resource string");
    return {begin, static_cast<std::size_t>(end - begin)};
}

std::size_t checked_add(std::size_t a, std::size_t b) {
    if (b > std::numeric_limits<std::size_t>::max() - a)
        throw AssetError("resource offset overflow");
    return a + b;
}

std::size_t checked_multiply(std::size_t a, std::size_t b) {
    if (a != 0 && b > std::numeric_limits<std::size_t>::max() / a)
        throw AssetError("resource count overflow");
    return a * b;
}

} // namespace galaxy::assets
