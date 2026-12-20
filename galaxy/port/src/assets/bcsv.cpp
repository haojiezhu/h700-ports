#include "assets/bcsv.hpp"

#include <utility>

namespace galaxy::assets {
namespace {

std::size_t width(BcsvType type) {
    switch (type) {
    case BcsvType::inline_string: case BcsvType::byte_value: return 1;
    case BcsvType::short_value: return 2;
    case BcsvType::long_value: case BcsvType::long_value_2:
    case BcsvType::float_value: case BcsvType::string_offset: return 4;
    }
    throw AssetError("unknown BCSV field type");
}

} // namespace

BcsvView::BcsvView(ByteView source) : source_(source) {
    source_.check(0, 16);
    row_count_ = source_.be32(0);
    const std::size_t field_count = source_.be32(4);
    data_offset_ = source_.be32(8);
    row_size_ = source_.be32(12);
    if (row_count_ > 0x7fffffffu || field_count > 0x7fffffffu || data_offset_ > 0x7fffffffu)
        throw AssetError("negative BCSV count or data offset");
    const auto fields_end = checked_add(16, checked_multiply(field_count, 12));
    source_.check(0, fields_end);
    if (data_offset_ < fields_end) throw AssetError("BCSV data overlaps fields");
    const auto data_size = checked_multiply(row_count_, row_size_);
    source_.check(data_offset_, data_size);
    strings_offset_ = checked_add(data_offset_, data_size);
    fields_.reserve(field_count);
    for (std::size_t i = 0; i < field_count; ++i) {
        const auto at = 16 + i * 12;
        BcsvField field{source_.be32(at), source_.be32(at + 4), source_.be16(at + 8),
                         source_.u8(at + 10), static_cast<BcsvType>(source_.u8(at + 11))};
        const auto size = width(field.type);
        if (field.offset > row_size_ || size > row_size_ - field.offset)
            throw AssetError("BCSV field outside row");
        if (field.shift >= 32) throw AssetError("invalid BCSV field shift");
        fields_.push_back(field);
    }
    for (std::size_t field = 0; field < fields_.size(); ++field) {
        const auto type = fields_[field].type;
        if (type == BcsvType::inline_string || type == BcsvType::string_offset) {
            for (std::size_t row = 0; row < row_count_; ++row)
                (void)string_value(row, field);
        }
    }
}

std::uint32_t BcsvView::hash_name(std::string_view name) noexcept {
    std::uint32_t hash = 0;
    // Petari JGadget hashes signed char values on the original target.
    for (unsigned char c : name) {
        if (c == 0) break;
        const auto signed_byte = c < 128 ? std::int32_t(c) : std::int32_t(c) - 256;
        hash = hash * 31u + static_cast<std::uint32_t>(signed_byte);
    }
    return hash;
}

std::optional<std::size_t> BcsvView::find_field(std::string_view name) const noexcept {
    const auto hash = hash_name(name);
    for (std::size_t i = 0; i < fields_.size(); ++i)
        if (fields_[i].hash == hash) return i;
    return std::nullopt;
}

const BcsvField& BcsvView::field_at(std::size_t field) const {
    if (field >= fields_.size()) throw AssetError("BCSV field index outside table");
    return fields_[field];
}

std::size_t BcsvView::value_offset(std::size_t row, const BcsvField& field) const {
    if (row >= row_count_) throw AssetError("BCSV row index outside table");
    return data_offset_ + row * row_size_ + field.offset;
}

ByteView BcsvView::row_bytes(std::size_t row) const {
    if (row >= row_count_) throw AssetError("BCSV row index outside table");
    return source_.subview(data_offset_ + row * row_size_, row_size_);
}

std::uint32_t BcsvView::unsigned_value(std::size_t row, std::size_t field_index) const {
    const auto& field = field_at(field_index);
    const auto at = value_offset(row, field);
    std::uint32_t value;
    switch (field.type) {
    case BcsvType::long_value: case BcsvType::long_value_2: value = source_.be32(at); break;
    case BcsvType::short_value: value = source_.be16(at); break;
    case BcsvType::byte_value: value = source_.u8(at); break;
    default: throw AssetError("BCSV field is not an integer");
    }
    return (value & field.mask) >> field.shift;
}

// Like JMapInfo: only unshifted, full-mask LONG/SHORT/BYTE fields read as signed; LONG_2 is unsigned.
std::int32_t BcsvView::signed_value(std::size_t row, std::size_t field_index) const {
    const auto& field = field_at(field_index);
    const auto at = value_offset(row, field);
    if (field.shift != 0) throw AssetError("BCSV signed field has a shift");
    std::uint32_t raw;
    unsigned bits;
    switch (field.type) {
    case BcsvType::long_value: bits = 32; raw = source_.be32(at); break;
    case BcsvType::short_value: bits = 16; raw = source_.be16(at); break;
    case BcsvType::byte_value: bits = 8; raw = source_.u8(at); break;
    default: throw AssetError("BCSV field has no signed JMap interpretation");
    }
    const auto mask = bits == 32 ? 0xffffffffu : (1u << bits) - 1u;
    if (field.mask != mask) throw AssetError("BCSV signed field has a mask");
    const std::int64_t value = raw;
    return static_cast<std::int32_t>((raw & (1u << (bits - 1))) != 0 ? value - (std::int64_t(1) << bits) : value);
}

float BcsvView::float_value(std::size_t row, std::size_t field_index) const {
    const auto& field = field_at(field_index);
    if (field.type != BcsvType::float_value) throw AssetError("BCSV field is not a float");
    return source_.be_float(value_offset(row, field));
}

std::string_view BcsvView::string_value(std::size_t row, std::size_t field_index) const {
    const auto& field = field_at(field_index);
    const auto at = value_offset(row, field);
    if (field.type == BcsvType::inline_string)
        return source_.cstring(at, row_size_ - field.offset);
    if (field.type != BcsvType::string_offset) throw AssetError("BCSV field is not a string");
    const auto offset = checked_add(strings_offset_, source_.be32(at));
    source_.check(offset, 0);
    return source_.cstring(offset, source_.size() - offset);
}

BcsvTable::BcsvTable(Bytes source) : BcsvView(ByteView(source)), storage_(std::move(source)) {}

Bytes BcsvTable::row_bytes(std::size_t row) const {
    const auto view = BcsvView::row_bytes(row);
    return storage_.subview(static_cast<std::size_t>(view.data() - storage_.data()), view.size());
}

} // namespace galaxy::assets
