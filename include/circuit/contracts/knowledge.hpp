// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace circuit::contracts {

// Stable resource names travel with the player. Display and crafting
// numbers are local to a particular set of loaded data packs.
struct KnowledgeData {
    std::array<bool, 8> settings{};
    std::map<std::string, bool> recipes; // true while the entry is highlighted
    using Criteria = std::map<std::string, std::int64_t>; // UTC milliseconds
    std::map<std::string, Criteria> advancements;
    bool operator==(const KnowledgeData&) const = default;
};

// One immutable value can be shared by adjacent ticks, queued inputs,
// command previews, the current inventory and saved snapshots.
class Knowledge {
    struct State {
        KnowledgeData data;
        std::vector<std::byte> bytes;
    };
    std::shared_ptr<const State> state_;
public:
    static constexpr std::size_t max_bytes = 2u << 20;
    static constexpr std::size_t max_entries = 65536;
    static constexpr std::size_t max_criterion_bytes = 1024;

    [[nodiscard]] static std::optional<Knowledge> make(KnowledgeData data);
    [[nodiscard]] static std::optional<Knowledge> read(std::span<const std::byte> bytes);
    [[nodiscard]] bool empty() const noexcept { return !state_; }
    [[nodiscard]] const KnowledgeData& data() const noexcept;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;
    [[nodiscard]] bool operator==(const Knowledge& other) const noexcept {
        return state_ == other.state_ || (state_ && other.state_ && state_->bytes == other.state_->bytes);
    }
};
} // namespace circuit::contracts
