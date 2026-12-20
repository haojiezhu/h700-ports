#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace galaxy::assets {

class AssetError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Slices retain immutable storage. Views returned by cstring require a live slice.
class Bytes {
public:
    Bytes();
    explicit Bytes(std::vector<std::uint8_t> data);
    static Bytes copy(const void* data, std::size_t size);

    std::size_t size() const noexcept { return size_; }
    const std::uint8_t* data() const noexcept;
    void check(std::size_t offset, std::size_t count) const;
    Bytes subview(std::size_t offset, std::size_t count) const;
    std::uint8_t u8(std::size_t offset) const;
    std::uint16_t be16(std::size_t offset) const;
    std::uint32_t be32(std::size_t offset) const;
    float be_float(std::size_t offset) const;
    std::string_view cstring(std::size_t offset, std::size_t limit) const;

private:
    std::shared_ptr<const std::vector<std::uint8_t>> storage_;
    std::size_t start_ = 0;
    std::size_t size_ = 0;
};

std::size_t checked_add(std::size_t a, std::size_t b);
std::size_t checked_multiply(std::size_t a, std::size_t b);

} // namespace galaxy::assets
