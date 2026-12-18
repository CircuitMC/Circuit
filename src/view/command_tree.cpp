// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "difficulty.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/packets.hpp>
#include <stdexcept>

namespace circuit::view {
namespace {

// The later parser IDs shift by one between these protocols.
enum class Parser : std::int32_t {
    literal = -1, boolean = 0, integer = 3, entity = 6, position = 8, column = 9, vector = 10, block = 12,
    component = 17, objective = 23, rotation = 28, scoreboard_slot = 29, resource = 35,
    anchor = 37, mode = 41, time = 42
};

struct Node {
    std::string_view name;
    std::uint8_t flags{};
    Parser parser{Parser::literal};
    gameplay::GameRuleRange range{};
    std::vector<std::int32_t> children{};
    std::int32_t redirect{-1};
    std::uint8_t entity_flags{};

    void write(protocol::Writer& out, bool modern) const {
        out.u8(flags).varint(static_cast<std::int32_t>(children.size()));
        for (auto child : children) out.varint(child);
        if (redirect >= 0) out.varint(redirect);
        if (!name.empty()) out.string(name);
        if (parser == Parser::literal) return;
        const auto id = static_cast<std::int32_t>(parser);
        out.varint(id + (modern && parser >= Parser::component ? 1 : 0));
        if (parser == Parser::entity) out.u8(entity_flags);
        if (parser == Parser::time) out.i32(range.min);
        if (parser == Parser::integer) {
            const bool low = range.min != INT32_MIN, high = range.max != INT32_MAX;
            out.u8((low ? 1 : 0) | (high ? 2 : 0));
            if (low) out.i32(range.min);
            if (high) out.i32(range.max);
        }
        if (flags & 0x10) out.string("minecraft:ask_server");
    }
};
} // namespace

net::Bytes local_command_tree(const contracts::VersionBundle& bundle, std::optional<std::uint8_t> difficulty,
                              bool include_seed, bool include_targets, bool include_scores,
                              HudCommands menu, bool include_experience_and_kill) {
    const auto* ids = protocol::PacketIds::for_protocol(bundle.protocol);
    if (!ids) throw std::invalid_argument("unknown protocol for local command tree");
    const bool modern = bundle.protocol == 772;
    std::vector<Node> nodes(1); // root
    const auto add = [&](std::int32_t parent, std::string_view name, bool executable = false,
                         Parser parser = Parser::literal, gameplay::GameRuleRange range = {}) {
        const auto index = static_cast<std::int32_t>(nodes.size());
        nodes[parent].children.push_back(index);
        std::uint8_t flags = parser == Parser::literal ? 1 : 2;
        if (executable) flags |= 4;
        if (modern && parent == 0) flags |= 0x20; // allows restricted
        nodes.push_back({name, flags, parser, range});
        return index;
    };

    constexpr std::uint8_t single = 1, players = 2;
    const auto entity = [&](std::int32_t parent, std::string_view name, bool terminal, std::uint8_t flags) {
        const auto index = add(parent, name, terminal, Parser::entity);
        nodes[index].entity_flags = flags;
        return index;
    };

    // Keep the original order of the supported branches and their children.
    // The version schema already lists rules in declaration order.
    const bool placement = bundle.rules && contracts::has_player_rules(bundle.rules->id);
    const bool targets = placement && include_targets;
    const bool scores = include_scores && bundle.rules && bundle.rules->id == contracts::portal_rules;
    const bool hud = menu != HudCommands::disabled && placement;
    const auto boss = hud && scores ? add(0, "bossbar") : 0;
    const auto settings = difficulty ? add(0, "difficulty", true) : 0;
    const bool actions = targets && include_experience_and_kill;
    const auto experience = actions ? add(0, "experience") : 0;
    if (actions) {
        const auto xp = add(0, "xp");
        nodes[xp].flags |= 8;
        nodes[xp].redirect = experience;
    }
    const auto fill = placement ? add(0, "fill") : 0;
    const auto force = add(0, "forceload");
    const auto mode = targets ? add(0, "gamemode") : 0;
    const auto rule = add(0, "gamerule");
    const auto kill = actions ? add(0, "kill", true) : 0;
    const auto rotate = targets ? add(0, "rotate") : 0;
    const auto scoreboard = scores ? add(0, "scoreboard") : 0;
    if (placement && include_seed) add(0, "seed", true);
    const auto setblock = placement ? add(0, "setblock") : 0;
    const auto teleport = targets ? add(0, "teleport") : 0;
    if (targets) {
        const auto alias = add(0, "tp");
        nodes[alias].flags |= 8;
        nodes[alias].redirect = teleport;
    }
    const auto tellraw = hud ? add(0, "tellraw") : 0;
    const auto time = add(0, "time");
    const auto title = hud ? add(0, "title") : 0;
    const auto weather = add(0, "weather");
    const bool reads = boss && menu == HudCommands::with_queries;
    const bool dynamic = reads || (boss && menu == HudCommands::with_completions);
    const auto create = boss ? add(boss, "add") : 0;
    const auto erase = dynamic ? add(boss, "remove") : 0;
    // In 769 the objectives and boss bar list edges share one terminal.
    const auto shared_list = static_cast<std::int32_t>(nodes.size());
    if (reads) add(boss, "list", true);
    else if (scores && !modern) nodes.push_back({"list", 5});
    const auto update = dynamic ? add(boss, "set") : 0;
    const auto inspect = reads ? add(boss, "get") : 0;
    if (difficulty)
        for (auto name : difficulty_names) add(settings, name, true);
    const auto grant = actions ? add(experience, "add") : 0;
    const auto assign = actions ? add(experience, "set") : 0;
    const auto inspect_xp = actions ? add(experience, "query") : 0;
    const auto first = placement ? add(fill, "from", false, Parser::position) : 0;
    const auto load = add(force, "add");
    const auto remove = add(force, "remove");
    const auto query = add(force, "query", true);
    const auto game_mode = targets ? add(mode, "gamemode", true, Parser::mode) : 0;
    std::vector<std::pair<std::int32_t, const contracts::GameRule*>> rules;
    for (const auto& r : bundle.schema.game_rules)
        if (!r.experimental) rules.emplace_back(add(rule, r.name, true), &r);

    if (actions) entity(kill, "targets", true, 0);

    // In 769 the unbounded integer leaf is shared with an earlier command
    // outside this projection. It still precedes the column arguments.
    const auto shared = static_cast<std::int32_t>(nodes.size());
    if (!modern) nodes.push_back({"value", 6, Parser::integer});
    const auto rotate_target = targets ? entity(rotate, "target", false, single) : 0;
    const auto objectives = scores ? add(scoreboard, "objectives") : 0;
    const auto holders = scores ? add(scoreboard, "players") : 0;
    const auto pos = placement ? add(setblock, "pos", false, Parser::position) : 0;
    std::int32_t who{};
    if (targets) {
        add(teleport, "location", true, Parser::vector);
        entity(teleport, "destination", true, single);
        who = entity(teleport, "targets", false, 0);
    }
    const auto readers = hud ? entity(tellraw, "targets", false, players) : 0;
    const auto set = add(time, "set");
    const auto increase = add(time, "add");
    const auto read = add(time, "query");
    const auto viewers = hud ? entity(title, "targets", false, players) : 0;
    const auto clear = add(weather, "clear", true);
    const auto rain = add(weather, "rain", true);
    const auto thunder = add(weather, "thunder", true);

    // The 769 players literal also belongs to an earlier branch outside
    // this projection. Preserve the index even without that branch.
    const auto shared_players = static_cast<std::int32_t>(nodes.size());
    if (reads && !modern) nodes.push_back({"players", 5});
    const auto id = boss ? add(create, "id", false, Parser::resource) : 0;
    const auto existing = [&](std::int32_t parent, bool terminal) {
        const auto node = add(parent, "id", terminal, Parser::resource);
        nodes[node].flags |= 0x10;
        return node;
    };
    if (dynamic) existing(erase, true);
    const auto target_bar = dynamic ? existing(update, false) : 0;
    const auto source_bar = reads ? existing(inspect, false) : 0;
    const auto recipients = actions ? entity(grant, "target", false, players) : 0;
    const auto assignees = actions ? entity(assign, "target", false, players) : 0;
    const auto measured = actions ? entity(inspect_xp, "target", false, single | players) : 0;
    const auto last = placement ? add(first, "to", false, Parser::position) : 0;
    const auto from = add(load, "from", true, Parser::column);
    const auto clear_from = add(remove, "from", true, Parser::column);
    add(remove, "all", true);
    add(query, "pos", true, Parser::column);
    if (targets) entity(game_mode, "target", true, players);
    for (const auto& [parent, r] : rules) {
        if (r->type == contracts::GameRuleType::boolean) {
            add(parent, "value", true, Parser::boolean);
        } else {
            const auto range = gameplay::game_rule_range(r->name);
            if (!modern && range.min == INT32_MIN && range.max == INT32_MAX)
                nodes[parent].children.push_back(shared);
            else add(parent, "value", true, Parser::integer, range);
        }
    }
    std::int32_t rotate_facing{}, location{};
    if (targets) {
        add(rotate_target, "rotation", true, Parser::rotation);
        rotate_facing = add(rotate_target, "facing");
    }
    std::int32_t modify{}, drop{}, display{};
    if (scores) {
        if (modern) add(objectives, "list", true);
        else nodes[objectives].children.push_back(shared_list);
        modify = add(objectives, "modify");
        drop = add(objectives, "remove");
        display = add(objectives, "setdisplay");
        add(holders, "list", true);
    }
    if (placement) add(pos, "block", true, Parser::block);
    if (targets) {
        location = add(who, "location", true, Parser::vector);
        entity(who, "destination", true, single);
    }
    if (hud) add(readers, "message", true, Parser::component);
    const auto day = add(set, "day", true);
    add(set, "noon", true);
    add(set, "night", true);
    add(set, "midnight", true);
    add(set, "time", true, Parser::time, {0});
    add(increase, "time", true, Parser::time, {0});
    add(read, "daytime", true);
    add(read, "gametime", true);
    // Only 769 reuses the literal from "time set day".
    if (modern) add(read, "day", true);
    else nodes[read].children.push_back(day);
    std::int32_t main_title{}, subtitle{}, actionbar{}, times{};
    if (hud) {
        add(viewers, "clear", true);
        add(viewers, "reset", true);
        main_title = add(viewers, "title");
        subtitle = add(viewers, "subtitle");
        actionbar = add(viewers, "actionbar");
        times = add(viewers, "times");
    }
    for (auto parent : {clear, rain, thunder}) add(parent, "duration", true, Parser::time, {1});

    if (boss) add(id, "name", true, Parser::component);
    std::int32_t name{}, color{}, style{}, value{}, maximum{}, visible{}, audience{};
    if (dynamic) {
        name = add(target_bar, "name");
        color = add(target_bar, "color");
        style = add(target_bar, "style");
        value = add(target_bar, "value");
        maximum = add(target_bar, "max");
        visible = add(target_bar, "visible");
        audience = add(target_bar, "players", true);
    }
    if (reads) {
        for (auto field : {"value", "max", "visible"}) add(source_bar, field, true);
        if (modern) add(source_bar, "players", true);
        else nodes[source_bar].children.push_back(shared_players);
    }
    const auto units = [&](std::int32_t parent) {
        add(parent, "points", true);
        add(parent, "levels", true);
    };
    const auto delta = actions ? add(recipients, "amount", true, Parser::integer) : 0;
    const auto amount = actions ? add(assignees, "amount", true, Parser::integer, {0}) : 0;
    if (actions) {
        units(measured);
        if (!modern) {
            // In 769 both amounts reuse the query's unit literals.
            nodes[delta].children = nodes[measured].children;
            nodes[amount].children = nodes[measured].children;
        }
    }
    if (placement) add(last, "block", true, Parser::block);
    add(from, "to", true, Parser::column);
    add(clear_from, "to", true, Parser::column);
    // Project in declaration order even when only one of the two
    // command groups is enabled. These depths interleave on both releases.
    std::int32_t subject{}, modify_target{}, slot{}, look{}, facing{}, render{}, destination{};
    if (targets) {
        subject = add(rotate_facing, "entity");
        add(rotate_facing, "facingLocation", true, Parser::vector);
    }
    if (scores) {
        modify_target = add(modify, "objective", false, Parser::objective);
        add(drop, "objective", true, Parser::objective);
        slot = add(display, "slot", true, Parser::scoreboard_slot);
    }
    if (targets) {
        add(location, "rotation", true, Parser::rotation);
        facing = add(location, "facing");
    }
    if (hud)
        for (auto parent : {main_title, subtitle, actionbar}) add(parent, "title", true, Parser::component);
    const auto fade_in = hud ? add(times, "fadeIn", false, Parser::time, {0}) : 0;
    if (dynamic) {
        add(name, "name", true, Parser::component);
        for (auto text : {"pink", "blue", "red", "green", "yellow", "purple", "white"}) add(color, text, true);
        for (auto text : {"progress", "notched_6", "notched_10", "notched_12", "notched_20"}) add(style, text, true);
        add(value, "value", true, Parser::integer, {0});
        add(maximum, "max", true, Parser::integer, {1});
        add(visible, "visible", true, Parser::boolean);
        entity(audience, "targets", true, players);
    }
    if (actions && modern) {
        units(delta);
        units(amount);
    }
    if (targets) look = entity(subject, "facingEntity", true, single);
    if (scores) {
        render = add(modify_target, "rendertype");
        add(slot, "objective", true, Parser::objective);
    }
    if (targets) {
        destination = add(facing, "entity");
        add(facing, "facingLocation", true, Parser::vector);
    }
    const auto stay = hud ? add(fade_in, "stay", false, Parser::time, {0}) : 0;
    if (targets) add(look, "facingAnchor", true, Parser::anchor);
    if (scores) {
        add(render, "integer", true);
        add(render, "hearts", true);
    }
    const auto destination_player = targets ? entity(destination, "facingEntity", true, single) : 0;
    if (hud) add(stay, "fadeOut", true, Parser::time, {0});
    if (targets) add(destination_player, "facingAnchor", true, Parser::anchor);

    protocol::Writer out;
    out.varint(ids->id(protocol::State::play, protocol::Bound::clientbound, "commands"));
    out.varint(static_cast<std::int32_t>(nodes.size()));
    for (const auto& node : nodes) node.write(out, modern);
    return out.varint(0).take();
}

} // namespace circuit::view
