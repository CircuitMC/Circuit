// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trial.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <array>
#include <stdexcept>

namespace circuit::gameplay::trial_cell {

enum class Kind : std::uint8_t { none, spawner, vault };
enum class Phase : std::uint8_t { inactive, waiting, active, rewards, ejecting, cooldown, unlocking };
struct State {
    Kind kind{};
    Phase phase{};
    bool ominous{};
};

[[nodiscard]] inline Kind kind(BlockState s) noexcept {
    if (!s.is(BlockType::other)) return {};
    const auto id = registry::block_of(s.registry_state());
    if (!id) return {};
    const auto name = registry::game_name(*id);
    return name == "trial_spawner" ? Kind::spawner : name == "vault" ? Kind::vault : Kind::none;
}
[[nodiscard]] inline bool block(BlockState s) noexcept { return kind(s) != Kind::none; }

inline constexpr std::array<std::string_view, 7> modes{
    "inactive", "waiting_for_players", "active", "waiting_for_reward_ejection", "ejecting_reward", "cooldown", "unlocking"
};

[[nodiscard]] inline State read(BlockState s) {
    State out{kind(s)};
    if (out.kind == Kind::none) return out;
    for (const auto& [k, v] : registry::properties(s.registry_state())) {
        if (k == "ominous") out.ominous = v == "true";
        if (k == "vault_state" || k == "trial_spawner_state") {
            if (v == "ejecting") out.phase = Phase::ejecting;
            else for (std::size_t i = 0; i < modes.size(); ++i) if (modes[i] == v) out.phase = static_cast<Phase>(i);
        }
    }
    return out;
}

[[nodiscard]] inline BlockState update(BlockState old, Phase phase, bool ominous) {
    const auto type = kind(old);
    if (type == Kind::none || std::to_underlying(phase) >= modes.size())
        throw std::invalid_argument("invalid trial update");
    const auto block = *registry::block_of(old.registry_state());
    auto props = registry::properties(old.registry_state());
    for (auto& [k, v] : props) {
        if (k == "ominous") v = ominous ? "true" : "false";
        if (k == "vault_state" || k == "trial_spawner_state")
            v = type == Kind::vault && phase == Phase::ejecting ? "ejecting" : modes[std::to_underlying(phase)];
    }
    return BlockState::registered(registry::state_of(block, props).value());
}

[[nodiscard]] inline bool matches(BlockState state, const contracts::trial::Record& value) noexcept {
    switch (kind(state)) {
    case Kind::vault: return value.vault() != nullptr;
    case Kind::spawner: return value.spawner() != nullptr;
    default: return !value;
    }
}

[[nodiscard]] inline contracts::trial::Record empty(Kind kind) {
    using namespace contracts::trial;
    if (kind == Kind::spawner) {
        static const Record cage(Spawner{});
        return cage;
    }
    if (kind == Kind::vault) {
        static const auto vault = [] {
            Vault data;
            data.key = {items::trial_key, 1};
            return Record(std::move(data));
        }();
        return vault;
    }
    return {};
}
} // namespace circuit::gameplay::trial_cell
