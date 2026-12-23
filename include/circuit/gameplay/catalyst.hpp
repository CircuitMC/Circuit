// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <memory>
#include <optional>
#include <vector>

namespace circuit::gameplay::catalyst {
struct Cursor {
    contracts::BlockPos pos{};
    std::uint16_t charge{}, update_delay{}, decay_delay{};
    // Missing before the first move. A known empty face set is distinct.
    std::optional<std::uint8_t> faces{};
    bool operator==(const Cursor&) const = default;
};

using Cursors = std::vector<Cursor>;

class Record {
public:
    Record() = default;
    explicit Record(Cursors value) : value_(std::make_shared<const Cursors>(std::move(value))) {}
    [[nodiscard]] static Record idle() {
        static const Record empty(Cursors{});
        return empty;
    }
    explicit operator bool() const noexcept { return bool(value_); }
    const Cursors& operator*() const noexcept { return *value_; }
    const Cursors* operator->() const noexcept { return value_.get(); }
    bool operator==(const Record& other) const noexcept {
        return value_ == other.value_ || (value_ && other.value_ && *value_ == *other.value_);
    }
private:
    std::shared_ptr<const Cursors> value_;
};

[[nodiscard]] inline bool block(BlockState s) noexcept {
    const auto id = s.is(BlockType::other) ? registry::block_of(s.registry_state()) : std::nullopt;
    return id && registry::game_name(*id) == "sculk_catalyst";
}
} // namespace circuit::gameplay::catalyst
