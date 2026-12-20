#include "host_memory.hpp"

#include <array>
#include <iostream>
#include <stdexcept>

using aurora::starlet_backend::HostMemory;
namespace {
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

void host_arrays() {
    alignas(32) std::array<std::uint8_t, 128> data{};
    HostMemory memory(data.data(), data.size());
    auto address = memory.address(data.data(), data.size());
    const auto epoch = memory.write_epoch();
    memory.set_array(address, data.size(), true);
    check(memory.write_epoch() != epoch, "a newly mapped native array invalidates negative views");
    const auto first = memory.array_view(address);
    data[12] = 7;
    memory.note_write(data.data() + 12, 1);
    const auto second = memory.array_view(address);
    check(first.generation && first.generation != second.generation, "a native array flush inside a feed is visible");
    memory.begin_feed();
    const auto next = memory.array_view(address);
    check(next.generation != second.generation && next.generation == memory.array_view(address).generation,
          "native array contents are checked once per feed");
}

void write_stamps() {
    alignas(32) std::array<std::uint8_t, 2048> data{};
    HostMemory memory(data.data(), data.size());
    const auto address = memory.address(data.data(), data.size());
    memory.set_array(address, data.size(), false);
    const auto before = memory.array_view(address);
    const auto epoch = memory.write_epoch();
    memory.note_write(data.data() + 1023, 2);
    const auto first = memory.stamp(data.data(), 1);
    check(first && first == memory.stamp(data.data() + 1024, 1), "a boundary write stamps both blocks");
    check(memory.write_epoch() != epoch && memory.array_view(address).generation != before.generation,
          "the completed report advances both array generation and epoch");
    memory.note_write(data.data(), 1);
    check(memory.stamp(data.data(), data.size()) > first && memory.stamp(data.data() + 1024, 1) == first,
          "a later partial write advances the containing range");
    check(memory.stamp(data.data(), 0) == 0, "an empty range does not access the stamp table");
}

void source_ranges() {
    alignas(32) std::array<std::uint8_t, 128> data{}, fifo{};
    HostMemory memory(data.data(), data.size());
    memory.note_write(data.data(), 32);
    memory.note_fifo_source(fifo.data(), 32, data.data(), memory.stamp(data.data(), 32));
    const auto old = memory.source_identity(fifo.data(), 32);
    data[0] = 5;
    memory.note_texture(data.data(), 32, 1);
    const auto live = memory.source_identity(data.data(), 32);
    check(old.key == live.key && live.generation && old.generation && old.generation != live.generation,
          "a newer texture cannot alias a saved display list");
    check(!memory.source_identity(data.data(), 64).generation, "a short texture does not validate a longer list");
}

void array_aliases() {
    alignas(32) std::array<std::uint8_t, 128> data{};
    HostMemory memory(data.data(), data.size());
    auto* p = data.data() + 1;
    const auto a = memory.address(p, 32), b = memory.address(p, 32, true);
    check(a != b, "aligned window and unaligned arena addresses differ");
    memory.set_array(a, 32, false);
    memory.set_array(b, 32, false);
    const auto x = memory.array_view(a), y = memory.array_view(b);
    memory.note_write(p, 1);
    check(memory.array_view(a).generation != x.generation && memory.array_view(b).generation != y.generation,
          "one write must invalidate both GX addresses of the same bytes");
}

void window_reuse() {
    alignas(32) std::array<std::uint8_t, 128> arena{}, outside{};
    HostMemory memory(arena.data(), arena.size());
    const auto copy = memory.copy_target(arena.data(), 32);
    memory.note_texture(outside.data(), 32, 1);
    const auto old = memory.source_generation(outside.data());
    memory.reset_window();
    outside[0] = 1;
    memory.note_texture(outside.data(), 32, 1);
    check(old && old != memory.source_generation(outside.data()), "a reused allocation gets a fresh generation");
    const auto address = memory.address(outside.data(), 32);
    check(address != copy.address && memory.pointer(address, 32) == outside.data(),
          "the new window does not overwrite a live EFB address");
}
}

int main() {
    try {
        host_arrays();
        write_stamps();
        source_ranges();
        array_aliases();
        window_reuse();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
