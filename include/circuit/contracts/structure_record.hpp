// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/components.hpp>
#include <circuit/contracts/ids.hpp>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

// A saved structure: the blocks of a box with their contents and the entities
// in it. Block contents and entities stay in the save format of the owning
// version (network NBT); the simulation places and collects them through the
// host's reader (gameplay/template_host.hpp).
namespace circuit::contracts::editor {

struct Template {
    // Circuit capacity. The buttons of a structure block save at most 48
    // blocks to a side; a detected size can be larger.
    static constexpr std::size_t max_cells = 1u << 18;
    static constexpr std::size_t max_actors = 4096;
    static constexpr std::size_t max_bytes = 32u << 20; // 48 blocks to a side, each with contents like a sign

    struct Cell {
        std::uint16_t x{}, y{}, z{};
        std::uint16_t state{}; // index into every palette
        std::uint32_t data{};  // index into `data` plus one, or 0
        bool operator==(const Cell&) const = default;
    };
    struct Actor {
        Vec3 at;       // from the lowest corner
        BlockPos cell; // its block, or the block a hanging entity is in
        Blob data;
        bool operator==(const Actor&) const = default;
    };
    BlockPos size{};
    std::string author;
    // Encoded block states. A file may hold several palettes of equal length,
    // of which a placement uses one.
    std::vector<std::vector<std::uint32_t>> palettes;
    std::vector<Cell> cells; // in the order of placement
    std::vector<Blob> data;
    std::vector<Actor> actors;

    [[nodiscard]] bool valid() const;
    [[nodiscard]] std::size_t bytes() const noexcept; // approximate memory
    bool operator==(const Template&) const = default;
};
using TemplateHandle = std::shared_ptr<const Template>;

[[nodiscard]] std::vector<std::byte> encode(const Template&);
[[nodiscard]] std::optional<Template> decode_template(std::span<const std::byte>);

// The templates a world knows apart from its data packs: those that its
// structure blocks saved and those its operators loaded from files. They win
// over a template of the same name in a pack.
class TemplateLibrary {
public:
    static constexpr std::size_t max_templates = 4096;
    static constexpr std::size_t max_bytes = 64u << 20;
    struct Entry {
        TemplateHandle value;
        std::uint64_t hash{}; // of its encoded form
    };
    using Entries = std::map<std::string, Entry, std::less<>>;

    [[nodiscard]] TemplateHandle find(std::string_view name) const;
    // False when the name is no file name or the library is full.
    bool store(std::string name, TemplateHandle value);
    // Whether the name can be a file beside the others: "a" is the file
    // "a.nbt", which cannot also be the directory of "a.nbt/b".
    [[nodiscard]] bool writable(std::string_view name) const;
    [[nodiscard]] const Entries& entries() const noexcept;
    [[nodiscard]] bool empty() const noexcept { return !entries_; }
    bool operator==(const TemplateLibrary&) const;
private:
    // Shared between adjacent snapshots; a change replaces the map.
    std::shared_ptr<const Entries> entries_;
    std::size_t bytes_{};
};
} // namespace circuit::contracts::editor
