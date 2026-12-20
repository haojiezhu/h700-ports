#pragma once

#include "assets/byte_view.hpp"

#include <optional>

namespace galaxy::assets {

enum class BcsvType : std::uint8_t {
    long_value = 0, inline_string = 1, float_value = 2, long_value_2 = 3,
    short_value = 4, byte_value = 5, string_offset = 6
};

struct BcsvField {
    std::uint32_t hash;
    std::uint32_t mask;
    std::uint16_t offset;
    std::uint8_t shift;
    BcsvType type;
};

class BcsvView {
public:
    explicit BcsvView(ByteView source);
    std::size_t row_count() const noexcept { return row_count_; }
    std::size_t row_size() const noexcept { return row_size_; }
    const std::vector<BcsvField>& fields() const noexcept { return fields_; }
    static std::uint32_t hash_name(std::string_view name) noexcept;
    std::optional<std::size_t> find_field(std::string_view name) const noexcept;
    std::uint32_t unsigned_value(std::size_t row, std::size_t field) const;
    std::int32_t signed_value(std::size_t row, std::size_t field) const;
    float float_value(std::size_t row, std::size_t field) const;
    std::string_view string_value(std::size_t row, std::size_t field) const;
    ByteView row_bytes(std::size_t row) const;

private:
    const BcsvField& field_at(std::size_t field) const;
    std::size_t value_offset(std::size_t row, const BcsvField& field) const;
    ByteView source_;
    std::size_t row_count_ = 0;
    std::size_t row_size_ = 0;
    std::size_t data_offset_ = 0;
    std::size_t strings_offset_ = 0;
    std::vector<BcsvField> fields_;
};

// Retains ownership of the source; BcsvView instead borrows an immutable span.
class BcsvTable : public BcsvView {
public:
    explicit BcsvTable(Bytes source);
    Bytes row_bytes(std::size_t row) const;
private:
    Bytes storage_;
};

} // namespace galaxy::assets
