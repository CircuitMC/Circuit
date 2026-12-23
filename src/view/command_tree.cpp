// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "../server/access_command.hpp"
#include "effect_options.hpp"
#include "command_help.hpp"
#include "difficulty.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/packets.hpp>
#include <algorithm>
#include <stdexcept>

namespace circuit::view {
namespace menu_detail {

// The later parser IDs shift by one between these protocols.
enum class Parser : std::int32_t {
    tick_rate = -4, phrase = -3, word = -2, literal = -1, boolean = 0, decimal = 1, scale = 2, integer = 3, greedy = 5, entity = 6, profile = 7, position = 8, column = 9, vector = 10, block = 12,
    stack = 14, predicate = 15, color = 16, component = 17, style = 18, message = 19, nbt = 20, nbt_tag = 21, nbt_path = 22, objective = 23, criteria = 24, operation = 25, particle = 26, angle = 27, rotation = 28, scoreboard_slot = 29, score_holder = 30, team = 32, item_slot = 33, resource = 35,
    anchor = 37, mode = 41, time = 42, structure = 44, attribute = 45, recipe = 46, advancement = 47, loot_table = 50, dialog = 54, hex_color = 55
};

struct Node {
    std::string name;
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
        const auto id = static_cast<std::int32_t>(parser == Parser::advancement ? Parser::recipe : parser);
        if (parser == Parser::tick_rate) out.varint(1).u8(3).f32(1.0f).f32(10000.0f);
        else if (parser == Parser::word) out.varint(5).varint(0);
        else if (parser == Parser::phrase) out.varint(5).varint(1);
        else if (parser == Parser::loot_table) out.varint(modern ? 52 : 50);
        else if (parser == Parser::hex_color) out.varint(17);
        else out.varint(id + (modern && parser >= Parser::component ? 1 : 0));
        if (parser == Parser::greedy) out.varint(2); // brigadier:string, greedy phrase
        if (parser == Parser::entity || parser == Parser::score_holder) out.u8(entity_flags);
        if (parser == Parser::scale) out.u8(0); // unbounded Brigadier double
        if (parser == Parser::structure) out.string("minecraft:worldgen/structure");
        if (parser == Parser::attribute) out.string("minecraft:attribute");
        if (parser == Parser::recipe) out.string("minecraft:recipe");
        if (parser == Parser::advancement) out.string("minecraft:advancement");
        if (parser == Parser::time) out.i32(range.min);
        if (parser == Parser::decimal) {
            out.u8(range.max == INT32_MAX ? 1 : 3).f32(0);
            if (range.max != INT32_MAX) out.f32(static_cast<float>(range.max));
        }
        if (parser == Parser::integer) {
            const bool low = range.min != INT32_MIN, high = range.max != INT32_MAX;
            out.u8((low ? 1 : 0) | (high ? 2 : 0));
            if (low) out.i32(range.min);
            if (high) out.i32(range.max);
        }
        if (flags & 0x10)
            out.string(name == "sound" ? "minecraft:available_sounds" : "minecraft:ask_server");
    }
};
} // namespace menu_detail

struct CommandHelp {
    std::vector<menu_detail::Node> nodes;
    bool messages;
    ExtraCommands extra;
    bool adventure;
};

bool message_commands(const CommandHelp& help) { return help.messages; }
bool default_mode_command_enabled(const CommandHelp& help) { return help.extra.default_mode; }
bool clear_command_enabled(const CommandHelp& help) { return help.extra.clear; }
bool give_command_enabled(const CommandHelp& help) { return help.extra.give; }
bool loot_command_enabled(const CommandHelp& help) { return help.extra.loot; }
bool data_commands(const CommandHelp& help) { return help.extra.data; }
bool storage_commands(const CommandHelp& help) { return help.extra.storage; }
bool player_data_commands(const CommandHelp& help) { return help.extra.player_data; }
bool entity_data_commands(const CommandHelp& help) { return help.extra.entity_data; }
bool criteria_commands(const CommandHelp& help) { return help.extra.criteria; }
bool team_commands(const CommandHelp& help) { return help.extra.teams; }
bool locate_commands(const CommandHelp& help) { return help.extra.locate; }
bool block_target_commands(const CommandHelp& help) { return help.extra.block_target; }
bool block_source_commands(const CommandHelp& help) { return help.extra.block_source; }
bool item_commands(const CommandHelp& help) { return help.extra.items; }
bool attribute_commands(const CommandHelp& help) { return help.extra.attributes; }
bool spectate_commands(const CommandHelp& help) { return help.extra.spectate; }
bool recipe_commands(const CommandHelp& help) { return help.extra.recipes; }
bool personal_spawn_command(const CommandHelp& help) { return help.extra.spawnpoint; }
bool effect_commands(const CommandHelp& help) { return help.extra.effects; }

