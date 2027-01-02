// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <map>
#include <string>
#include <utility>
#include <vector>

// The last look at what a command leaves behind. Commands ask `admission`
// before they change a body. Whatever one of them still overlooks would be
// found by the next save, which ends the server, and the log would lead
// every later start to the same place.
namespace circuit::gameplay {

// The bodies and players that one command touches, each as it was before
// the first change. What a command only reads is not in here.
class TouchedState {
public:
    void body(contracts::DimensionId level, const Entity& now) { bodies_.try_emplace({level, now.id}, now); }
    void birth(contracts::DimensionId level, contracts::EntityId id) { births_.emplace_back(level, id); }
    void player(contracts::PlayerKey key, const PlayerInventory* now) {
        if (players_.contains(key)) return;
        players_.emplace(key, now ? std::optional(*now) : std::nullopt);
    }

private:
    friend class StateWard;
    std::map<std::pair<contracts::DimensionId, contracts::EntityId>, Entity> bodies_;
    std::vector<std::pair<contracts::DimensionId, contracts::EntityId>> births_;
    std::map<contracts::PlayerKey, std::optional<PlayerInventory>> players_;
};

// Encloses the changes of one command, in both engines. Only v15 has the
// commands that can bring an odd value into a world.
class StateWard {
public:
    explicit StateWard(RuleContext&);
    ~StateWard();
    StateWard(const StateWard&) = delete;
    StateWard& operator=(const StateWard&) = delete;

    // Whether every body and player that was touched can be saved. If one
    // cannot, all of them are as they were before, births are gone and the
    // refusal is reported. Changes of blocks stay.
    [[nodiscard]] bool settle();

private:
    [[nodiscard]] std::optional<std::string> fault();
    void undo();
    RuleContext& ctx_;
    TouchedState touched_;
    bool open_{};
};
} // namespace circuit::gameplay
