// SPDX-License-Identifier: AGPL-3.0-only
#include "action_reply.hpp"
#include <circuit/gameplay/effects.hpp>
#include <array>
#include <format>

namespace circuit::server::action_reply {
namespace {
// One target is named, several are counted.
Statement::Word subject(std::span<const EntityTarget> targets) {
    if (targets.size() == 1) return targets.front();
    return static_cast<std::int32_t>(targets.size());
}
std::string form(std::string key, std::span<const EntityTarget> targets) {
    return std::move(key) + (targets.size() == 1 ? ".single" : ".multiple");
}
} // namespace

Statement killed(std::span<const EntityTarget> targets) {
    return {form("commands.kill.success", targets), {subject(targets)}};
}

Statement moved(std::span<const EntityTarget> targets, contracts::Vec3 point) {
    return {form("commands.teleport.success.location", targets),
            {subject(targets), std::format("{:.6f}", point.x), std::format("{:.6f}", point.y), std::format("{:.6f}", point.z)}};
}

Statement moved(std::span<const EntityTarget> targets, const EntityTarget& destination) {
    return {form("commands.teleport.success.entity", targets), {subject(targets), destination}};
}

Statement turned(const EntityTarget& target) { return {"commands.rotate.success", {target}}; }

Statement affected(std::span<const EntityTarget> targets, bool give, std::optional<std::uint8_t> id, std::int32_t duration) {
    Statement result{form(give ? "commands.effect.give.success" : id ? "commands.effect.clear.specific.success"
                                                                     : "commands.effect.clear.everything.success", targets)};
    if (id) result.with.emplace_back(Statement::Phrase{"effect.minecraft." + std::string(gameplay::effects::names()[*id])});
    result.with.push_back(subject(targets));
    if (give) result.with.emplace_back(duration / 20);
    return result;
}

Statement mode(const EntityTarget& player, bool self, std::uint8_t mode) {
    constexpr std::array names{"survival", "creative", "adventure", "spectator"};
    Statement::Phrase name{std::string("gameMode.") + names.at(mode)};
    if (self) return {"commands.gamemode.success.self", {std::move(name)}};
    return {"commands.gamemode.success.other", {player, std::move(name)}};
}

Statement experience(std::span<const EntityTarget> targets, bool set, bool levels, std::int32_t amount) {
    return {form(std::format("commands.experience.{}.{}.success", set ? "set" : "add", levels ? "levels" : "points"), targets),
            {amount, subject(targets)}};
}

Statement experience_read(const EntityTarget& player, bool levels, std::int32_t amount) {
    return {levels ? "commands.experience.query.levels" : "commands.experience.query.points", {player, amount}};
}

Statement home(std::span<const EntityTarget> targets, contracts::BlockPos point, float angle, std::string world) {
    return {form("commands.spawnpoint.success", targets), {point.x, point.y, point.z, angle, std::move(world), subject(targets)}};
}

Statement block_data(contracts::BlockPos point) { return {"commands.data.block.modified", {point.x, point.y, point.z}}; }

Statement world_home(contracts::BlockPos point, float angle) {
    return {"commands.setworldspawn.success", {point.x, point.y, point.z, angle}};
}
} // namespace circuit::server::action_reply