namespace {
using menu_detail::Node;
using menu_detail::Parser;

std::string label(const Node& node) {
    return node.parser == Parser::literal ? node.name : "<" + node.name + ">";
}

std::string usage(const std::vector<Node>& nodes, const Node& node, bool optional, bool brief = false) {
    auto text = label(node);
    if (optional) text = "[" + text + "]";
    if (brief) return text;
    if (node.redirect >= 0) return text + " -> " + nodes[node.redirect].name;
    if (node.children.empty()) return text;
    const bool terminal = node.flags & 4;
    if (node.children.size() == 1)
        return text + " " + usage(nodes, nodes[node.children.front()], terminal, terminal);
    text += terminal ? " [" : " (";
    for (const auto child : node.children) text += label(nodes[child]) + "|";
    text.back() = terminal ? ']' : ')';
    return text;
}

// Follow declared literals and unambiguous arguments. Do not run or
// resolve the requested command (including player selectors).
const Node* descend(const CommandHelp& help, const Node& node, std::string_view word) {
    const auto& nodes = help.nodes;
    const Node* argument{};
    for (const auto index : node.children) {
        const auto& child = nodes[index];
        if (child.parser == Parser::literal) {
            if (child.name == word) return &child;
        } else if (child.parser == Parser::mode) {
            if (word == "survival" || word == "creative" || word == "spectator" ||
                (help.adventure && word == "adventure")) argument = &child;
        } else if (node.children.size() == 1 &&
                   (child.parser == Parser::entity || child.parser == Parser::profile || child.parser == Parser::greedy ||
                    child.parser == Parser::message || child.parser == Parser::resource ||
                    child.parser == Parser::advancement || child.parser == Parser::loot_table ||
                    child.parser == Parser::structure ||
                    child.parser == Parser::predicate || child.parser == Parser::nbt_path ||
                    child.parser == Parser::nbt || child.parser == Parser::nbt_tag ||
                    (child.parser == Parser::integer && help.extra.storage &&
                     (child.name == "index" || child.name == "start" || child.name == "end")) ||
                    child.parser == Parser::stack || child.parser == Parser::item_slot ||
                    child.parser == Parser::attribute || child.parser == Parser::scale ||
                    child.parser == Parser::operation || child.parser == Parser::criteria ||
                    child.parser == Parser::style || child.parser == Parser::word || child.parser == Parser::phrase ||
                    child.parser == Parser::score_holder ||
                    child.parser == Parser::color || child.parser == Parser::team ||
                    child.parser == Parser::particle || child.parser == Parser::objective)) {
            argument = &child;
        }
    }
    return argument;
}

OperatorMenu build_menu(const contracts::VersionBundle& bundle, std::optional<std::uint8_t> difficulty,
                        bool include_seed, bool include_targets, bool include_scores,
                        HudCommands menu, bool include_experience_and_kill, bool directory, bool messages = false,
                        ExtraCommands extra = {}) {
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
        // These public literals have ordinary flags on both operator trees.
        if (modern && parent == 0 && name != "help" && name != "list" && name != "me" &&
            name != "msg" && name != "tell" && name != "w" && name != "tm" && name != "teammsg" && name != "trigger") flags |= 0x20;
        nodes.push_back({std::string(name), flags, parser, range});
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
    extra.attributes = extra.attributes && targets;
    const auto attribute = extra.attributes ? add(0, "attribute") : 0;
    const auto boss = hud && scores ? add(0, "bossbar") : 0;
    extra.clear = extra.clear && targets;
    const auto clear_items = extra.clear ? add(0, "clear", true) : 0;
    extra.data = extra.data && targets && bundle.rules->id == contracts::portal_rules;
    extra.player_data = extra.data && extra.player_data;
    extra.entity_data = extra.player_data && extra.entity_data;
    extra.storage = extra.data && extra.storage && scores;
    const auto data = extra.data ? add(0, "data") : 0;
    extra.default_mode = extra.default_mode && targets && bundle.rules->id == contracts::portal_rules;
    const auto default_mode = extra.default_mode ? add(0, "defaultgamemode") : 0;
    extra.dialogs = extra.dialogs && modern && hud;
    const auto dialog = extra.dialogs ? add(0, "dialog") : 0;
    const auto settings = difficulty ? add(0, "difficulty", true) : 0;
    const auto emote = messages && targets ? add(0, "me") : 0;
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
    extra.give = extra.give && targets && bundle.rules->id == contracts::portal_rules;
    const auto give = extra.give ? add(0, "give") : 0;
    extra.loot = extra.loot && targets && bundle.rules->id == contracts::portal_rules;
    const auto loot = extra.loot ? add(0, "loot") : 0;
    const auto help = directory && targets ? add(0, "help", true) : 0;
    extra.items = extra.items && targets;
    extra.block_source = extra.block_source && extra.items && bundle.rules->id == contracts::portal_rules;
    extra.block_target = extra.block_target && extra.block_source;
    const auto item = extra.items ? add(0, "item") : 0;
    const auto kill = actions ? add(0, "kill", true) : 0;
    const auto list = directory && targets ? add(0, "list", true) : 0;
    const auto whisper = messages && targets ? add(0, "msg") : 0;
    if (whisper) {
        for (auto name : {"tell", "w"}) {
            const auto alias = add(0, name);
            nodes[alias].flags |= 8;
            nodes[alias].redirect = whisper;
        }
    }
    const auto particle = extra.effects && targets ? add(0, "particle") : 0;
    const auto play = extra.effects && targets ? add(0, "playsound") : 0;
    extra.recipes = extra.recipes && targets;
    const auto recipe = extra.recipes ? add(0, "recipe") : 0;
    extra.advancements = extra.advancements && extra.recipes && bundle.rules->id == contracts::portal_rules;
    const auto advancement = extra.advancements ? add(0, "advancement") : 0;
    extra.locate = extra.locate && targets && scores;
    const auto locate = extra.locate ? add(0, "locate") : 0;
    const auto rotate = targets ? add(0, "rotate") : 0;
    const auto announce = messages && targets ? add(0, "say") : 0;
    const auto scoreboard = scores ? add(0, "scoreboard") : 0;
    if (placement && include_seed) add(0, "seed", true);
    const auto setblock = placement ? add(0, "setblock") : 0;
    extra.spawnpoint = extra.spawnpoint && targets && bundle.rules->id == contracts::portal_rules;
    const auto world_spawn = extra.spawnpoint ? add(0, "setworldspawn", true) : 0;
    const auto personal_spawn = extra.spawnpoint ? add(0, "spawnpoint", true) : 0;
    extra.spectate = extra.spectate && targets;
    const auto spectate = extra.spectate ? add(0, "spectate", true) : 0;
    const auto stop = extra.effects && targets ? add(0, "stopsound") : 0;
    extra.teams = extra.teams && scores && targets;
    const auto team = extra.teams ? add(0, "team") : 0;
    const auto team_chat = team && messages ? add(0, "teammsg") : 0;
    const auto teleport = targets ? add(0, "teleport") : 0;
    if (targets) {
        const auto alias = add(0, "tp");
        nodes[alias].flags |= 8;
        nodes[alias].redirect = teleport;
    }
    const auto tellraw = hud ? add(0, "tellraw") : 0;
    const auto time = add(0, "time");
    const auto title = hud ? add(0, "title") : 0;
    if (team_chat) {
        const auto alias = add(0, "tm");
        nodes[alias].flags |= 8;
        nodes[alias].redirect = team_chat;
    }
    const auto transfer = extra.transfer && targets ? add(0, "transfer") : 0;
    extra.criteria = extra.criteria && scores;
    const auto trigger = extra.criteria ? add(0, "trigger") : 0;
    extra.waypoints = extra.waypoints && modern && targets && bundle.rules->id == contracts::portal_rules;
    const auto waypoint = extra.waypoints ? add(0, "waypoint") : 0;
    const auto weather = add(0, "weather");
    const bool reads = boss && menu == HudCommands::with_queries;
    const bool dynamic = reads || (boss && menu == HudCommands::with_completions);
    const auto attribute_target = attribute ? entity(attribute, "target", false, single) : 0;
    const auto create = boss ? add(boss, "add") : 0;
    const auto erase = dynamic ? add(boss, "remove") : 0;
    // In 769 the objectives and boss bar list edges share one terminal.
    const auto shared_list = static_cast<std::int32_t>(nodes.size());
    if (reads) add(boss, "list", true);
    else if (scores && !modern) nodes.push_back({"list", 5});
    const auto update = dynamic ? add(boss, "set") : 0;
    const auto inspect = reads ? add(boss, "get") : 0;
    const auto clearing = clear_items ? entity(clear_items, "targets", true, players) : 0;
    const auto data_merge = extra.storage ? add(data, "merge") : 0;
    const auto data_get = data ? add(data, "get") : 0;
    const auto data_remove = extra.storage ? add(data, "remove") : 0;
    const auto data_modify = extra.storage ? add(data, "modify") : 0;
    if (default_mode) add(default_mode, "gamemode", true, Parser::mode);
    if (difficulty)
        for (auto name : difficulty_names) add(settings, name, true);
    if (emote) add(emote, "action", true, Parser::message);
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
        if (gameplay::game_rule_enabled(r, extra.minecart_improvements))
            rules.emplace_back(add(rule, r.name, true), &r);

    const auto giving = give ? entity(give, "targets", false, players) : 0;
    if (help) add(help, "command", true, Parser::greedy);
    const auto replace = item ? add(item, "replace") : 0;
    if (actions) entity(kill, "targets", true, 0);
    if (list) add(list, "uuids", true);

    const auto whisper_targets = whisper ? entity(whisper, "targets", false, players) : 0;
    const auto sound = [&](std::int32_t parent) {
        const auto option = add(parent, "sound", true, Parser::resource);
        nodes[option].flags |= 0x10;
        return option;
    };
    const auto particle_name = particle ? add(particle, "name", true, Parser::particle) : 0;
    const auto event = play ? sound(play) : 0;
    const auto give_recipe = recipe ? add(recipe, "give") : 0;
    const auto take_recipe = recipe ? add(recipe, "take") : 0;
    // In 769 the unbounded integer leaf is shared with an earlier command
    // outside this projection. It still precedes the column arguments.
    const auto shared = static_cast<std::int32_t>(nodes.size());
    if (!modern) nodes.push_back({"value", 6, Parser::integer});
    const auto rotate_target = targets ? entity(rotate, "target", false, single) : 0;
    if (announce) add(announce, "message", true, Parser::message);
    const auto objectives = scores ? add(scoreboard, "objectives") : 0;
    const auto holders = scores ? add(scoreboard, "players") : 0;
    const auto pos = placement ? add(setblock, "pos", false, Parser::position) : 0;
    const auto center = world_spawn ? add(world_spawn, "pos", true, Parser::position) : 0;
    const auto respawning = personal_spawn ? entity(personal_spawn, "targets", true, players) : 0;
    const auto camera = spectate ? entity(spectate, "target", true, single) : 0;
    const auto stop_targets = stop ? entity(stop, "targets", true, players) : 0;
    std::int32_t who{};
    if (targets) {
        add(teleport, "location", true, Parser::vector);
        entity(teleport, "destination", true, single);
        who = entity(teleport, "targets", false, 0);
    }
    std::int32_t team_list{}, team_add{}, team_remove{}, team_empty{}, team_join{}, team_leave{}, team_modify{};
    if (team) {
        team_list = add(team, "list", true);
        team_add = add(team, "add");
        team_remove = add(team, "remove");
        team_empty = add(team, "empty");
        team_join = add(team, "join");
        team_leave = add(team, "leave");
        team_modify = add(team, "modify");
        if (team_chat) add(team_chat, "message", true, Parser::message);
    }
    if (extra.dialogs) {
        const auto show = add(dialog, "show");
        const auto clear = add(dialog, "clear");
        const auto audience = entity(show, "targets", false, players);
        entity(clear, "targets", true, players);
        add(audience, "dialog", true, Parser::dialog);
    }
    const auto readers = hud ? entity(tellraw, "targets", false, players) : 0;
    const auto set = add(time, "set");
    const auto increase = add(time, "add");
    const auto read = add(time, "query");
    const auto viewers = hud ? entity(title, "targets", false, players) : 0;
    if (transfer) {
        const auto host = add(transfer, "hostname", true, Parser::phrase);
        const auto port = add(host, "port", true, Parser::integer, {1, 65535});
        entity(port, "players", true, players);
    }
    if (waypoint) {
        add(waypoint, "list", true);
        const auto target = entity(add(waypoint, "modify"), "waypoint", false, single);
        const auto color = add(target, "color");
        const auto style = add(target, "style");
        add(color, "color", true, Parser::color);
        add(add(color, "hex"), "color", true, Parser::hex_color);
        add(color, "reset", true);
        add(style, "reset", true);
        add(add(style, "set"), "style", true, Parser::resource);
    }
    const auto clear = add(weather, "clear", true);
    const auto rain = add(weather, "rain", true);
    const auto thunder = add(weather, "thunder", true);

    // The 769 players literal also belongs to an earlier branch outside
    // this projection. Preserve the index even without that branch.
    const auto shared_players = static_cast<std::int32_t>(nodes.size());
    if (reads && !modern) nodes.push_back({"players", 5});
    const auto property = attribute ? add(attribute_target, "attribute", false, Parser::attribute) : 0;
    const auto id = boss ? add(create, "id", false, Parser::resource) : 0;
    const auto existing = [&](std::int32_t parent, bool terminal) {
        const auto node = add(parent, "id", terminal, Parser::resource);
        nodes[node].flags |= 0x10;
        return node;
    };
    if (dynamic) existing(erase, true);
    const auto target_bar = dynamic ? existing(update, false) : 0;
    const auto source_bar = reads ? existing(inspect, false) : 0;
    const auto predicate = clearing ? add(clearing, "item", true, Parser::predicate) : 0;
    const auto merge_storage = data_merge ? add(data_merge, "storage") : 0;
    const auto data_entity = extra.player_data ? add(data_get, "entity") : 0;
    const auto data_block = data ? add(data_get, "block") : 0;
    const auto data_storage = extra.storage ? add(data_get, "storage") : 0;
    const auto remove_storage = data_remove ? add(data_remove, "storage") : 0;
    const auto modify_storage = data_modify ? add(data_modify, "storage") : 0;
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
    const auto gift = give ? add(giving, "item", true, Parser::stack) : 0;
    const auto replace_block = extra.block_target ? add(replace, "block") : 0;
    const auto replace_entity = replace ? add(replace, "entity") : 0;
    if (whisper_targets) add(whisper_targets, "message", true, Parser::message);
    const auto members = [&](std::int32_t branch) {
        const auto field = add(branch, "members", true, Parser::score_holder);
        nodes[field].entity_flags = 1;
        nodes[field].flags |= 0x10;
    };
    std::int32_t new_team{}, join_team{}, modify_team{};
    if (team) {
        add(team_list, "team", true, Parser::team);
        new_team = add(team_add, "team", true, Parser::word);
        add(team_remove, "team", true, Parser::team);
        add(team_empty, "team", true, Parser::team);
        join_team = add(team_join, "team", true, Parser::team);
        members(team_leave);
        modify_team = add(team_modify, "team", false, Parser::team);
    }
    const auto effect_pos = particle ? add(particle_name, "pos", true, Parser::vector) : 0;
    std::vector<std::int32_t> playing, stopping;
    const auto categories = server::effect_data::sources(bundle.protocol);
    if (play) for (const auto source : categories) playing.push_back(add(event, source, true));
    const auto give_to = recipe ? entity(give_recipe, "targets", false, players) : 0;
    const auto take_from = recipe ? entity(take_recipe, "targets", false, players) : 0;
    std::int32_t rotate_facing{}, location{};
    if (targets) {
        add(rotate_target, "rotation", true, Parser::rotation);
        rotate_facing = add(rotate_target, "facing");
    }
    std::int32_t modify{}, drop{}, display{};
    if (scores && !extra.criteria) {
        if (modern) add(objectives, "list", true);
        else nodes[objectives].children.push_back(shared_list);
        modify = add(objectives, "modify");
        drop = add(objectives, "remove");
        display = add(objectives, "setdisplay");
        add(holders, "list", true);
    }
    if (placement) add(pos, "block", true, Parser::block);
    if (center) add(center, "angle", true, Parser::angle);
    const auto home = respawning ? add(respawning, "pos", true, Parser::position) : 0;
    if (camera) entity(camera, "player", true, single | players);
    if (stop) {
        stopping.push_back(add(stop_targets, "*"));
        for (const auto source : categories) stopping.push_back(add(stop_targets, source, true));
    }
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

    const auto total = attribute ? add(property, "get", true) : 0;
    const auto base = attribute ? add(property, "base") : 0;
    const auto modifier = attribute ? add(property, "modifier") : 0;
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
    if (predicate) add(predicate, "maxCount", true, Parser::integer, {0});
    // The player branch requires an explicit path. A complete player
    // record includes many fields outside this read-only projection.
    const auto storage_id = [&](std::int32_t parent, std::string_view name, bool executable) {
        const auto index = add(parent, name, executable, Parser::resource);
        nodes[index].flags |= 0x10;
        return index;
    };
    const auto merge_key = merge_storage ? storage_id(merge_storage, "target", false) : 0;
    const auto data_target = data_entity ? entity(data_entity, "target", extra.entity_data, single) : 0;
    const auto data_pos = data ? add(data_block, "targetPos", true, Parser::position) : 0;
    const auto data_key = data_storage ? storage_id(data_storage, "target", true) : 0;
    const auto remove_key = remove_storage ? storage_id(remove_storage, "target", false) : 0;
    const auto modify_key = modify_storage ? storage_id(modify_storage, "target", false) : 0;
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
    if (give) add(gift, "count", true, Parser::integer, {1});
    const auto block_target = replace_block ? add(replace_block, "pos", false, Parser::position) : 0;
    const auto item_targets = replace ? entity(replace_entity, "targets", false, 0) : 0;
    const auto spread = particle ? add(effect_pos, "delta", false, Parser::vector) : 0;
    for (auto& source : playing) source = entity(source, "targets", true, players);
    if (loot) {
        const auto player = entity(add(loot, "give"), "players", false, players);
        const auto block = add(add(loot, "insert"), "targetPos", false, Parser::position);
        const auto location = add(add(loot, "spawn"), "targetPos", false, Parser::vector);
        for (const auto target : {player, block, location})
            add(add(target, "loot"), "loot_table", true, Parser::loot_table);
    }
    if (locate) add(add(locate, "structure"), "structure", true, Parser::structure);
    if (advancement) {
        for (auto verb : {"grant", "revoke"}) {
            const auto whom = entity(add(advancement, verb), "targets", false, players);
            add(whom, "everything", true);
            const auto only = add(add(whom, "only"), "advancement", true, Parser::advancement);
            add(only, "criterion", true, Parser::greedy);
            for (auto scope : {"from", "until", "through"})
                add(add(whom, scope), "advancement", true, Parser::advancement);
        }
    }
    if (recipe) {
        add(give_to, "recipe", true, Parser::recipe);
        const auto all = add(give_to, "*", true);
        add(take_from, "recipe", true, Parser::recipe);
        if (modern) add(take_from, "*", true);
        else nodes[take_from].children.push_back(all);
    }
    // Project in declaration order even when only one of the two
    // command groups is enabled. These depths interleave on both releases.
    std::int32_t subject{}, modify_target{}, slot{}, look{}, facing{}, render{}, destination{};
    if (targets) {
        subject = add(rotate_facing, "entity");
        add(rotate_facing, "facingLocation", true, Parser::vector);
    }
    if (scores && !extra.criteria) {
        modify_target = add(modify, "objective", false, Parser::objective);
        add(drop, "objective", true, Parser::objective);
        slot = add(display, "slot", true, Parser::scoreboard_slot);
    }
    std::int32_t label{}, team_color{}, friendly{}, team_invisible{}, tags{}, deaths{}, collision{}, prefix{}, suffix{};
    if (team) {
        add(new_team, "displayName", true, Parser::component);
        members(join_team);
        label = add(modify_team, "displayName");
        team_color = add(modify_team, "color");
        friendly = add(modify_team, "friendlyFire");
        team_invisible = add(modify_team, "seeFriendlyInvisibles");
        tags = add(modify_team, "nametagVisibility");
        deaths = add(modify_team, "deathMessageVisibility");
        collision = add(modify_team, "collisionRule");
        prefix = add(modify_team, "prefix");
        suffix = add(modify_team, "suffix");
    }
    if (home) add(home, "angle", true, Parser::angle);
    for (auto source : stopping) sound(source);
    if (targets) {
        add(location, "rotation", true, Parser::rotation);
        facing = add(location, "facing");
    }
    if (hud)
        for (auto parent : {main_title, subtitle, actionbar}) add(parent, "title", true, Parser::component);
    const auto fade_in = hud ? add(times, "fadeIn", false, Parser::time, {0}) : 0;
    // In 769 the base branch shares get with the effective value.
    // All three attribute queries share the same scale node.
    const auto scale = attribute ? add(total, "scale", true, Parser::scale) : 0;
    if (waypoint && attribute) add(add(base, "set"), "value", true, Parser::scale);
    const auto get_base = attribute && modern ? add(base, "get", true) : 0;
    if (waypoint && attribute) add(base, "reset", true);
    if (attribute && !modern) nodes[base].children.push_back(total);
    const auto adjustment = attribute ? add(modifier, "value") : 0;
    if (dynamic) {
        add(name, "name", true, Parser::component);
        for (auto text : {"pink", "blue", "red", "green", "yellow", "purple", "white"}) add(color, text, true);
        for (auto text : {"progress", "notched_6", "notched_10", "notched_12", "notched_20"}) add(style, text, true);
        add(value, "value", true, Parser::integer, {0});
        add(maximum, "max", true, Parser::integer, {1});
        add(visible, "visible", true, Parser::boolean);
        entity(audience, "targets", true, players);
    }
    if (merge_key) add(merge_key, "nbt", true, Parser::nbt);
    const auto player_path = data_target ? add(data_target, "path", true, Parser::nbt_path) : 0;
    const auto data_path = data ? add(data_pos, "path", true, Parser::nbt_path) : 0;
    const auto storage_path = data_key ? add(data_key, "path", true, Parser::nbt_path) : 0;
    if (remove_key) add(remove_key, "path", true, Parser::nbt_path);
    const auto modify_path = modify_key ? add(modify_key, "targetPath", false, Parser::nbt_path) : 0;
    if (actions && modern) {
        units(delta);
        units(amount);
    }
    const auto block_slot = block_target ? add(block_target, "slot", false, Parser::item_slot) : 0;
    const auto item_slot = replace ? add(item_targets, "slot", false, Parser::item_slot) : 0;
    const auto speed = particle ? add(spread, "speed", false, Parser::decimal, {0}) : 0;
    for (auto& source : playing) source = add(source, "pos", true, Parser::vector);
    if (targets) look = entity(subject, "facingEntity", true, single);
    if (scores && !extra.criteria) {
        render = add(modify_target, "rendertype");
        add(slot, "objective", true, Parser::objective);
    }
    if (targets) {
        destination = add(facing, "entity");
        add(facing, "facingLocation", true, Parser::vector);
    }
    const auto stay = hud ? add(fade_in, "stay", false, Parser::time, {0}) : 0;
    if (get_base) add(get_base, "scale", true, Parser::scale);
    const auto get_adjustment = attribute ? add(adjustment, "get") : 0;
    if (data) {
        // The 769 tree reuses the attribute scale argument here.
        auto data_scale = scale;
        for (auto path : {player_path, data_path, storage_path}) {
            if (!path) continue;
            if (modern || !data_scale) data_scale = add(path, "scale", true, Parser::scale);
            else nodes[path].children.push_back(data_scale);
        }
    }
    // The operator packet is breadth-first. Insert has one more argument
    // than the four other operations before their common source branches.
    const auto insert = modify_path ? add(modify_path, "insert") : 0;
    std::vector<std::int32_t> operations;
    if (modify_path)
        for (auto op : {"prepend", "append", "set", "merge"}) operations.push_back(add(modify_path, op));
    const auto block_with = block_slot ? add(block_slot, "with") : 0;
    const auto block_from = block_slot ? add(block_slot, "from") : 0;
    const auto with_stack = replace ? add(item_slot, "with") : 0;
    const auto copy_from = replace ? add(item_slot, "from") : 0;
    const auto count = particle ? add(speed, "count", true, Parser::integer, {0}) : 0;
    if (!modern && play) {
        // 769 shares the entire volume/pitch/minVolume tail across categories.
        const auto volume = add(playing.front(), "volume", true, Parser::decimal, {0});
        for (std::size_t i = 1; i < playing.size(); ++i) nodes[playing[i]].children.push_back(volume);
        playing.assign(1, volume);
    } else {
        for (auto& source : playing) source = add(source, "volume", true, Parser::decimal, {0});
    }
    if (targets) add(look, "facingAnchor", true, Parser::anchor);
    if (scores && !extra.criteria) {
        add(render, "integer", true);
        add(render, "hearts", true);
    }
    const auto destination_player = targets ? entity(destination, "facingEntity", true, single) : 0;
    if (hud) add(stay, "fadeOut", true, Parser::time, {0});
    const auto key = attribute ? add(get_adjustment, "id", true, Parser::resource) : 0;
    if (key) nodes[key].flags |= 0x10;
    const auto index = insert ? add(insert, "index", false, Parser::integer) : 0;
    struct Choices { std::int32_t from, string, value; };
    const auto choices = [&](std::int32_t parent) {
        return Choices{add(parent, "from"), add(parent, "string"), add(parent, "value")};
    };
    std::vector<Choices> inputs;
    for (auto op : operations) inputs.push_back(choices(op));
    const auto block_stack = block_with ? add(block_with, "item", true, Parser::stack) : 0;
    const auto from_block = block_from ? add(block_from, "block") : 0;
    const auto from_entity = block_from ? add(block_from, "entity") : 0;
    const auto stack = replace ? add(with_stack, "item", true, Parser::stack) : 0;
    const auto copy_block = extra.block_source ? add(copy_from, "block") : 0;
    const auto copy_entity = replace ? add(copy_from, "entity") : 0;
    const auto force_mode = particle ? add(count, "force", true) : 0;
    const auto normal_mode = particle ? add(count, "normal", true) : 0;
    for (auto& source : playing) source = add(source, "pitch", true, Parser::decimal, {0, 2});
    if (targets) add(destination_player, "facingAnchor", true, Parser::anchor);
    if (key) {
        if (modern) add(key, "scale", true, Parser::scale);
        else nodes[key].children.push_back(scale);
    }

    struct Source { std::int32_t entity, block, storage; bool string; };
    const auto sources = [&](Choices args, std::vector<Source>& result) {
        for (auto parent : {args.from, args.string}) {
            const auto player = extra.player_data ? add(parent, "entity") : 0;
            result.push_back({player, add(parent, "block"), add(parent, "storage"), parent == args.string});
        }
        add(args.value, "value", true, Parser::nbt_tag);
    };
    const auto indexed = index ? choices(index) : Choices{};
    std::vector<Source> ordinary;
    for (auto args : inputs) sources(args, ordinary);
    if (block_stack) add(block_stack, "count", true, Parser::integer, {1, 99});
    const auto source_block = from_block ? add(from_block, "source", false, Parser::position) : 0;
    const auto source_player = from_entity ? entity(from_entity, "source", false, single) : 0;
    // The 769 declaration shares one count argument between both destinations.
    if (block_stack && !modern) nodes[stack].children = nodes[block_stack].children;
    else if (replace) add(stack, "count", true, Parser::integer, {1, 99});
    const auto container = copy_block ? add(copy_block, "source", false, Parser::position) : 0;
    const auto item_source = replace ? entity(copy_entity, "source", false, single) : 0;
    if (particle) {
        entity(force_mode, "viewers", true, players);
        entity(normal_mode, "viewers", true, players);
    }
    for (auto source : playing) add(source, "minVolume", true, Parser::decimal, {0, 1});

    const auto arguments = [&](std::vector<Source>& set) {
        for (auto& origin : set) {
            // Complete records exist for a subset of non-player actors.
            // The player branch still needs an explicit path.
            if (origin.entity) origin.entity = entity(origin.entity, "source", extra.entity_data, single);
            origin.block = add(origin.block, "sourcePos", true, Parser::position);
            origin.storage = storage_id(origin.storage, "source", true);
        }
    };
    std::vector<Source> indexed_sources;
    if (index) sources(indexed, indexed_sources);
    arguments(ordinary);
    if (source_block) add(source_block, "sourceSlot", true, Parser::item_slot);
    if (source_player) add(source_player, "sourceSlot", true, Parser::item_slot);
    if (container) add(container, "sourceSlot", true, Parser::item_slot);
    if (replace) add(item_source, "sourceSlot", true, Parser::item_slot);

    if (extra.storage) {
        arguments(indexed_sources);
        std::vector<std::int32_t> strings;
        const auto paths = [&](const std::vector<Source>& set) {
            for (const auto& origin : set) {
                for (auto parent : {origin.entity, origin.block, origin.storage}) {
                    if (!parent) continue;
                    const auto path = add(parent, "sourcePath", true, Parser::nbt_path);
                    if (origin.string) strings.push_back(path);
                }
            }
        };
        paths(ordinary);
        // 769 shares the optional substring tail across every source.
        // Its first occurrence precedes the indexed source paths.
        const auto shared = modern ? 0 : add(strings.front(), "start", true, Parser::integer);
        paths(indexed_sources);
        if (modern) {
            for (auto& path : strings) path = add(path, "start", true, Parser::integer);
            for (auto start : strings) add(start, "end", true, Parser::integer);
        } else {
            for (auto path : strings)
                if (path != strings.front()) nodes[path].children.push_back(shared);
            add(shared, "end", true, Parser::integer);
        }
    }

    if (team) {
        add(label, "displayName", true, Parser::component);
        add(team_color, "value", true, Parser::color);
        add(friendly, "allowed", true, Parser::boolean);
        add(team_invisible, "allowed", true, Parser::boolean);
        for (auto branch : {tags, deaths})
            for (auto key : {"never", "hideForOtherTeams", "hideForOwnTeam", "always"}) add(branch, key, true);
        for (auto key : {"never", "pushOwnTeam", "pushOtherTeams", "always"}) add(collision, key, true);
        add(prefix, "prefix", true, Parser::component);
        add(suffix, "suffix", true, Parser::component);
    }
    if (extra.criteria) {
        const auto suggest = [&](std::int32_t index) {
            nodes[index].flags |= 0x10;
            return index;
        };
        const auto holder = [&](std::int32_t parent, std::string_view name, bool multiple, bool executable = false) {
            const auto field = suggest(add(parent, name, executable, Parser::score_holder));
            nodes[field].entity_flags = multiple;
            return field;
        };
        const auto formatting = [&](std::int32_t parent) {
            add(parent, "blank", true);
            add(add(parent, "fixed"), "contents", true, Parser::component);
            add(add(parent, "styled"), "style", true, Parser::style);
        };
        const auto title = [&](std::int32_t parent) {
            add(parent, "displayName", true, Parser::component);
        };
        if (modern) add(objectives, "list", true);
        else nodes[objectives].children.push_back(shared_list);
        const auto new_name = add(add(objectives, "add"), "objective", false, Parser::word);
        title(add(new_name, "criteria", true, Parser::criteria));
        const auto target = add(add(objectives, "modify"), "objective", false, Parser::objective);
        title(add(target, "displayname"));
        const auto render_type = add(target, "rendertype");
        add(render_type, "integer", true);
        add(render_type, "hearts", true);
        add(add(target, "displayautoupdate"), "value", true, Parser::boolean);
        formatting(add(target, "numberformat", true));
        add(add(objectives, "remove"), "objective", true, Parser::objective);
        const auto field = add(add(objectives, "setdisplay"), "slot", true, Parser::scoreboard_slot);
        add(field, "objective", true, Parser::objective);

        holder(add(holders, "list", true), "target", false, true);
        for (std::string_view verb : {"set", "get", "add", "remove", "reset", "enable"}) {
            const bool get = verb == "get";
            const bool terminal = get || verb == "enable" || verb == "reset";
            const auto subject = holder(add(holders, verb), get ? "target" : "targets", !get, verb == "reset");
            const auto objective = add(subject, "objective", terminal, Parser::objective);
            if (verb == "enable") suggest(objective);
            if (!terminal) add(objective, "score", true, Parser::integer, {verb == "set" ? INT32_MIN : 0});
        }
        const auto appearance = add(holders, "display");
        const auto label_of = [&](std::string_view verb) {
            const auto subject = holder(add(appearance, verb), "targets", true);
            return add(subject, "objective", true, Parser::objective);
        };
        add(label_of("name"), "name", true, Parser::component);
        formatting(label_of("numberformat"));
        const auto targets = holder(add(holders, "operation"), "targets", true);
        const auto operand = add(targets, "targetObjective", false, Parser::objective);
        const auto operation = add(operand, "operation", false, Parser::operation);
        add(holder(operation, "source", true), "sourceObjective", true, Parser::objective);
        const auto enabled = suggest(add(trigger, "objective", true, Parser::objective));
        for (auto verb : {"add", "set"}) add(add(enabled, verb), "value", true, Parser::integer);

    }
    if (extra.administration) {
        const auto target = [&](std::string_view root, std::string_view name, Parser type) {
            return add(add(0, root), name, true, type);
        };
        const auto ban = target("ban", "targets", Parser::profile);
        add(ban, "reason", true, Parser::message);
        const auto ip = target("ban-ip", "target", Parser::word);
        add(ip, "reason", true, Parser::message);
        const auto list = add(0, "banlist", true);
        add(list, "ips", true);
        add(list, "players", true);
        target("deop", "targets", Parser::profile);
        const auto kick = entity(add(0, "kick"), "targets", true, players);
        add(kick, "reason", true, Parser::message);
        target("op", "targets", Parser::profile);
        target("pardon", "targets", Parser::profile);
        target("pardon-ip", "target", Parser::word);
        add(add(0, "setidletimeout"), "minutes", true, Parser::integer, {0});
        add(add(0, "save-all", true), "flush", true);
        add(0, "save-on", true);
        add(0, "save-off", true);
        add(0, "stop", true);
        const auto clock = add(0, "tick");
        add(clock, "query", true);
        add(clock, "freeze", true);
        add(clock, "unfreeze", true);
        add(add(clock, "rate"), "rate", true, Parser::tick_rate);
        for (const std::string_view verb : {"step", "sprint"}) {
            const auto group = add(clock, verb, verb == "step");
            add(group, "stop", true);
            add(group, "time", true, Parser::time, {1});
        }
        const auto whitelist = add(0, "whitelist");
        add(whitelist, "on", true);
        add(whitelist, "off", true);
        add(whitelist, "list", true);
        for (auto verb : {"add", "remove"}) add(add(whitelist, verb), "targets", true, Parser::profile);
        add(whitelist, "reload", true);
        std::ranges::sort(nodes.front().children, {}, [&](auto id) { return std::string_view(nodes[id].name); });
    }
    if (extra.permission < 4) {
        std::erase_if(nodes.front().children, [&](auto id) {
            return server::access::required(nodes[id].name) > extra.permission;
        });
    }
    if (extra.criteria || extra.administration || extra.permission < 4) {
        // Assign wire IDs breadth-first after optional subtrees have been
        // composed. Keep earlier shared terminals and redirects shared.
        std::vector<std::int32_t> order{0}, indices(nodes.size(), -1);
        indices.front() = 0;
        const auto enqueue = [&](std::int32_t id) {
            if (indices[id] < 0) {
                indices[id] = static_cast<std::int32_t>(order.size());
                order.push_back(id);
            }
        };
        for (std::size_t i = 0; i < order.size(); ++i) {
            const auto& node = nodes[order[i]];
            for (auto child : node.children) enqueue(child);
            if (node.redirect >= 0) enqueue(node.redirect);
        }
        std::vector<Node> ordered;
        ordered.reserve(order.size());
        for (auto index : order) {
            auto& node = nodes[index];
            for (auto& child : node.children) child = indices[child];
            if (node.redirect >= 0) node.redirect = indices[node.redirect];
            ordered.push_back(std::move(node));
        }
        nodes.swap(ordered);
    }
    protocol::Writer out;
    out.varint(ids->id(protocol::State::play, protocol::Bound::clientbound, "commands"));
    out.varint(static_cast<std::int32_t>(nodes.size()));
    for (const auto& node : nodes) node.write(out, modern);
    OperatorMenu result{out.varint(0).take(), {}};
    if (directory && targets)
        result.help = std::make_shared<const CommandHelp>(std::move(nodes), messages, extra,
                                                         bundle.rules->id == contracts::portal_rules);
    return result;
}
} // namespace

