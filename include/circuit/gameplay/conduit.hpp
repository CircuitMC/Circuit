// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/time.hpp>
#include <circuit/entity/uuid.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <memory>
#include <optional>

namespace circuit::gameplay::conduit {

// A dormant core can retain its previous target. The attack cycle
// validates the UUID against the nearby, loaded entities on reactivation.
struct State {
    std::optional<entity::Uuid> target{};
    contracts::Tick short_after{};
    bool active{};
    bool operator==(const State&) const = default;
};

// Empty cores share an immutable snapshot. Hot saves include both sound
// fields, while Anvil carries just the optional target.
class Record {
public:
    Record() = default;
    explicit Record(State state) : state_(std::make_shared<const State>(std::move(state))) {}
    [[nodiscard]] static Record idle() {
        static const Record empty(State{});
        return empty;
    }
    explicit operator bool() const noexcept { return bool(state_); }
    const State& operator*() const noexcept { return *state_; }
    const State* operator->() const noexcept { return state_.get(); }
    bool operator==(const Record& other) const noexcept {
        return state_ == other.state_ || (state_ && other.state_ && *state_ == *other.state_);
    }
private:
    std::shared_ptr<const State> state_;
};

[[nodiscard]] inline bool block(BlockState state) noexcept {
    const auto id = state.is(BlockType::other) ? registry::block_of(state.registry_state()) : std::nullopt;
    return id && registry::game_name(*id) == "conduit";
}
// Fluid amount eight also includes falling water. A thinner flow
// allows placement but starts a dry core.
[[nodiscard]] inline bool replaces_plant(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return false;
    const auto id = registry::block_of(state.registry_state());
    if (!id) return false;
    const auto name = registry::game_name(*id);
    return name == "seagrass" || name == "tall_seagrass" || name == "bubble_column";
}
[[nodiscard]] inline bool starts_wet(BlockState state) noexcept {
    return state.is(BlockType::water) ? !state.level() || state.flag() : replaces_plant(state);
}
} // namespace circuit::gameplay::conduit
