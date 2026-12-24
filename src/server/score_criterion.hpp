// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/score.hpp>
#include <circuit/contracts/statistic_names.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::server {
// Statistic criteria may omit the default namespace on either side:
// "mined:stone" is "minecraft.mined:minecraft.stone".
[[nodiscard]] inline std::string full_criterion(std::string_view value) {
    const auto split = value.find(':');
    if (split == value.npos) return std::string(value);
    const auto qualified = [](std::string_view name) {
        return (name.contains('.') ? std::string{} : std::string("minecraft.")) + std::string(name);
    };
    return qualified(value.substr(0, split)) + ":" + qualified(value.substr(split + 1));
}

[[nodiscard]] inline bool valid_criterion(std::string_view value, int protocol_id) {
    if (!contracts::valid_score_criterion(value)) return false;
    const auto split = value.find(':');
    if (split == value.npos) return true;
    const auto category = value.substr(0, split);
    std::string name{value.substr(split + 1)};
    name[9] = ':';
    const auto* tables = protocol::ContentTables::for_protocol(protocol_id);
    if (!tables) return false;
    if (category == "minecraft.custom")
        return std::ranges::contains(contracts::statistic_names(protocol_id).custom, name);
    if (category == "minecraft.mined") return tables->state_id(name).has_value();
    if (category == "minecraft.killed" || category == "minecraft.killed_by") return tables->entity_type(name).has_value();
    return tables->item_id(name).has_value();
}

} // namespace circuit::server
