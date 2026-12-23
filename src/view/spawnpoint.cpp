// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "command_point.hpp"
#include "../server/command_target.hpp"
#include <charconv>
#include <cmath>
#include <limits>

namespace circuit::view {
namespace {
using namespace contracts;
using namespace command_feedback;
using Fields = std::span<const std::string_view>;

struct Point {
    BlockPos block;
    float angle{};
};

std::expected<Point, CommandError> parse_point(std::string_view text, Fields args, Vec3 origin,
                                               float yaw, float pitch, unsigned pos = 2) {
    const auto fail = [&](Tag reason, std::size_t i) {
        return std::unexpected(CommandError{std::move(reason), args[i].data() - text.data()});
    };
    if (args.size() > pos + 4) return fail(translated("command.unknown.argument"), pos + 4);
    if (args.size() > pos) {
        if (args.size() < pos + 3) return fail(translated("argument.pos3d.incomplete"), pos);
        const bool local = args[pos].starts_with('^');
        for (unsigned i = pos; i < pos + 3; ++i) {
            const auto value = args[i];
            if (value.starts_with('^') != local) return fail(translated("argument.pos.mixed"), i);
            if (local || value.starts_with('~')) continue;
            // A block position permits fractions on relative and local axes
            // only. The shared destination parser also accepts absolute doubles.
            std::int32_t number{};
            const auto end = value.data() + value.size();
            const auto [stop, error] = std::from_chars(value.data(), end, number);
            if (error != std::errc{} || stop != end)
                return fail(translated("parsing.int.invalid", strings({value})), i);
        }
        const auto point = command_point(args.subspan(pos, 3), origin, yaw, pitch, false);
        if (!point) return fail(translated("argument.pos3d.incomplete"), pos);
        origin = *point;
    }
    float angle{};
    if (args.size() == pos + 4) {
        if (!rotation_axis(args[pos + 3], yaw, angle)) return fail(translated("argument.angle.invalid"), pos + 3);
        angle = std::fmod(angle, 360.0f);
        if (angle < -180) angle += 360;
        if (angle >= 180) angle -= 360;
        if (!angle) angle = 0; // canonical positive zero in the command log
    }
    // The spawn domain can extend beyond build height. Protect the floor
    // conversion first, then defer the exact bounds to the replay contract.
    const auto outside = [] { return std::unexpected(CommandError{translated("argument.pos.outofbounds")}); };
    if (!within_border(origin) || origin.y < std::numeric_limits<std::int32_t>::min() ||
        origin.y > std::numeric_limits<std::int32_t>::max()) return outside();
    const auto block = block_of(origin);
    if (!valid_spawn_point(block, angle)) return outside();
    return Point{block, angle};
}

Tag success(Point point, DimensionId dimension, std::size_t count, Tag player) {
    auto values = Tag::list(TagType::compound);
    const auto append = [&](Tag value) {
        auto part = Tag::compound();
        part.set("", std::move(value));
        values.push(std::move(part));
    };
    append(Tag::int_(point.block.x));
    append(Tag::int_(point.block.y));
    append(Tag::int_(point.block.z));
    append(Tag::float_(point.angle));
    append(Tag::string(std::string(dimension_name(dimension))));
    if (count == 1) values.push(std::move(player));
    else append(Tag::int_(static_cast<std::int32_t>(count)));
    auto reply = Tag::compound();
    reply.set("with", std::move(values));
    reply.set("translate", Tag::string(count == 1 ? "commands.spawnpoint.success.single" :
                                                   "commands.spawnpoint.success.multiple"));
    return reply;
}
} // namespace

std::optional<SetWorldSpawn> shared_spawn(std::string_view text, Fields args, Vec3 origin, float yaw, float pitch) {
    const auto point = parse_point(text, args, origin, yaw, pitch, 1);
    if (!point) return {};
    return SetWorldSpawn{point->block, point->angle};
}

std::optional<SetPlayerSpawn> personal_spawn(std::string_view text, Fields args, Vec3 origin, float yaw, float pitch) {
    const auto point = parse_point(text, args, origin, yaw, pitch);
    if (!point) return {};
    return SetPlayerSpawn{{}, point->block, point->angle};
}

void Sessions::spawnpoint_command(Player& sender, std::string_view text, Fields args, DimensionId dimension,
                                  Vec3 origin, float yaw, float pitch, net::Outbox& out) {
    if (permission(sender) < 2 || !current_roster(sender) || illegal_chat_text(text)) return;
    const auto fail = [&](CommandError error) {
        const auto parts = diagnostic(text, error, bundle_.protocol == 772);
        out.send(sender.id, wire_.system_chat(parts.message));
        if (parts.context) out.send(sender.id, wire_.system_chat(*parts.context));
    };
    const auto point = parse_point(text, args, origin, yaw, pitch);
    if (!point) return fail(point.error());
    const std::string_view token = args.size() > 1 ? args[1] : "@s";
    const auto roster = command_roster(token);
    std::vector<const server::CommandPlayer*> selected;
    if (token.starts_with('@')) {
        auto group = server::match_player_selector(token, sender.key(), roster, true, true, origin,
            selector_scores(token), server::SelectorReadiness::current, dimension);
        if (group) selected = std::move(*group);
    } else if (const auto* player = server::command_player_named(token, roster)) {
        selected.push_back(player);
    }
    const auto missing = [&] { return fail({translated("argument.entity.notfound.player")}); };
    if (selected.empty()) return missing();
    const auto player = [&](PlayerKey key) -> const Player& {
        return players_.at(online_.at({key.hi, key.lo}));
    };
    for (const auto* target : selected)
        if (target->key == PlayerKey{} || !current_roster(player(target->key))) return missing();

    // Reserve the full fanout before the first write. The sender's world
    // (or execute-in override), not each target's current world, owns it.
    if (!commands_.can_admit(selected.size())) {
        out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text("Command queue is full.", "red")));
        return;
    }
    const auto first = commands_.next_admission();
    for (const auto* target : selected)
        commands_.admit(SetPlayerSpawn{target->key, point->block, point->angle}, dimension).value();
    auto name = selected.size() == 1 ? display_name(player(selected.front()->key), bundle_.protocol == 772) : Tag{};
    player_notices_.push_back({first, commands_.next_admission() - 1, sender.id,
        wire_.system_chat(success(*point, dimension, selected.size(), std::move(name))), PlayerNotice::Kind::spawnpoint});
}
} // namespace circuit::view
