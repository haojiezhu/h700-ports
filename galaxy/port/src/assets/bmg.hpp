#pragma once

#include "assets/bytes.hpp"
#include "compat/native_text.h"
#include <array>
#include <functional>
#include <string>
#include <utility>

namespace galaxy::assets {

struct BmgMessage {
    std::uint32_t byte_offset;
    std::uint16_t camera;
    std::array<std::uint8_t, 6> attributes;
    std::size_t units;
};

struct BmgNode {
    std::uint8_t type;
    std::uint8_t group;
    std::uint16_t index;
    std::uint16_t next;
    std::uint16_t next_group;
    std::uint32_t argument;
};

class BmgFile {
public:
    BmgFile(Bytes message, Bytes identifiers);
    const std::vector<BmgMessage>& messages() const noexcept { return messages_; }
    const std::vector<BmgNode>& nodes() const noexcept { return nodes_; }
    const std::vector<std::uint16_t>& branches() const noexcept { return branches_; }
    const PetariChar16* text(std::size_t index) const;
    // Rewrites one message in place: edit receives its text and length in units. The message may
    // become shorter, never longer, and must stay valid.
    void edit_text(std::size_t index, const std::function<void(PetariChar16*, std::size_t)>& edit);
    int find(std::string_view identifier) const noexcept;
    const std::vector<std::pair<std::string, int>>& identifiers() const noexcept { return identifiers_; }

private:
    std::vector<PetariChar16> text_;
    std::vector<BmgMessage> messages_;
    std::vector<BmgNode> nodes_;
    std::vector<std::uint16_t> branches_;
    std::vector<std::pair<std::string, int>> identifiers_;
};

} // namespace galaxy::assets
