// SPDX-License-Identifier: AGPL-3.0-only
#include "../server/score_wire.hpp"

namespace circuit::server {

std::vector<protocol::Bytes> ScoreWire::snapshot(const Scoreboard& board) const {
    // A definition must precede any reference. An objective occupying several
    // slots still gets only one definition and one copy of its scores.
    std::vector<protocol::Bytes> result;
    const auto& slots = board.slots();
    const auto holders = board.holders();
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto& name = slots[i];
        if (name.empty()) continue;
        bool sent = false;
        for (std::size_t j = 0; j < i; ++j) sent |= slots[j] == name;
        if (sent) continue;
        result.push_back(objective(board, name));
        for (std::size_t j = i; j < slots.size(); ++j)
            if (slots[j] == name) result.push_back(display(j, name));
        const auto& scores = board.objectives().at(name).scores;
        for (const auto& holder : holders)
            if (const auto it = scores.find(holder); it != scores.end())
                result.push_back(score({holder, name}, it->second));
    }
    return result;
}
} // namespace circuit::server