net::Bytes local_command_tree(const contracts::VersionBundle& bundle, std::optional<std::uint8_t> difficulty,
                              bool include_seed, bool include_targets, bool include_scores,
                              HudCommands menu, bool include_experience_and_kill) {
    return build_menu(bundle, difficulty, include_seed, include_targets, include_scores, menu,
                      include_experience_and_kill, false).packet;
}

OperatorMenu operator_menu(const contracts::VersionBundle& bundle, std::optional<std::uint8_t> difficulty,
                           bool players, bool messages, ExtraCommands extra) {
    return build_menu(bundle, difficulty, true, players, true, HudCommands::with_queries, players, players, messages, extra);
}

std::optional<std::vector<std::string>> command_usage(const CommandHelp& help, std::string_view path) {
    const auto& nodes = help.nodes;
    const Node* cursor = &nodes.front();
    std::string prefix = "/";
    if (!path.empty()) {
        prefix += path;
        prefix += ' ';
        while (!path.empty()) {
            const auto end = path.find(' ');
            if (!end) break;
            if (cursor->redirect >= 0) cursor = &nodes[cursor->redirect];
            const auto* child = descend(help, *cursor, path.substr(0, end));
            if (!child) break;
            cursor = child;
            if (end == path.npos) break;
            path.remove_prefix(end + 1);
        }
        if (cursor == &nodes.front()) return {};
    }

    std::vector<std::string> lines;
    lines.reserve(cursor->children.size());
    for (const auto index : cursor->children)
        lines.push_back(prefix + usage(nodes, nodes[index], cursor->flags & 4));
    return lines;
}

} // namespace circuit::view
