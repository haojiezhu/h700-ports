#pragma once

#include "assets/bytes.hpp"
#include <cstring>
#include <limits>

namespace galaxy::assets {

// Nonowning: the caller keeps this entire span live and immutable for every view.
class ByteView {
public:
    ByteView() = default;
    ByteView(const void* data, std::size_t size) : data_(static_cast<const std::uint8_t*>(data)), size_(size) {
        if (!data && size) throw AssetError("null byte view");
    }
    explicit ByteView(const Bytes& bytes) : ByteView(bytes.data(), bytes.size()) {}
    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    void check(std::size_t offset, std::size_t count) const {
        if (offset > size_ || count > size_ - offset) throw AssetError("byte view outside resource");
    }
    ByteView subview(std::size_t offset, std::size_t count) const {
        check(offset, count); return ByteView(offset ? data_ + offset : data_, count);
    }
    std::uint8_t u8(std::size_t at) const { check(at, 1); return data_[at]; }
    std::uint16_t be16(std::size_t at) const {
        check(at, 2); return (std::uint16_t(data_[at]) << 8) | data_[at + 1];
    }
    std::uint32_t be32(std::size_t at) const {
        check(at, 4); return (std::uint32_t(data_[at]) << 24) | (std::uint32_t(data_[at+1]) << 16) |
                           (std::uint32_t(data_[at+2]) << 8) | data_[at+3];
    }
    float be_float(std::size_t at) const {
        static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
        const auto bits = be32(at);
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
    std::string_view cstring(std::size_t at, std::size_t limit) const {
        check(at, limit);
        if (!limit) throw AssetError("unterminated byte view string");
        const auto* begin = reinterpret_cast<const char*>(data_ + at);
        const auto* end = static_cast<const char*>(std::memchr(begin, 0, limit));
        if (!end) throw AssetError("unterminated byte view string");
        return {begin, static_cast<std::size_t>(end - begin)};
    }
private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

} // namespace galaxy::assets
