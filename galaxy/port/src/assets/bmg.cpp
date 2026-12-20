#include "assets/bmg.hpp"
#include "assets/bcsv.hpp"
#include "compat/message_tags.hpp"
#include <algorithm>
#include <cstring>

namespace galaxy::assets {
namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw AssetError(message);
}
void zeroes(const Bytes& bytes, std::size_t begin, std::size_t end) {
    bytes.check(begin, end - begin);
    for (auto i = begin; i < end; ++i)
        require(bytes.u8(i) == 0, "unsupported BMG reserved data");
}
} // namespace

BmgFile::BmgFile(Bytes source, Bytes identifiers) {
    source.check(0, 32);
    require(std::memcmp(source.data(), "MESGbmg1", 8) == 0, "invalid BMG signature");
    require(source.u8(16) == 2, "BMG encoding is not UTF-16");
    zeroes(source, 17, 32);
    const auto count = source.be32(12);
    require(count == 2 || count == 4, "unsupported BMG section count");
    Bytes info, data, flow, labels;
    std::size_t offset = 32, data_end = 0;
    const char* signatures[] = {"INF1", "DAT1", "FLW1", "FLI1"};
    for (std::size_t i = 0; i < count; ++i) {
        source.check(offset, 8);
        require(std::memcmp(source.data() + offset, signatures[i], 4) == 0, "unsupported BMG section order");
        const std::size_t size = source.be32(offset + 4);
        require(size >= 8 && size % 32 == 0, "invalid BMG section size");
        const auto available = source.size() - offset;
        if (size > available) {
            require(i == 3 && size - available < 32, "BMG section exceeds physical resource");
        }
        auto block = source.subview(offset, std::min(size, available));
        if (i == 0)
            info = block;
        if (i == 1) {
            data = block;
            data_end = offset + size;
        }
        if (i == 2)
            flow = block;
        if (i == 3)
            labels = block;
        offset = checked_add(offset, size);
    }
    require(source.be32(8) == data_end || source.be32(8) == offset, "unsupported BMG declared file size");
    require(offset >= source.size() && offset - source.size() < 32, "BMG trailing data");
    info.check(0, 16);
    const auto message_count = info.be16(8);
    require(info.be16(10) == 12, "unsupported BMG message record size");
    zeroes(info, 14, 16);
    const auto info_end = 16 + message_count * std::size_t(12);
    info.check(0, info_end);
    require(info.size() - info_end < 32, "unsupported BMG INF1 shape");
    zeroes(info, info_end, info.size());
    require(data.size() >= 10 && data.size() % 2 == 0, "invalid BMG DAT1 shape");
    text_.reserve((data.size() - 8) / 2);
    for (std::size_t at = 8; at < data.size(); at += 2)
        text_.push_back(data.be16(at));
    for (std::size_t i = 0; i < message_count; ++i) {
        const auto at = 16 + 12 * i;
        BmgMessage message{info.be32(at), info.be16(at + 4), {}, 0};
        for (std::size_t j = 0; j < 6; ++j)
            message.attributes[j] = info.u8(at + 6 + j);
        require(message.byte_offset % 2 == 0 && message.byte_offset / 2 < text_.size(),
                "BMG message offset outside DAT1");
        const auto unit = message.byte_offset / 2;
        try {
            message.units = text::validate_message(text_.data() + unit, text_.size() - unit);
        } catch (const std::runtime_error& error) {
            throw AssetError(error.what());
        }
        messages_.push_back(message);
    }
    if (count == 4) {
        flow.check(0, 16);
        zeroes(flow, 12, 16);
        const auto node_count = flow.be16(8), branch_count = flow.be16(10);
        const auto branch_start = 16 + std::size_t(node_count) * 8;
        const auto flow_end = branch_start + std::size_t(branch_count) * 3;
        flow.check(0, flow_end);
        require(flow.size() - flow_end < 32, "unsupported BMG FLW1 shape");
        zeroes(flow, flow_end, flow.size());
        for (std::size_t i = 0; i < node_count; ++i) {
            const auto at = 16 + i * 8;
            BmgNode node{flow.u8(at),       flow.u8(at + 1),   flow.be16(at + 2),
                         flow.be16(at + 4), flow.be16(at + 6), flow.be32(at + 4)};
            require(node.type >= 1 && node.type <= 3, "unsupported BMG flow node type");
            if (node.type == 1) {
                require(node.index < message_count, "BMG flow message index outside INF1");
                require(node.next == 0xffff || node.next < node_count, "BMG flow next index outside FLW1");
            } else if (node.type == 2) {
                require(node.next_group < branch_count && branch_count - node.next_group >= 2,
                        "BMG branch pair outside FLW1");
            } else {
                require(node.index < branch_count, "BMG event continuation outside FLW1");
            }
            nodes_.push_back(node);
        }
        for (std::size_t i = 0; i < branch_count; ++i) {
            const auto node = flow.be16(branch_start + i * 2);
            require(node == 0xffff || node < node_count, "BMG branch target outside FLW1");
            branches_.push_back(node);
        }
        // The following branch bytes are unused by the pinned callers, and remain opaque.
        labels.check(0, 16);
        const auto label_count = labels.be16(8);
        require(labels.u8(10) == 8, "unsupported BMG FLI1 record size");
        zeroes(labels, 11, 16);
        const auto label_end = 16 + std::size_t(label_count) * 8;
        labels.check(0, label_end);
        require(labels.be32(4) == (label_end + 31) / 32 * 32, "unsupported BMG FLI1 shape");
        require(labels.size() == label_end || labels.size() == labels.be32(4), "partial BMG FLI1 padding");
        zeroes(labels, label_end, labels.size());
    }
    BcsvTable table(std::move(identifiers));
    const auto name_field = table.find_field("MessageId"), index_field = table.find_field("Index");
    require(name_field.has_value() && index_field.has_value(), "missing BMG identifier fields");
    for (std::size_t i = 0; i < table.row_count(); ++i) {
        const auto index = table.signed_value(i, *index_field);
        require(index >= 0 && static_cast<std::size_t>(index) < messages_.size(), "BMG identifier index outside INF1");
        identifiers_.emplace_back(std::string(table.string_value(i, *name_field)), index);
    }
    std::sort(identifiers_.begin(), identifiers_.end());
    for (std::size_t i = 1; i < identifiers_.size(); ++i)
        require(identifiers_[i - 1].first != identifiers_[i].first, "duplicate BMG identifier");
}

const PetariChar16* BmgFile::text(std::size_t index) const {
    if (index >= messages_.size())
        throw AssetError("BMG message index outside INF1");
    return text_.data() + messages_[index].byte_offset / 2;
}
void BmgFile::edit_text(std::size_t index, const std::function<void(PetariChar16*, std::size_t)>& edit) {
    if (index >= messages_.size())
        throw AssetError("BMG message index outside INF1");
    auto& message = messages_[index];
    auto* text = text_.data() + message.byte_offset / 2;
    edit(text, message.units);
    try {
        message.units = text::validate_message(text, message.units + 1);
    } catch (const std::runtime_error& error) {
        throw AssetError(error.what());
    }
}
int BmgFile::find(std::string_view identifier) const noexcept {
    const auto found = std::lower_bound(identifiers_.begin(), identifiers_.end(), identifier,
                                        [](const auto& pair, std::string_view value) { return pair.first < value; });
    return found != identifiers_.end() && found->first == identifier ? found->second : -1;
}
} // namespace galaxy::assets
