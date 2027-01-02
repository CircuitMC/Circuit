// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_echo.hpp"
#include "pack_answer.hpp"
#include "title.hpp"
#include "waypoint_edit.hpp"
#include "command_point.hpp"
#include "zombie_summon.hpp"
#include "creeper_summon.hpp"
#include "resident_summon.hpp"
#include "fish_summon.hpp"
#include "summon_arguments.hpp"
#include "inventory_line.hpp"
#include "../server/entity_selector.hpp"
#include "../server/scheduled_summon.hpp"
#include "../server/entity_data.hpp"
#include "projectile_summon.hpp"
#include "../server/cart_data.hpp"
#include "command_help.hpp"
#include "data_command.hpp"
#include "player_label.hpp"
#include "player_level.hpp"
#include "seed_reply.hpp"
#include "score_feedback.hpp"
#include "storage_draft.hpp"
#include "operation_feedback.hpp"
#include "../server/operation_line.hpp"
#include "difficulty.hpp"
#include "avatar.hpp"
#include "calendar_feedback.hpp"
#include "command_error.hpp"
#include "command_syntax.hpp"
#include "command_feedback.hpp"
#include "../server/server_data.hpp"
#include "../server/command_target.hpp"
#include "../server/entity_target.hpp"
#include "../server/item_predicate.hpp"
#include "../server/command_geometry.hpp"
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <map>
#include <ranges>
#include <span>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
namespace {
bool bolt_type(std::string_view name) {
    return name == "lightning_bolt" || name == "minecraft:lightning_bolt";
}

std::expected<SummonEntity, std::string_view> summon_bolt(const VersionBundle& bundle, DimensionId world,
        Vec3 origin, std::span<const std::string_view> coordinates, std::string_view literal) {
    if (!literal.empty() && literal != "{}") return std::unexpected("command.unknown.argument");
    const auto point = summon_arguments::position(coordinates, origin);
    if (!point) return std::unexpected("command.unknown.argument");
    if (!within_border(*point) || !gameplay::entity_level(bundle, bundle.shape(world), point->y))
        return std::unexpected("commands.summon.invalidPosition");
    return SummonEntity{"minecraft:lightning_bolt", *point, {}};
}

std::optional<std::uint8_t> player_mode(std::string_view name) {
    if (name == "survival") return 0;
    if (name == "creative") return 1;
    if (name == "adventure") return 2;
    if (name == "spectator") return 3;
    return {};
}

protocol::nbt::Tag mode_reply(std::string key, std::uint8_t mode, protocol::nbt::Tag name = {}) {
    using namespace protocol::nbt;
    auto fields = Tag::list(TagType::compound);
    if (name.type() != TagType::end) fields.push(std::move(name));
    fields.push(command_feedback::translated(mode == 1 ? "gameMode.creative" :
                                              mode == 2 ? "gameMode.adventure" :
                                              mode == 3 ? "gameMode.spectator" : "gameMode.survival"));
    auto result = Tag::compound();
    result.set("with", std::move(fields));
    result.set("translate", Tag::string(std::move(key)));
    return result;
}

protocol::nbt::Tag structure_reply(const server::StructureAnswer& hit, bool modern) {
    using protocol::nbt::Tag;
    using protocol::nbt::TagType;
    const auto wrap = [](Tag value) {
        auto root = Tag::compound();
        root.set("", std::move(value));
        return root;
    };
    const auto& pos = hit.coordinates;
    auto axes = Tag::list(TagType::compound);
    axes.push(wrap(Tag::int_(pos.x)));
    axes.push(wrap(Tag::string("~")));
    axes.push(wrap(Tag::int_(pos.z)));
    auto coordinates = Tag::compound();
    coordinates.set("with", std::move(axes));
    coordinates.set("translate", Tag::string("chat.coordinates"));
    auto click = Tag::compound(), hover = Tag::compound(), tip = Tag::compound();
    click.set("action", Tag::string("suggest_command"));
    click.set(modern ? "command" : "value", Tag::string("/tp @s " + std::to_string(pos.x) + " ~ " + std::to_string(pos.z)));
    tip.set("translate", Tag::string("chat.coordinates.tooltip"));
    if (modern) hover.set("action", Tag::string("show_text"));
    hover.set(modern ? "value" : "contents", std::move(tip));
    if (!modern) hover.set("action", Tag::string("show_text"));

    auto link = Tag::compound();
    if (!modern) link.set("hoverEvent", std::move(hover));
    link.set("with", Tag::list(TagType::compound)).push(std::move(coordinates));
    link.set(modern ? "click_event" : "clickEvent", std::move(click));
    link.set("color", Tag::string("green"));
    if (modern) link.set("hover_event", std::move(hover));
    link.set("translate", Tag::string("chat.square_brackets"));
    auto args = Tag::list(TagType::compound);
    args.push(wrap(Tag::string(hit.label)));
    args.push(std::move(link));
    args.push(wrap(Tag::int_(hit.distance)));
    auto reply = Tag::compound();
    reply.set("with", std::move(args));
    reply.set("translate", Tag::string(hit.place ? "commands.locate.poi.success" : "commands.locate.structure.success"));
    return reply;
}

using Words = std::vector<std::string_view>;

template<class T>
bool number(std::string_view text, T& value) {
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    return ec == std::errc{} && end == text.data() + text.size() && std::isfinite(value);
}

bool coordinate(std::string_view text, double& value, bool center) {
    if (text.find_first_not_of("-.0123456789") != std::string_view::npos || !number(text, value)) return false;
    if (center && !text.contains('.')) value += 0.5;
    return true;
}

} // namespace

bool rotation_axis(std::string_view token, float base, float& out) {
    const bool relative = token.starts_with('~');
    if (relative) token.remove_prefix(1);
    float value{};
    if (!(relative && token.empty()) &&
        (token.find_first_not_of("-.0123456789") != token.npos || !number(token, value))) return false;
    out = relative ? base + value : value;
    return std::isfinite(out);
}

std::optional<Vec3> command_point(std::span<const std::string_view> args, Vec3 origin, float yaw, float pitch,
                                  bool center) {
    if (args.size() < 3) return {};
    Vec3 result;
    if (args[0].starts_with('^')) {
        const auto local = [](std::string_view token, double& value) {
            return token.starts_with('^') && (token.size() == 1 || coordinate(token.substr(1), value, false));
        };
        Vec3 offset{};
        if (!local(args[0], offset.x) || !local(args[1], offset.y) || !local(args[2], offset.z)) return {};
        result = server::geometry::local_point(origin, offset, yaw, pitch);
    } else {
        const auto axis = [](std::string_view token, double base, bool centered, double& value) {
            if (!token.starts_with('~')) return coordinate(token, value, centered);
            if (token.size() != 1 && !coordinate(token.substr(1), value, false)) return false;
            value += base;
            return true;
        };
        if (!axis(args[0], origin.x, center, result.x) ||
            !axis(args[1], origin.y, false, result.y) ||
            !axis(args[2], origin.z, center, result.z)) return {};
    }
    if (!finite(result)) return {};
    return result;
}

namespace {
float eye_height(const Sessions::Player& subject, const AvatarView* view, const runtime::Engine& engine,
                 std::string_view release) {
    if (subject.profile.game_mode == 3) return 1.62f;
    const bool flying = view && view->flying;
    auto pose = view ? view->forced_pose : 0;
    if (flying) {
        // Flying suppresses the sneak key and the published pose cache,
        // but a low ceiling still lowers the target's eye anchor.
        const auto shapes = [&](BlockPos cell) -> std::span<const gameplay::registry::Box> {
            const auto state = engine.block(subject.dimension, cell);
            if (!state) return {};
            return gameplay::physics::collision_boxes(*state, release);
        };
        pose = gameplay::player::forced_pose(subject.position, shapes, view->scale());
    }
    return server::geometry::eye_height({pose, view ? view->scale() : 1.f}, subject.sneaking && !flying);
}

using server::geometry::facing_angles;
} // namespace

void Sessions::send_position(Player& p, net::Outbox& out, std::optional<contracts::Vec3> seat) {
    auto& c = clients_.at(p.id);
    if (c.teleport == INT32_MAX) throw std::overflow_error("teleport number exhausted");
    p.awaiting_position = true;
    if (c.avatar) c.avatar->flight = {};
    out.send(p.id, wire_.player_position(++c.teleport, seat.value_or(p.position), p.yaw, p.pitch));
}

void Sessions::mode_frames(const Player& p, std::uint8_t mode, std::uint8_t flags, net::Outbox& out) {
    const auto abilities = wire_.player_abilities(flags, 0.05f, 0.1f);
    out.send(p.id, abilities);
    const bool current = avatars() && config_.chunk_projection == ChunkProjection::current;
    if (!current) out.send(p.id, wire_.game_event(3, static_cast<float>(mode)));
    const auto change = wire_.player_info_game_mode(p.profile.uuid, mode);
    for (const auto& [id, _] : clients_) out.send(id, change);
    if (current) out.send(p.id, wire_.game_event(3, static_cast<float>(mode)));
    out.send(p.id, abilities);
}

void Sessions::mode_result(const PlayerNotice& notice, net::Outbox& out) {
    if (!notice.applied) return;
    if (const auto* player = find(notice.target)) {
        if (notice.deferred) mode_frames(*player, notice.mode, notice.flags, out);
        if (notice.target != notice.sender)
            out.send(notice.target, wire_.system_chat(mode_reply("gameMode.changed", notice.mode)));
    }
    if (find(notice.sender)) echo(notice.sender, out).send(notice.sender, notice.reply);
}

void Sessions::default_mode_command(const Player& sender, std::string_view input, net::Outbox& out) {
    using namespace command_feedback;
    if (!current_roster(sender) || illegal_chat_text(input)) return;
    const auto error = [&](Tag reason, std::size_t at) {
        const auto reply = diagnostic(input, {std::move(reason), at}, bundle_.protocol == 772);
        out.send(sender.id, wire_.system_chat(reply.message));
        out.send(sender.id, wire_.system_chat(*reply.context));
    };
    constexpr std::size_t root = std::string_view("defaultgamemode").size();
    if (input.size() == root) return error(translated("command.unknown.command"), root);
    if (input.size() == root + 1) return error(translated("command.unknown.argument"), root);
    const auto tail = input.substr(root + 1);
    const auto token = tail.substr(0, tail.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.+"));
    const auto end = root + 1 + token.size();
    const auto mode = player_mode(token);
    if (!mode) return error(translated("argument.gamemode.invalid", strings({token})), end);
    if (end != input.size()) {
        if (input[end] != ' ') return error(translated("command.expected.separator"), end);
        return error(translated("command.unknown.argument"), end + (end + 1 < input.size()));
    }
    const auto fail = [&] {
        out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text("Cannot queue a default game mode.", "red")));
    };
    std::vector<Player*> changed;
    if (config_.force_game_mode) {
        std::optional<std::map<PlayerKey, std::uint8_t>> pending;
        for (const auto id : listing_order_) {
            auto& p = players_.at(id);
            const auto& client = clients_.at(id);
            if (p.profile.game_mode == *mode) {
                const auto& a = client.avatar;
                if (!a || !a->previous || (!a->previous->living.dead && !a->previous->awaiting_credits)) continue;
                // An ordinary mode request projects a provisional value
                // even if an absent player cannot accept it. Only forced
                // changes can replace the saved mode before a respawn.
                if (!pending) {
                    pending.emplace();
                    (void)commands_.all_pending([&](auto, const CommandBody& body, auto) {
                        if (const auto* m = contracts::get_if<PlayerMode>(&body); m && m->forced)
                            pending->insert_or_assign(m->player, m->mode);
                        return true;
                    });
                }
                const auto it = pending->find(p.key());
                if ((it == pending->end() ? a->previous->game_mode : it->second) == *mode) continue;
            }
            if (!current_roster(p) || client.transfer || (client.avatar && client.avatar->respawning)) return fail();
            changed.push_back(&p);
        }
    }
    // The single owner admits the whole validated range before accepting
    // another request. A repeated default can still reset individual modes.
    if (!commands_.can_admit(1 + changed.size())) return fail();
    const auto first = commands_.admit(SetDefaultGameMode{*mode}).value();
    const auto reply = mode_reply("commands.defaultgamemode.success", *mode);
    PlayerNotice notice{first, first + changed.size(), sender.id, wire_.system_chat(reply), PlayerNotice::Kind::default_mode};
    notice.mode = *mode;
    notice.forced.reserve(changed.size());
    if (!changed.empty()) defer_modes_ = true;
    for (auto* p : changed) {
        commands_.admit(PlayerMode{p->key(), *mode, false, true}, p->dimension).value();
        notice.forced.push_back({p->id, publish_mode(*p, *mode, out, true)});
    }
    player_notices_.push_back(std::move(notice));
}

void Sessions::mode_command(Player& sender, std::string_view token, std::uint8_t mode, net::Outbox& out) {
    const auto selected = this->audience(sender, token);
    if (selected.empty()) {
        using namespace command_feedback;
        out.send(sender.id, wire_.system_chat(diagnostic("", {translated("argument.entity.notfound.player")},
                                                        bundle_.protocol == 772).message));
        return;
    }
    // Select once, before changing any player's eligibility for a mode filter.
    std::vector<Player*> changed;
    for (const auto key : selected) {
        auto& p = players_.at(online_.at({key.hi, key.lo}));
        if (p.profile.game_mode != mode) changed.push_back(&p);
    }
    if (changed.empty() || !commands_.can_admit(changed.size())) return;

    // Give subsequent commands in this batch the requested mode immediately.
    // For a running group, publish each player's frames with its own verdict.
    // A later mode must not overtake that group. Frozen controls still need
    // the early projection even when the clock will not advance.
    if (!ticking_.frozen && changed.size() > 1) defer_modes_ = true;
    for (auto* p : changed) {
        const auto ticket = commands_.next_admission();
        admit(PlayerMode{p->key(), mode, mode == 2}, {p->id});
        // A player already known to be dead might respawn before the
        // command is applied. Wait for its result before sending a mode.
        const auto& avatar = clients_.at(p->id).avatar;
        const bool deferred = defer_modes_ || (avatar && avatar->previous && avatar->previous->living.dead);
        const auto flags = publish_mode(*p, mode, out, deferred);
        auto answer = p == &sender ? mode_reply("commands.gamemode.success.self", mode) :
            mode_reply("commands.gamemode.success.other", mode, display_name(*p, bundle_.protocol == 772));
        player_notices_.push_back({ticket, ticket, sender.id, wire_.system_chat(answer), PlayerNotice::Kind::mode,
                                   false, p->id, mode, flags, deferred});
    }
}

std::uint8_t Sessions::publish_mode(Player& p, std::uint8_t mode, net::Outbox& out, bool deferred) {
    const bool hidden = p.profile.game_mode == 3;
    p.profile.game_mode = mode;
    if (hidden != (mode == 3)) moved_.insert(p.id);
    auto& client = clients_.at(p.id);
    // Watchers keep seeing a dig that a change of mode interrupts.
    if (mode == 3 || (client.digging && client.digging->delayed)) client.digging.reset();
    client.sprinting = false;
    if (client.avatar && (mode == 1 || mode == 3)) {
        client.avatar->flight = {};
        client.avatar->flight.ignore_before = commands_.next_admission();
    }
    bool flying = false;
    if (client.avatar && config_.chunk_projection == ChunkProjection::current) {
        // Re-entering creative from spectator retains flight.
        client.avatar->flying = mode == 3 || (mode == 1 && (hidden || client.avatar->flying));
        flying = client.avatar->flying;
    }
    const auto flags = ability_flags(mode, flying);
    if (!deferred) mode_frames(p, mode, flags, out);
    if (mode != 3) {
        client.pending_camera.reset();
        reset_camera(p, out);
    }
    if (!hidden && mode == 3) {
        for (auto& [id, viewer] : clients_) {
            const auto it = viewer.others.find(p.id);
            if (it == viewer.others.end() || players_.at(id).profile.game_mode == 3) continue;
            out.send(id, wire_.remove_entities({it->second}));
            followers_.at(p.id).erase(id);
            viewer.others.erase(it);
        }
    }
    return flags;
}

void Sessions::track_summon(std::uint64_t admission, net::ConnId sender) {
    const auto feedback = gameplay::game_rule_value(bundle_, game_rules_, "sendCommandFeedback");
    actions_.emplace(admission, Action{.id = sender, .summon = feedback ? Action::Summon::all : Action::Summon::errors});
}

namespace {
// A call of a function, alone or in "execute".
bool splits_call(const server::Functions& functions, std::span<const std::string_view> args) {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] != "function" || (i && args[i - 1] != "run" && args[i - 1] != "if" && args[i - 1] != "unless")) continue;
        const bool tag = args[i + 1].starts_with('#');
        const auto name = args[i + 1].substr(tag);
        return functions.lines((tag ? "#" : "") + (name.contains(':') ? std::string(name) : "minecraft:" + std::string(name))) != nullptr;
    }
    return false;
}
} // namespace

// Explains a text that is no command of the sender's tree.
bool Sessions::misread(const Player& sender, std::string_view text, net::Outbox& out) {
    if (!avatars() || !config_.command_help || !operation_commands(*config_.command_help) || command_feedback::illegal_chat_text(text))
        return false;
    const auto& scoped = config_.permission_help.at(permission(sender));
    const auto fault = command_fault(scoped ? *scoped : *config_.command_help, text,
                                     {bundle_, tables_, &wire_.components(), config_.data && config_.data->packs ? &*config_.data->packs : nullptr,
                                      config_.data ? &config_.data->components : nullptr});
    if (!fault) return false;
    const bool modern = bundle_.protocol == 772;
    const auto reply = command_feedback::diagnostic(text, command_feedback::command_failure(*fault, modern), modern);
    out.send(sender.id, wire_.system_chat(reply.message));
    if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
    return true;
}

void Sessions::local_command(Player& sender, std::string_view text, net::Outbox& out, const runtime::Engine& engine,
                             std::optional<std::size_t> reward) {
    std::string function;
    if (reward) {
        // Only a resolved advancement index can supply a reward function.
        // No client-provided command text is interpreted under this source.
        if (!text.empty() || !has_book() || !config_.data->recipe_book->journal) return;
        const auto& name = config_.data->recipe_book->advancements.at(*reward).function;
        if (!contracts::valid_storage_id(name)) return;
        function = "function " + name;
        text = function;
    }
    if (!reward && !resuming_ && waiting_commands_.size() < max_waiting_commands &&
        std::ranges::contains(waiting_commands_, sender.id, &WaitingCommand::sender)) {
        waiting_commands_.push_back({sender.id, std::string(text)});
        return;
    }
    if (!reward && !resuming_ && misread(sender, text, out)) return;
    // Without modifiers "execute run" is the command that follows it. One text
    // can repeat it thousands of times.
    constexpr std::string_view bare_execute = "execute run ";
    if (!reward && avatars() && config_.command_help && operation_commands(*config_.command_help))
        while (text.starts_with(bare_execute)) text.remove_prefix(bare_execute.size());
    const Selecting selecting(selecting_, engine);
    // Only a wound meets a shield. Any other command finds the queue as it is.
    if (text.contains("damage") || text.contains("function")) raise_guards(engine);
    // The dispatcher checks the caller against the required root permission.
    // Use complete tokens and never interpret an arbitrary target as the sender.
    // The packet itself carries at most 32,767 UTF-16 units.
    if (text.size() > 1024 && (reward || !config_.command_help || !operation_commands(*config_.command_help))) return;
    if (avatars() && config_.local_seed && text == "seed") {
        out.send(sender.id, wire_.system_chat(command_feedback::seed_reply(*config_.local_seed, bundle_.protocol == 772)));
        return;
    }
    if (difficulty_ && (text == "difficulty" || text.starts_with("difficulty ")))
        return difficulty_command(sender, text, out);
    if (text == "forceload" || text.starts_with("forceload ")) return forceload_command(sender, sender.dimension, sender.position, text, out);
    if (text == "gamerule" || text.starts_with("gamerule ")) return gamerule_command(sender, text, out);
    if (bundle_.rules->id == portal_rules && (text == "worldborder" || text.starts_with("worldborder ")))
        return border_command(sender, text, sender.position, out);
    const auto root = text.substr(0, text.find(' '));
    if ((root == "say" || root == "me" || root == "msg" || root == "tell" || root == "w" ||
         (scores_ && config_.command_help && team_commands(*config_.command_help) && (root == "tm" || root == "teammsg"))) &&
        config_.command_help && message_commands(*config_.command_help))
        return message_command(sender, text, out);
    if (config_.command_help && (root == "list" || root == "help")) return directory_command(sender, text, out);
    if (root == "transfer" && !reward) return transfer_command(&sender, text, out);
    if (!reward && profile_command(sender, text, out)) return;
    if (!reward && unknown_command(sender, text, out)) return;
    if (!reward && config_.reload && (root == "reload" || root == "datapack") && pack_command(sender, text, out)) return;
    auto args = server::command_words(text);
    if (!reward && avatars() && config_.command_help && operation_commands(*config_.command_help) &&
        refuse_target(sender, text, args, out)) return;
    if (bundle_.protocol == 772 && bundle_.rules->id == portal_rules &&
        (root == "waypoint" || (root == "attribute" && args.size() >= 3 && waypoint_edit::range_id(args[2]))))
        return waypoint_command(sender, text, args, engine, out);
    const auto actor_operand = [&](std::size_t i) {
        return i < args.size() && args[i].starts_with('@') && !server::valid_player_selector(args[i], true);
    };
    const bool entity_status = bundle_.rules->id == portal_rules && config_.command_help &&
        entity_data_commands(*config_.command_help) &&
        ((root == "kill" && args.size() == 2 && (actor_operand(1) || server::command_uuid(args[1]))) ||
         (root == "effect" && args.size() >= 3 && effect_commands(*config_.command_help) &&
          (actor_operand(2) || server::command_uuid(args[2]))));
    const bool entity_score = scores_ && root == "scoreboard" && args.size() > 3 && args[1] == "players" &&
        (actor_operand(args[2] == "display" ? 4 : 3) || (args[2] == "operation" && actor_operand(6))) &&
        config_.command_help && entity_data_commands(*config_.command_help);
    const bool operations = avatars() && scores_ && bundle_.rules->id == portal_rules && config_.command_help &&
        config_.chunk_projection == ChunkProjection::current && operation_commands(*config_.command_help);
    // The planner answers for creatures, and writes for everybody.
    const bool planned_attribute = operations && root == "attribute" && args.size() > 1 &&
        (server::attribute_write(args) || actor_operand(1) || server::command_uuid(args[1]));
    const bool team = scores_ && root == "team" && config_.command_help && team_commands(*config_.command_help);
    if (team && !actor_operand(2) && !actor_operand(3)) return score_command(sender.id, text, out);
    if (scores_ && (root == "trigger" || (root == "scoreboard" && !entity_score)))
        return score_command(sender.id, text, out);
    if (scores_ && root == "bossbar") return bar_command(sender, text, out);
    const bool component = root == "title" || root == "tellraw";
    if ((component || (root == "dialog" && bundle_.protocol == 772)) && component_command(sender, text, out)) return;
    if (root == "time" || root == "weather") {
        // Keep empty arguments, including the last one. Their exact position
        // determines whether to run the command or underline the separator.
        Words fields;
        for (auto field : std::views::split(text, ' ')) fields.emplace_back(field.begin(), field.end());
        return calendar_command(sender, fields, out, engine);
    }
    if (root == "defaultgamemode" && bundle_.rules->id == portal_rules && config_.command_help &&
        default_mode_command_enabled(*config_.command_help))
        return default_mode_command(sender, text, out);
    if (root == "clear" && config_.command_help && clear_command_enabled(*config_.command_help))
        return clear_command(sender, text, args, engine, out);
    const bool framed_loot = root == "loot" && config_.command_help && loot_command_enabled(*config_.command_help) &&
        args.size() >= 3 && ((args[1] == "replace" && args[2] == "entity") ||
                             (args[1] == "spawn" && args.size() >= 6 && args[5] == "mine"));
    if (root == "loot" && !framed_loot && config_.command_help && loot_command_enabled(*config_.command_help))
        return loot_command(sender, text, args, out);
    if (root == "give" && bundle_.rules->id == portal_rules && config_.command_help &&
        give_command_enabled(*config_.command_help))
        return give_command(sender, text, args, engine, out);
    const bool change_block = root == "data" && args.size() >= 6 && args[2] == "block" && args[1] != "get" &&
        scores_ && config_.command_help && data_commands(*config_.command_help) && bundle_.rules->id == portal_rules;
    // The planner reads every option of a selector for entities.
    const auto choose_entity = [&] {
        if (root != "data" || args.size() < 4 || !scores_ || !config_.command_help ||
            !operation_commands(*config_.command_help) || bundle_.rules->id != portal_rules) return false;
        const auto selector = [&](std::string_view token) {
            if (const auto id = server::selector::loose_uuid(token)) return !online_.contains({id->high, id->low});
            return (token.starts_with("@e") || token.starts_with("@n")) && !token.contains("type=player") &&
                   !token.contains("type=minecraft:player");
        };
        if (args[1] == "get" && args[2] == "entity") return selector(args[3]);
        if (args[2] == "entity") return entity_data_commands(*config_.command_help);
        if (args[1] != "modify" || args[2] != "storage" || !storage_commands(*config_.command_help) ||
            !entity_data_commands(*config_.command_help)) return false;
        for (std::size_t i = 6; i + 2 < args.size(); ++i)
            if ((args[i] == "from" || args[i] == "string") && args[i + 1] == "entity")
                return selector(args[i + 2]);
        return false;
    }();
    // So does an item that goes to or comes from somebody who is no player.
    const bool body_item = root == "item" && args.size() >= 2 && scores_ && avatars() &&
        config_.command_help && operation_commands(*config_.command_help) && bundle_.rules->id == portal_rules && [&] {
            if (args[1] == "modify") return item_commands(*config_.command_help);
            if (args.size() < 7 || args[1] != "replace" || !server::parse_item_slot(args[4], bundle_.protocol == 772))
                return false;
            if (args[2] == "entity" && (args[4].starts_with("player.") ||
                (args.size() > 8 && args[5] == "from" && args[8].starts_with("player.")))) return true;
            const auto other = [](std::string_view token) {
                return token.starts_with('@') && !server::valid_player_selector(token, false) && !server::valid_player_selector(token, true);
            };
            const std::size_t from = args[2] == "entity" ? 5 : 7;
            return (from == 5 && other(args[3])) ||
                (args.size() > from + 2 && args[from] == "from" && args[from + 1] == "entity" && other(args[from + 2]));
        }();
    if (config_.command_help && ((root == "item" && !body_item && item_commands(*config_.command_help)) ||
                                 (root == "data" && !change_block && !choose_entity && data_commands(*config_.command_help))))
        return item_command(sender, text, args, engine, out);
    if (root == "attribute" && !planned_attribute && config_.command_help && attribute_commands(*config_.command_help))
        return attribute_command(sender, text, args, engine, out);
    if (root == "spectate" && config_.command_help && spectate_commands(*config_.command_help))
        return spectate_command(sender, text, args, engine, out);
    auto execution_world = sender.dimension;
    auto origin = sender.position;
    const bool spawnpoint = bundle_.rules->id == portal_rules && config_.command_help &&
                            personal_spawn_command(*config_.command_help);
    // The position command is owned by the session and also migrates
    // player tickets, menus and the camera after the simulation verdict.
    if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current &&
        args.size() >= 5 && (args.size() >= 6 || (spawnpoint && args[4] == "spawnpoint")) &&
        args[0] == "execute" && args[1] == "in" && args[3] == "run" &&
        (args[4] == "tp" || args[4] == "teleport" || (spawnpoint && args[4] == "spawnpoint") ||
         (args[4] == "summon" && args.size() >= 6 && avatars() &&
          (zombie_type(args[5]) || skeleton_type(args[5]) || fish_type(args[5]) ||
           creeper_type(args[5]) || spider_type(args[5]) || bolt_type(args[5]) ||
           ground_mob_type(args[5]) || resident_type(args[5]) ||
           gameplay::summoned_throw(args[5], bundle_.protocol))))) {
        auto name = std::string(args[2]);
        if (!name.contains(':')) name.insert(0, "minecraft:");
        const auto target = dimension_by_name(name);
        if (!target) return;
        if (*target != execution_world) {
            const auto scale = execution_world == DimensionId::the_nether ? 8. :
                               *target == DimensionId::the_nether ? .125 : 1.;
            origin.x *= scale;
            origin.z *= scale;
            execution_world = *target;
        }
        args.erase(args.begin(), args.begin() + 4);
    }
    if (operations && args.size() > 5 && args[0] == "execute" && args[1] == "in" && args[3] == "run" && args[4] == "forceload") {
        auto name = std::string(args[2]);
        if (!name.contains(':')) name.insert(0, "minecraft:");
        if (const auto target = dimension_by_name(name)) {
            if (*target != sender.dimension) {
                const auto scale = sender.dimension == DimensionId::the_nether ? 8. :
                                   *target == DimensionId::the_nether ? .125 : 1.;
                origin.x *= scale;
                origin.z *= scale;
            }
            return forceload_command(sender, *target, origin, text.substr(args[4].data() - text.data()), out);
        }
    }
    // Data that the rules for one kind cannot read is an operation.
    const bool loaded_summon = operations && args.size() >= 2 && root == "summon" && avatars() && bundle_.rules->id == portal_rules &&
        config_.chunk_projection == ChunkProjection::current &&
        (args[1].ends_with("player") || args[1].ends_with("fishing_bobber") ||
         server::prepare_summon(bundle_, wire_, text.substr(args[0].data() - text.data()), execution_world, origin).data);
    if (!loaded_summon && args.size() >= 2 && args[0] == "summon" && avatars() && bundle_.rules->id == portal_rules &&
        config_.chunk_projection == ChunkProjection::current) {
        const auto projectile = gameplay::summoned_throw(args[1], bundle_.protocol);
        const bool bolt = bolt_type(args[1]);
        const bool vehicle = server::cart_data::type(args[1]) != gameplay::CartType::passenger ||
                             !server::cart_data::vessel_id(args[1]).empty();
        const bool crystal = args[1] == "end_crystal" || args[1] == "minecraft:end_crystal";
        const bool dragon = args[1] == "ender_dragon" || args[1] == "minecraft:ender_dragon";
        const bool omen = args[1] == "ominous_item_spawner" || args[1] == "minecraft:ominous_item_spawner";
        const bool fangs = args[1] == "evoker_fangs" || args[1] == "minecraft:evoker_fangs";
        const auto kind = args[1].starts_with("minecraft:") ? args[1].substr(10) : args[1];
        const bool seeker = kind == "eye_of_ender";
        const bool hanging = kind == "painting" || kind == "item_frame" || kind == "glow_item_frame";
        const auto exhibit = contracts::exhibit_type(args[1]);
        const auto skeleton = skeleton_type(args[1]);
        const auto fish = fish_type(args[1]);
        const bool spider = spider_type(args[1]);
        const bool resident = resident_type(args[1]);
        const auto ground = ground_mob_type(args[1]);
        const bool creeper = creeper_type(args[1]);
        if (const auto type = zombie_type(args[1]); type || skeleton || fish || projectile || bolt || crystal || dragon || omen || fangs || seeker || hanging || exhibit || creeper || spider || ground || resident || vehicle) {
            const auto reject = [&](std::string_view key) {
                out.send(sender.id, wire_.system_chat(command_feedback::red_line(command_feedback::translated(std::string(key)))));
            };
            // The tag may contain whitespace inside quoted component values.
            const auto literal = args.size() > 5 ? text.substr(args[5].data() - text.data()) : std::string_view{};
            const auto point = std::span{args}.subspan(2, std::min<std::size_t>(3, args.size() - 2));
            const auto admit = [&](auto actor) {
                if (!actor) return reject(actor.error());
                if (!engine.block(execution_world, summon_arguments::column(bundle_.shape(execution_world), actor->position))) return reject("commands.summon.failed");
                const auto admission = commands_.admit(std::move(*actor), execution_world);
                if (!admission) return reject("commands.summon.failed");
                track_summon(*admission, sender.id);
            };
            if (vehicle) return admit(cart_summon(bundle_, wire_, args[1], execution_world, origin, point, literal));
            if (crystal) return admit(crystal_summon(bundle_, execution_world, origin, point, literal));
            if (dragon) return admit(dragon_summon(bundle_, execution_world, origin, point, literal));
            if (seeker) return admit(eye_summon(bundle_, wire_, execution_world, origin, point, literal));
            if (omen) return admit(ominous_item_summon(bundle_, wire_, execution_world, origin, point, literal));
            if (fangs) return admit(fang_summon(bundle_, execution_world, origin, point, literal));
            if (hanging) return admit(wall_summon(bundle_,wire_,kind,execution_world,origin,point,literal));
            if (exhibit) return admit(exhibit_summon(bundle_,wire_,kind,execution_world,origin,point,literal));
            if (bolt) return admit(summon_bolt(bundle_, execution_world, origin, point, literal));
            if (projectile)
                return admit(projectile_summon(bundle_, wire_, *projectile, execution_world, origin, point, literal));
            if (resident)
                return admit(resident_summon(bundle_, wire_, args[1], execution_world, origin, point, literal));
            if (ground)
                return admit(ground_mob_summon(bundle_, wire_, execution_world, origin, point, literal, *ground));
            if (spider)
                return admit(spider_summon(bundle_, wire_, execution_world, origin, point, literal,
                                           args[1].ends_with("cave_spider")));
            if (creeper)
                return admit(creeper_summon(bundle_, wire_, execution_world, origin, point, literal));
            if (fish)
                return admit(fish_summon(bundle_, wire_, *fish, execution_world, origin, point, literal));
            if (skeleton)
                return admit(skeleton_summon(bundle_, wire_, *skeleton, execution_world, origin, point, literal));
            return admit(zombie_summon(bundle_, wire_, *type, execution_world, origin, point, literal));
        }
    }
    // The session moves one player to another place. Everything else about
    // movement, including every refusal, belongs to the general executor.
    const auto general_movement = [&] {
        if (!operations || args.empty() || (root != "tp" && root != "teleport" && root != "rotate")) return false;
        const bool turn = root == "rotate";
        const auto n = args.size();
        const auto player = [&](std::string_view token) { return token.empty() ? nullptr : command_target(sender, token); };
        const auto one = [&](std::string_view token) {
            return player(token) && (!token.starts_with('@') || server::valid_player_selector(token, false));
        };
        const auto facing = turn ? 2u : 5u;
        if (turn) return true;
        if (n == 2 || n == 3) return !one(args.back()) || (n == 3 && !one(args[1])) || player(args.back()) == (n == 3 ? player(args[1]) : &sender);
        if (n == 4) return !command_point(std::span(args).subspan(1, 3), origin, 0, 0) || !within_border(*command_point(std::span(args).subspan(1, 3), origin, 0, 0));
        if ((n != 5 && n != 7 && n != 8 && n != 9) || !one(args[1])) return true;
        const auto to = command_point(std::span(args).subspan(2, 3), origin, 0, 0);
        if (!to || !within_border(*to)) return true;
        return n > 7 && args[facing] == "facing" && args[facing + 1] == "entity" && !one(args[facing + 2]);
    };
    if (!args.empty() && (team || entity_status || loaded_summon || body_item || framed_loot || general_movement() || entity_score || change_block || choose_entity || component || args.front() == "function" || args.front() == "execute" ||
                          (scores_ && args.front() == "locate" && config_.command_help && locate_commands(*config_.command_help)) ||
                          (scores_ && args.front() == "return") ||
                          (operations && (server::operation_command(args.front()) || planned_attribute || root == "setblock" || root == "fill")) ||
                          (spawnpoint && args.front() == "setworldspawn") ||
                          (scores_ && bundle_.rules->id == portal_rules && args.size() >= 3 &&
                           (args.front() == "tp" || args.front() == "teleport") && args.size() != 4 &&
                           (args[1].starts_with("@a") || args[1].starts_with("@e"))) ||
                          (scores_ && server::geometry::local_placement(args)) ||
                          (args.front() == "place" && (args.size() >= 2 || operations)))) {
        const auto message = [&](std::string text, std::string_view color = "red") {
            out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text(std::move(text), color)));
        };
        const server::Functions empty;
        const auto& functions = config_.data ? config_.data->functions : empty;
        const std::string_view fingerprint = config_.data ? std::string_view(config_.data->fingerprint()) : std::string_view{};
        const auto sky = engine.globals();
        const auto& peer = clients_.at(sender.id);
        const auto roster = (scores_ || reward) ? command_roster() : std::vector<server::CommandPlayer>{};
        server::CommandSource source{
            block_of(sender.position), bundle_, fingerprint, game_rules_, engine, day_time_.value_or(sky.day_time),
            published_ == engine.time() ? settled() : std::nullopt,
            peer.correction || peer.moving || peer.awaiting_resume || sender.awaiting_position, sender.dimension,
            scores_ ? &scores_->board() : nullptr, {reward.has_value() || permission(sender) >= 2, sender.profile.name, roster},
            !score_requests_.empty(), score_requests_.size() < score_reply_limit};
        if (avatars() && bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
            source.summon_wire = &wire_;
        source.score_reply_slots = score_reply_limit - std::min(score_reply_limit, score_requests_.size());
        source.placement_reply_slots = score_reply_limit - std::min(score_reply_limit, placement_requests_.size());
        source.pending_placement_scores = placement_scores_ != 0;
        source.pending_placement_storage = placement_storage_ != 0;
        StorageDraft draft(pending_storage_ ? *pending_storage_ : storage_, bundle_.protocol == 772,
                           storage_bytes_ + (prefix_ ? prefix_->storage_bytes : 0));
        StorageReply data_reply;
        server::CommandSource::ItemError item_error;
        if (reward || (permission(sender) >= 2 && config_.command_help && current_roster(sender))) {
            source.item_error = &item_error;
            source.settings = bundle_.rules->id == portal_rules;
            if (source.settings) source.message_wire = [this]() -> const server::Wire& { return wire_; };
            if (scores_ && bar_requests_.empty() && !prefix_) source.bars = &bars_;
            source.allow_attributes = reward || attribute_commands(*config_.command_help);
            source.sound_seed = sound_seed_.count();
            source.difficulty = difficulty_;
            if (source.settings) source.border = present_border();
            source.allow_spawnpoint = reward || spawnpoint;
            source.world_spawn_column = spawn_column(sender.id);
            source.allow_experience = reward || experience_settled();
            source.allow_modes = source.allow_kill = avatars() && config_.chunk_projection == ChunkProjection::current;
            source.allow_effects = source.allow_modes && (reward || effect_commands(*config_.command_help));
            source.allow_transport = source.allow_modes;
            source.allow_operations = source.allow_modes && (reward || operations);
            if (source.allow_operations)
                source.forced = [&] { return runtime::ForcedChunks{forced_, next_ticket_}; };
            source.spoken = (operations || framed_loot) && !reward;
            source.permission = reward ? std::uint8_t{2} : permission(sender);
            source.force_game_mode = config_.force_game_mode;
            source.allow_default_mode = reward || default_mode_command_enabled(*config_.command_help);
            source.spawn_radius_fits = [&](std::int32_t radius) {
                const auto center = spawn_column(sender.id);
                const auto level = static_cast<std::uint8_t>(32 - radius);
                return center && gameplay::TicketSet{}.add({1, *center, 0, TicketType::start, level},
                                                          DimensionId::overworld, 0, bundle_.limits);
            };
            if (config_.data && config_.data->packs) source.packs = &*config_.data->packs;
            if (config_.data) source.inventory_data = config_.data->game.get();
        }
        if (source.summon_wire && source.item_error) {
            source.inventory_access = {reward || give_command_enabled(*config_.command_help),
                reward || clear_command_enabled(*config_.command_help),
                reward || item_commands(*config_.command_help),
                reward || block_source_commands(*config_.command_help),
                reward || block_target_commands(*config_.command_help),
                reward || loot_command_enabled(*config_.command_help)};
            source.open_inventory = [&](PlayerKey key, gameplay::PlayerInventory& result) {
                const auto found = online_.find({key.hi, key.lo});
                if (found == online_.end()) return false;
                const auto& target = players_.at(found->second);
                if (!current_roster(target)) return false;
                auto inventory = command_inventory(target, engine);
                if (!inventory) return false;
                result = std::move(*inventory);
                return true;
            };
        }
        if (source.item_error && !reward && locate_commands(*config_.command_help)) {
            source.answer_structure = [&](const server::StructureAnswer& result) {
                data_reply.message = wire_.system_chat(structure_reply(result, bundle_.protocol == 772));
                return draft.reserve_reply(data_reply.size());
            };
        }
        std::optional<std::vector<std::string>> reload;
        std::string book_command;
        std::optional<server::PlayerBook> grants;
        server::Unlocks unlocked;
        bool start_debug{};
        if (source.spoken)
            source.read_session = [&](std::string_view query, server::CommandSource::Replies* replies,
                                      const server::text::Source& texts) -> std::optional<std::int32_t> {
                const auto verb = query.substr(0, query.find(' '));
                if (verb == "debug") {
                    if (!replies || source.permission < 3) return {};
                    if (query.starts_with("debug function ")) {
                        const auto id = query.substr(15);
                        if (!id.starts_with('#') && protocol::valid_identifier(id)) {
                            const auto name = (id.contains(':') ? "" : "minecraft:") + std::string(id);
                            if (!functions.known(name))
                                item_error.failure = server::CommandFailure{"arguments.function.unknown", {name}};
                        }
                        return {};
                    }
                    if (query == "debug start" && !debug_.active) {
                        start_debug = true;
                        replies->push_back(command_feedback::translated("commands.debug.started"));
                        return 0;
                    }
                    if (query == "debug start" || !debug_.active)
                        item_error.failure = server::CommandFailure{debug_.active ? "commands.debug.alreadyRunning"
                                                                                 : "commands.debug.notRunning"};
                    // No numeric result is recorded for a successful stop.
                    return {};
                }
                if (verb == "datapack" || verb == "reload") {
                    if (!config_.reload || !has_book() || !config_.data->packs || !replies || !text.ends_with(query)) return {};
                    auto answer = plan_pack(text, text.size() - query.size(), source.permission, &texts);
                    if (answer.failure) {
                        item_error.failure = std::move(answer.failure);
                        return {};
                    }
                    if (answer.selection && pack_request_) return {};
                    reload = std::move(answer.selection);
                    std::ranges::move(answer.replies, std::back_inserter(*replies));
                    return answer.result;
                }
                if (!replies && verb == "advancement") {
                    if (!has_book() || !config_.data->recipe_book->journal || !current_roster(sender)) return {};
                    const auto words = server::command_words(query);
                    if (words.size() != 6 || words[1] != "grant" || words[2] != "@s" || words[3] != "only") return {};
                    const auto& book = *config_.data->recipe_book;
                    auto key = words[4];
                    if (key.starts_with(':')) key.remove_prefix(1);
                    const auto id = book.advancement_ids.find((key.contains(':') ? "" : "minecraft:") + std::string(key));
                    if (id == book.advancement_ids.end()) return 0;
                    const auto& criteria = book.advancements[id->second].criteria;
                    const auto part = std::ranges::find(criteria, words[5], &server::BookCriterion::name);
                    if (part == criteria.end()) return 0;
                    if (!grants) grants = books_.at(sender.profile.uuid);
                    if (!server::change_advancement(book, *grants, true, id->second, part - criteria.begin(), unlocked)) return 0;
                    std::size_t admissions = 1;
                    for (auto a : grants->earned) {
                        const auto& award = book.advancements[a];
                        if (award.experience) ++admissions;
                        if (!award.loot.empty()) ++admissions;
                    }
                    if (!commands_.can_admit(admissions) || !server::save_book(book, *grants)) return {};
                    return 1;
                }
                if (verb == "recipe" || verb == "advancement") {
                    if (!has_book() || !replies || !text.ends_with(query) ||
                        !commands_.can_admit(args.size() + 3)) return {};
                    const auto words = server::command_words(query);
                    std::int32_t changed{};
                    if (verb == "recipe" && recipe_commands(*config_.command_help))
                        recipe_command(sender, query, words, out, &changed);
                    else if (verb == "advancement" && config_.data->recipe_book->journal)
                        advancement_command(sender, query, words, out, &changed);
                    else return {};
                    book_command = query;
                    return changed;
                }
                if (query == "help" || query.starts_with("help ")) {
                    const auto& filtered = config_.permission_help.at(permission(sender));
                    const auto& help = filtered ? filtered : config_.command_help;
                    auto lines = command_usage(*help, query.size() > 4 ? query.substr(5) : std::string_view{});
                    if (!lines) return {};
                    if (replies) for (auto& line : *lines) replies->push_back(protocol::nbt::Tag::string(std::move(line)));
                    return static_cast<std::int32_t>(lines->size());
                }
                if (query == "seed") {
                    if (!config_.local_seed) return {};
                    if (replies) replies->push_back(command_feedback::seed_reply(*config_.local_seed, bundle_.protocol == 772));
                    return static_cast<std::int32_t>(*config_.local_seed);
                }
                if (replies) directory_command(sender, query, out);
                return static_cast<std::int32_t>(listing_order_.size());
            };
        const command_feedback::ActorName actor_name = [&](const BoundActor& actor) -> std::optional<protocol::nbt::Tag> {
            if (!actor.id.value) {
                const auto found = online_.find({actor.high, actor.low});
                if (found == online_.end()) return {};
                return display_name(players_.at(found->second), bundle_.protocol == 772);
            }
            const auto body = engine.entity(actor.level, actor.id);
            auto name = body ? data_entity_name(*body, tables_) : std::nullopt;
            if (name && scores_) name = entity_label(&scores_->board(), {actor.high, actor.low}, std::move(*name));
            return name;
        };
        std::vector<StorageReply> tag_replies;
        if (source.allow_operations)
            source.answer_tags = [&](const server::TagAnswer& answer) {
                const auto label = command_feedback::tag_list_reply(answer, actor_name, bundle_.protocol == 772);
                if (!label) return false;
                auto& reply = tag_replies.emplace_back();
                reply.message = wire_.system_chat(*label);
                return draft.reserve_reply(reply.size());
            };
        if (reward || (source.item_error && item_commands(*config_.command_help))) {
            source.components = &wire_.component_context();
            source.inspect = [&](PlayerKey key, const server::ItemSlots& range,
                                 const server::ItemMatcher& filter) -> std::optional<int> {
                const auto found = online_.find({key.hi, key.lo});
                if (found == online_.end()) return {};
                const auto& target = players_.at(found->second);
                if (!current_roster(target)) return {};
                const auto inventory = command_inventory(target, engine, true);
                if (!inventory) return {};
                return range.count(*inventory, target.held, filter);
            };
        }
        if ((reward || (source.item_error && data_commands(*config_.command_help))) && scores_) {
            using Field = server::CommandSource::DataField;
            source.answer_data = [&](const server::DataAnswer& answer) {
                protocol::nbt::Tag name;
                if (const auto* key = std::get_if<PlayerKey>(&answer.subject)) {
                    const auto found = online_.find({key->hi, key->lo});
                    if (found == online_.end()) return false;
                    name = display_name(players_.at(found->second), bundle_.protocol == 772);
                } else if (const auto* body = std::get_if<server::EntityTarget>(&answer.subject)) {
                    if (auto label = actor_name({body->id, body->uuid.high, body->uuid.low, body->dimension})) name = std::move(*label);
                }
                // A deferred reply may reach the outbox after this
                // command's feedback filter has gone out of scope.
                if (!gameplay::game_rule_value(bundle_, game_rules_, "sendCommandFeedback")) return true;
                const auto label = data_get_reply(answer, engine, tables_, std::move(name));
                if (!label) return false;
                if (answer.forked) {
                    auto& reply = tag_replies.emplace_back();
                    reply.message = wire_.system_chat(*label);
                    return draft.reserve_reply(reply.size());
                }
                data_reply.message = wire_.system_chat(*label);
                return draft.reserve_reply(data_reply.size());
            };
            if (reward || storage_commands(*config_.command_help)) {
                source.read_storage = [&](std::string_view id) { return draft.read(id); };
                source.store_numeric = [&](std::string_view id, std::string_view path,
                                           protocol::nbt::Tag value, std::uint64_t admission) {
                    return draft.assign(id, path, std::move(value), admission);
                };
                source.modify_storage = [&](const server::storage_syntax::Instruction& operation, Field input,
                                            std::uint64_t admission, bool reply) -> server::CommandSource::StorageAttempt {
                    auto answer = storage::evaluate(operation, bundle_.protocol == 772, draft.values(), std::move(input));
                    // Known command failures are translated and can supply
                    // zero. An unsupported projection cannot authorize a
                    // result or any other write in this expansion.
                    if (!answer && answer.error().reason.type() == protocol::nbt::TagType::string)
                        return std::unexpected("Unsupported storage operation.");
                    if (reply) {
                        data_reply = storage_message({}, answer);
                        if (!draft.reserve_reply(data_reply.size()))
                            return std::unexpected("Storage command capacity exceeded.");
                    }
                    server::CommandSource::StorageOutcome result;
                    if (answer) {
                        result.count = answer->modified;
                        auto write = draft.record(*answer, admission);
                        if (!write) return std::unexpected(std::move(write.error()));
                        result.write = std::move(*write);
                    }
                    return result;
                };
            }
            source.read_block = [&](const gameplay::BlockEntity& box, gameplay::BlockState state, BlockPos pos, std::string_view key) -> Field {
                auto root = block_data_source(box, state, pos, tables_, wire_);
                const bool chest_field = (gameplay::is_container(box.kind) || box.pot_sherds) &&
                    (key == "LootTable" || key == "LootTableSeed" || (box.loot && key == "Items"));
                if (!root || (!key.empty() && !root->find(key) && !box.program && key != "components" && !chest_field)) return {};
                return root;
            };
            if (reward || player_data_commands(*config_.command_help))
                source.read_player = [&](PlayerKey key, std::string_view field) -> Field {
                    const auto found = online_.find({key.hi, key.lo});
                    if (found == online_.end()) return {};
                    const auto& target = players_.at(found->second);
                    const auto& client = clients_.at(target.id);
                    if (!current_roster(target) || client.moving || client.correction ||
                        client.awaiting_resume || target.awaiting_position) return {};
                    const auto inventory = command_inventory(target, engine, true);
                    if (!inventory) return {};
                    return player_data_source(*inventory, target.held, true, field, tables_, wire_);
                };
            if (reward || entity_data_commands(*config_.command_help))
                source.read_entity = [&](const gameplay::Entity& actor, std::string_view key) -> Field {
                    auto root = server::entity_data(actor, key, bundle_, wire_.component_context(),
                        [&](const gameplay::Entity& e, std::string_view field) { return entity_data_source(e, field, bundle_, tables_, wire_, palette()); },
                        [&](EntityId id) -> std::optional<gameplay::Entity> {
                            for (const auto level : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end})
                                if (auto e = engine.entity(level, id)) return e;
                            return {};
                        });
                    // Living projections explicitly distinguish omitted fields.
                    // Projectile and drop roots can contain unrelated fields.
                    if (root && !key.empty() && !root->keys().empty() && !root->find(key)) {
                        constexpr std::string_view optional[]{
                            "TicksFrozen", "Tags", "NoGravity", "Owner", "LeftOwner", "HasBeenShot",
                            "data", "inBlockState", "weapon", "ShotAtAngle"};
                        if (std::ranges::find(optional, key) == std::end(optional) &&
                            !(key == "Thrower" && actor.kind == gameplay::EntityKind::item)) return {};
                    }
                    return root;
                };
        }
        const auto first = commands_.next_admission();
        auto result = suspended_ && !reward ? functions.resume(*suspended_->rest, suspended_->born, source, commands_)
                                            : functions.execute(text, source, commands_);
        commands_.visit_from(first, [&](auto, const CommandBody& body, auto) {
            if (const auto* home = contracts::get_if<SetWorldSpawn>(&body)) admitted_spawn_ = chunk_of(home->position);
        });
        if (result && result->suspended) {
            if (!reward && waiting_commands_.size() < max_waiting_commands)
                waiting_commands_.push_back({sender.id, std::string(text), 0, std::move(result->suspended), std::move(result->summons)});
            return;
        }
        if (result && start_debug) debug_ = {true, sender.id, now_, advanced_};
        if (result && reload) request_packs(sender.id, std::move(*reload), out);
        if (result && grants && grants->dirty) {
            books_.at(sender.profile.uuid) = std::move(*grants);
            unlocks(sender, unlocked, out);
            run_reward_functions(engine, out);
        }
        if (result && !book_command.empty()) {
            const auto words = server::command_words(book_command);
            if (words.front() == "recipe") recipe_command(sender, book_command, words, out);
            else advancement_command(sender, book_command, words, out);
            run_reward_functions(engine, out);
        }
        // Preserve the previous read boundary even when a destination
        // overwrites the same score or storage value.
        if (!reward && result && result->query && result->last_score) read_hud(sender.id, *result->query, out, &engine);
        if (result && result->forced) {
            auto& marks = *result->forced;
            forced_ = std::move(marks.columns);
            next_ticket_ = marks.next;
            for (std::size_t i = 0; i < marks.save.size(); ++i)
                if (marks.save[i]) save_forced_chunks_[i] = *marks.save[i];
        }
        if (result && draft.staged) {
            pending_storage_ = std::move(draft.staged);
            storage_bytes_ += draft.bytes;
            for (auto& entry : draft.updates)
                storage_requests_.push_back({entry.admission, std::move(entry.expected), std::move(entry.live)});
        }
        bool pending_return{};
        if (result) {
            using Mode = server::CommandReport::Placement::Mode;
            for (auto& request : result->placements) {
                for (const auto& store : request.command.stores) {
                    if (std::holds_alternative<StorePath>(store.target)) ++placement_storage_;
                    else if (std::holds_alternative<std::vector<ScoreKey>>(store.target)) ++placement_scores_;
                }
                const bool notify = !request.function.name.empty();
                pending_return |= notify;
                command_feedback::OperationLabels labels;
                const auto* draw = request.command.operation ? std::get_if<RandomAction>(&*request.command.operation) : nullptr;
                if (draw && draw->kind == RandomAction::Kind::roll) {
                    // Everyone hears a roll, whatever called it.
                    const auto& who = request.speaker;
                    auto name = who ? actor_name({who->id, who->uuid.high, who->uuid.low, who->dimension}) : std::nullopt;
                    labels.names.push_back(name ? std::move(*name) : display_name(sender, bundle_.protocol == 772));
                    labels.broadcast = true;
                } else if (request.command.operation && request.mode != Mode::silent) {
                    labels = command_feedback::operation_labels(*request.command.operation, std::move(request.typed), actor_name, engine);
                    if (const auto* enchant = std::get_if<contracts::EnchantAction>(&*request.command.operation))
                        labels.enchantment = pack_enchantment(enchant->enchantment);
                    if (const auto* item = std::get_if<contracts::SetActorItem>(&*request.command.operation)) {
                        if (item->targets.size() == 1 && labels.names.size() == 1 && !item->stack.empty()) {
                            // A dropped item is named after its new stack.
                            auto body = engine.entity(item->targets.front().level, item->targets.front().id);
                            if (body && body->kind == gameplay::EntityKind::item) {
                                body->item().stack = item->stack;
                                if (auto name = data_entity_name(*body, tables_)) labels.names.front() = std::move(*name);
                            }
                        }
                        // Each target of a modifier has its own result, so
                        // the answer for several names none.
                        if (item->targets.size() == 1 || !request.modified)
                            labels.names.push_back(stack_label(item->stack, bundle_.protocol == 772, tables_, &wire_));
                    }
                } else if (source.spoken && request.mode != Mode::silent && !request.command.actors.empty()) {
                    std::vector<server::EntityTarget> chosen;
                    for (const auto& actor : request.command.actors)
                        chosen.push_back({actor.level, actor.id, {actor.high, actor.low}});
                    const auto& effect = request.command.effect;
                    labels.success = command_feedback::statement(effect
                        ? server::action_reply::affected(chosen, effect->duration != 0,
                              effect->id == ActorEffect::clear_all ? std::nullopt : std::optional{effect->id}, effect->duration)
                        : server::action_reply::killed(chosen), actor_name, bundle_.protocol == 772);
                }
                auto owner = reward || (request.mode == Mode::silent && !notify) ? std::nullopt : std::optional{sender.id};
                placement_requests_.push_back({request.admission, owner, std::move(request.command),
                                               request.mode == Mode::fork || result->quiet, std::move(request.function), std::move(labels)});
            }
        }
        if (!result && item_error.pending && !reward && waiting_commands_.size() < max_waiting_commands &&
            resuming_.value_or(0) < max_waiting_turns) {
            WaitingCommand again{sender.id, std::string(text), resuming_.value_or(0) + 1};
            if (suspended_) {
                again.rest = suspended_->rest;
                again.births = suspended_->births;
                again.born = suspended_->born;
            }
            waiting_commands_.push_back(std::move(again));
            return;
        }
        // A line that needs what an earlier one changes: the world runs the
        // call line by line, like that of a command block.
        if (!result && item_error.planning && !item_error.failure && item_error.key.empty() && source.allow_operations &&
            source.spoken && !suspended_ && (splits_call(functions, args) ||
                (item_error.live && source.permission >= 2))) {
            StoredPlacement body;
            body.from = body.to = block_of(sender.position);
            body.return_only = true;
            body.operation = RunCommand{std::string(text), sender.key()};
            if (body.valid(sender.dimension) && commands_.can_admit(1)) {
                const auto admission = commands_.admit(body, sender.dimension).value();
                placement_requests_.push_back({admission, sender.id, std::move(body), false});
                return;
            }
        }
        if (reward && !result) return;
        if (item_error.failure && !reward && !item_error.silent) {
            if (result && result->last_score)
                score_requests_.push_back({result->last_score, sender.id, {}, true});
            const bool modern = bundle_.protocol == 772;
            const auto reply = command_feedback::diagnostic(text, command_feedback::command_failure(*item_error.failure, modern), modern);
            out.send(sender.id, wire_.system_chat(reply.message));
            if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
            return;
        }
        if (!result || !item_error.key.empty()) {
            using namespace command_feedback;
            // A known failing terminal test can still have stored zero.
            if (result && result->last_score)
                score_requests_.push_back({result->last_score, sender.id, {}, true});
            if (reward || item_error.silent) return;
            if (item_error.key.empty()) {
                // A scoreboard statement that nobody could read, alone or
                // behind the modifiers of execute.
                auto start = text.rfind(" run ");
                start = start == text.npos ? 0 : start + 5;
                const auto statement = text.substr(start);
                if (start && root == "execute" && config_.command_help && !item_error.planning) {
                    const auto& scoped = config_.permission_help.at(permission(sender));
                    const auto& help = scoped ? scoped : config_.command_help;
                    if (!command_usage(*help, statement.substr(0, statement.find(' ')))) {
                        const auto reply = diagnostic(text, {translated("command.unknown.argument"), start}, bundle_.protocol == 772);
                        out.send(sender.id, wire_.system_chat(reply.message));
                        if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
                        return;
                    }
                }
                if (start && config_.data && config_.data->packs && (statement.starts_with("give ") || statement.starts_with("clear ")))
                    if (const auto fault = inventory_fault(text, start, wire_, &*config_.data->packs)) {
                        const auto reply = diagnostic(text, *fault, bundle_.protocol == 772);
                        out.send(sender.id, wire_.system_chat(reply.message));
                        if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
                        return;
                    }
                if (start)
                    if (const auto fault = message_fault(wire_, text, start)) {
                        const auto reply = diagnostic(text, *fault, bundle_.protocol == 772);
                        out.send(sender.id, wire_.system_chat(reply.message));
                        if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
                        return;
                    }
                if (official_scores() && (statement.starts_with("scoreboard ") || statement.starts_with("team "))) {
                    const score_feedback::Names names{scores_->board(), {}, bundle_.protocol == 772, &tables_};
                    if (auto fault = score_feedback::misread(statement, names)) {
                        if (fault->cursor) *fault->cursor += start;
                        const auto reply = diagnostic(text, *fault, bundle_.protocol == 772);
                        out.send(sender.id, wire_.system_chat(reply.message));
                        if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
                        return;
                    }
                }
                return message(result.error());
            }
            auto key = std::string(item_error.key);
            const auto modern = bundle_.protocol == 772;
            Tag label;
            if (const auto& at = item_error.position)
                label = numeric_arguments(std::move(key), {at->x, at->y, at->z}, modern);
            else if (const auto& limit = item_error.limit)
                label = numeric_arguments(std::move(key), {limit->first, limit->second}, modern);
            else if (!item_error.registry.empty())
                label = translated(std::move(key), strings({item_error.name, item_error.registry}));
            else label = translated(std::move(key), item_error.name.empty() ? Tag{} : strings({item_error.name}));
            const auto reply = diagnostic(text, {std::move(label), item_error.cursor}, bundle_.protocol == 772);
            out.send(sender.id, wire_.system_chat(reply.message));
            if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
            return;
        }
        using Reply = server::CommandReport::Reply;
        if (result->direct_score)
            score_requests_.push_back({result->direct_score, sender.id, {}, false,
                                       result->score_receipts, result->score_sources,
                                           text.starts_with("scoreboard players remove ")});
        if (result->last_score) {
            if (result->reply == Reply::score && !result->direct_score)
                score_requests_.push_back({result->last_score, sender.id, {}, false,
                                           result->score_receipts, result->score_sources,
                                           text.starts_with("scoreboard players remove ")});
            else score_requests_.push_back({result->last_score, sender.id, {}, true});
        }
        // Record effects only once every operation has passed admission.
        // Interleave settings with clocks so each time packet carries
        // the daylight flag in force when its command was admitted.
        std::size_t current_setting{};
        bool setting_reply{};
        const auto apply_settings = [&](std::uint64_t before) {
            using namespace command_feedback;
            while (current_setting < result->settings.size()) {
                const auto& update = result->settings[current_setting];
                if (update.admission && update.admission >= before) break;
                ++current_setting;
                const bool announce = !reward && update.visible;
                Tag answer;
                if (const auto* rule = std::get_if<SetGameRule>(&update.value)) {
                    if (update.admission) {
                        gameplay::set_game_rule(bundle_, game_rules_, *rule);
                        announce_rule(*rule, out);
                        if (rule->name == "doDaylightCycle") daylight_ = rule->value != 0;
                        if (config_.use_spawn_radius && rule->name == "spawnRadius") spawn_radius_ = rule->value;
                    }
                    if (!announce) continue;
                    const auto boolean = bundle_.schema.game_rule(rule->name)->type == GameRuleType::boolean;
                    const auto display = boolean ? std::string(rule->value ? "true" : "false") : std::to_string(rule->value);
                    answer = translated(update.query ? "commands.gamerule.query" : "commands.gamerule.set",
                                        strings({rule->name, display}));
                } else if (const auto* op = std::get_if<SetDifficulty>(&update.value)) {
                    if (update.admission && !config_.host_rules.hardcore) {
                        difficulty_ = op->difficulty;
                        broadcast(difficulty_packet(), out);
                    }
                    if (!announce) continue;
                    const auto label = difficulty_names[op->difficulty];
                    if (!update.success) answer = red_line(translated("commands.difficulty.failure", strings({label})));
                    else {
                        auto text = Tag::list(TagType::compound);
                        text.push(translated("options.difficulty." + std::string(label)));
                        answer = translated(update.query ? "commands.difficulty.query" : "commands.difficulty.success",
                                            std::move(text));
                    }
                } else {
                    if (!announce) continue;
                    answer = mode_reply("commands.defaultgamemode.success", std::get<SetDefaultGameMode>(update.value).mode);
                }
                out.send(sender.id, wire_.system_chat(answer));
                setting_reply = true;
            }
        };
        // Calendar changes keep their ordinary action IDs and clock order.
        for (const auto& clock : result->clocks) {
            if (clock.admission) {
                apply_settings(clock.admission);
                actions_.emplace(clock.admission, Action{sender.id});
            }
            if (const auto* change = std::get_if<SetDayTime>(&clock.result.change)) {
                day_time_ = change->time;
                broadcast(wire_.set_time(engine.time(), *day_time_, daylight_.value_or(sky.daylight_cycle)), out);
            }
        }
        apply_settings(UINT64_MAX);
        for (const auto& wall : result->borders) {
            actions_.emplace(wall.admission, Action{sender.id});
            accept_border(wall.state);
            if (wall.packet) broadcast(*wall.packet, out);
        }
        for (const auto& mode : result->modes) {
            auto& target = players_.at(online_.at({mode.player.hi, mode.player.lo}));
            if (target.profile.game_mode != mode.mode) publish_mode(target, mode.mode, out);
        }
        for (const auto& effect : result->effects) {
            const auto id = online_.at({effect.player.hi, effect.player.lo});
            AvatarView::of(clients_.at(id).avatar).effect_commands.push_back(effect);
        }
        // The start of a function is told before anything it says.
        bool announced{};
        if (source.spoken && result->reply == Reply::function && !(result->scheduled.empty() && result->function.starts_with('#'))) {
            if (result->scheduled.empty()) result->scheduled.push_back(result->function.contains(':') ? result->function : "minecraft:" + result->function);
            out.send(sender.id, wire_.system_chat(command_feedback::function_schedule(result->scheduled)));
            announced = true;
        }
        sound_seed_ += result->sounds;
        publish_messages(result->notifications, out);
        if (reward || setting_reply) return;
        for (const auto& line : result->feedback) {
            // The new stack can announce an advancement before its receipt.
            const auto* key = line.find("translate");
            if (key && key->type() == protocol::nbt::TagType::string && key->text().starts_with("commands.item.entity.set.success."))
                late_lines_.push_back({sender.id, wire_.system_chat(line)});
            else out.send(sender.id, wire_.system_chat(line));
        }
        if (result->show_world_spawn && result->world_spawn && result->statements.empty()) {
            const auto& home = *result->world_spawn;
            const auto p = home.position;
            return message(std::format("Set the world spawn point to {}, {}, {} [{}]", p.x, p.y, p.z, home.angle), "gray");
        }
        if (result->items || result->conditions) {
            using namespace command_feedback;
            std::vector<server::CommandReport::ConditionalReply> counted;
            if (result->items) {
                counted.reserve(result->items->counts.size());
                for (const auto n : result->items->counts)
                    counted.push_back({(n != 0) != result->items->unless, n ? std::optional{n} : std::nullopt});
            }
            const auto& branches = result->conditions ? *result->conditions : counted;
            const bool defer = result->reads_storage && !storage_requests_.empty();
            if (defer && score_requests_.size() + branches.size() > score_reply_limit)
                return message("Storage command capacity exceeded");
            std::vector<StorageReply> replies;
            auto bytes = storage_bytes_;
            for (const auto& [passed, count] : branches) {
                std::string key = passed ? "commands.execute.conditional.pass" : "commands.execute.conditional.fail";
                auto label = count ? numeric_arguments(key + "_count", {*count}, bundle_.protocol == 772)
                                   : translated(std::move(key));
                if (!passed) label = diagnostic("", {std::move(label)}, bundle_.protocol == 772).message;
                if (!defer) out.send(sender.id, wire_.system_chat(label));
                else {
                    auto& reply = replies.emplace_back(wire_.system_chat(label));
                    bytes += reply.size();
                    if (bytes > gameplay::CommandStore::max_bytes) return message("Storage command capacity exceeded");
                }
            }
            // An acknowledged prefix can still have outstanding receipts.
            // Keep the count behind the admission that supplied its value.
            for (auto& reply : replies) {
                storage_bytes_ += reply.size();
                read_hud(sender.id, std::move(reply), out);
            }
            return;
        }
        for (auto& reply : tag_replies) {
            storage_bytes_ += reply.size();
            read_hud(sender.id, std::move(reply), out);
        }
        for (const auto admission : result->births) track_summon(admission, sender.id);
        for (const auto& said : result->statements) {
            auto line = wire_.system_chat(command_feedback::statement(said, actor_name, bundle_.protocol == 772));
            // An advancement for the journey is announced first.
            if (result->travels) late_lines_.push_back({sender.id, std::move(line), 1}); // told a tick after the arrival
            else out.send(sender.id, std::move(line));
        }
        if (result->silent_return || !result->births.empty() || !result->statements.empty()) return;
        switch (result->reply) {
        case Reply::data:
            if (!data_reply.size()) return;
            storage_bytes_ += data_reply.size();
            read_hud(sender.id, std::move(data_reply), out);
            return;
        case Reply::score_read:
            if (!result->last_score) read_hud(sender.id, *result->query, out, &engine);
            return;
        case Reply::stored_placement:
        case Reply::score: return; // report success or failure only when committed
        case Reply::passed: return message("Test passed", "gray");
        case Reply::failed:
            if (!result->quiet) message("Test failed");
            return;
        case Reply::skipped: return message("Condition did not match.", "gray");
        case Reply::placement: return message(std::format("Queued {} block writes.", result->writes), "gray");
        case Reply::calendar:
            out.send(sender.id, wire_.system_chat(command_feedback::calendar_reply(result->clocks.front().result,
                                                                                  bundle_.protocol == 772)));
            return;
        case Reply::group:
            if (component) {
                if (root == "tellraw" || !result->feedback.empty()) return;
                std::vector<PlayerKey> audience;
                if (args[1].starts_with('@'))
                    audience = this->audience(sender, args[1]);
                else if (const auto* named = command_target(sender, args[1])) audience.push_back(named->key());
                const auto* single = audience.size() == 1 ? &players_.at(online_.at({audience[0].hi, audience[0].lo})) : nullptr;
                return title_reply(sender, args[2], single, audience.size(), out);
            }
            if (source.spoken) return; // each leaf has answered for itself
            return message(std::format("Queued {} changes, processed {} score queries and {} clock operations, "
                                       "skipped {} branches.", result->admissions, result->reads,
                                       result->clocks.size(), result->skipped), "gray");
        case Reply::function:
            if (pending_return || !result->returns.empty() || result->expanded_function || result->function_failure) {
                if (!result->scheduled.empty() && !announced)
                    out.send(sender.id, wire_.system_chat(command_feedback::function_schedule(result->scheduled)));
                if (result->function_failure)
                    out.send(sender.id, wire_.system_chat(command_feedback::function_error(*result->function_failure)));
                for (const auto& value : result->returns)
                    out.send(sender.id, wire_.system_chat(command_feedback::function_result(value.name, value.value)));
                return;
            }
            if (announced) return;
            if (result->scheduled.empty() && result->function.starts_with('#')) {
                using namespace command_feedback;
                auto id = result->function.substr(1);
                if (!id.contains(':')) id.insert(0, "minecraft:");
                out.send(sender.id, wire_.system_chat(red_line(translated(
                    "commands.function.scheduled.no_functions", strings({id})))));
                return;
            }
            if (result->reads)
                return message(std::format("Function {} queued {} changes, ran {} score queries and skipped {} conditions.",
                                           result->function, result->admissions, result->reads, result->skipped), "gray");
            if (!result->last_score && result->clocks.empty() && !result->skipped &&
                result->admissions == result->writes)
                return message(std::format("Queued {} block writes for function {}.", result->writes, result->function), "gray");
            return message(std::format("Function {} queued {} changes and skipped {} conditions.",
                                       result->function, result->admissions, result->skipped), "gray");
        }
        return;
    }
    if (extra_command(sender, text, args, out, engine)) return;
    if (args.empty()) return;
    const bool expanded = avatars() && config_.chunk_projection == ChunkProjection::current;
    // A preceding turn in this batch changes the command axes, but a
    // proposed position still awaits the movement verdict. Bound pitch
    // as in player::move before using it in the trigonometric tables.
    const auto& motion = clients_.at(sender.id).motion;
    const float base_yaw = motion ? motion->yaw : sender.yaw;
    const float base_pitch = std::clamp(motion ? motion->pitch : sender.pitch, -90.0f, 90.0f);
    if (spawnpoint && args[0] == "spawnpoint")
        return spawnpoint_command(sender, text, args, execution_world, origin, base_yaw, base_pitch, out);
    if ((root == "playsound" || root == "stopsound" || root == "particle") &&
        config_.command_help && effect_commands(*config_.command_help))
        return effect_command(sender, text, args, base_yaw, base_pitch, out);
    if (args[0] == "rotate") {
        if (args.size() != 4 && args.size() != 5 && args.size() != 6) return;
        auto* chosen = command_target(sender, args[1]);
        if (!chosen) return;
        if (args[2] != "facing") {
            float yaw{}, pitch{};
            if (args.size() != 4 || !rotation_axis(args[2], base_yaw, yaw) ||
                !rotation_axis(args[3], base_pitch, pitch)) return;
            // The official server sends raw angles. A later client movement
            // establishes the new pose, even for out-of-range angles.
            out.send(chosen->id, wire_.player_rotation(yaw, pitch));
        } else {
            std::optional<std::int32_t> tracked;
            bool eyes = false;
            Vec3 point;
            if (args[3] == "entity") {
                if (args.size() < 5 || (args.size() == 6 && args[5] != "feet" && args[5] != "eyes")) return;
                const auto* subject = command_target(sender, args[4]);
                if (!subject) return;
                eyes = args.size() == 6 && args[5] == "eyes";
                point = subject->position;
                if (eyes) {
                    const auto& view = clients_.at(subject->id).avatar;
                    point.y += eye_height(*subject, view.get(), engine, bundle_.schema.content_release);
                }
                tracked = subject->number;
            } else {
                if (args.size() != 6) return;
                const auto to = command_point(std::span(args).subspan(3), sender.position, base_yaw, base_pitch);
                if (!to) return;
                point = *to;
            }
            // Facing a point changes the server pose immediately. It sends
            // a look-at packet without starting a teleport transaction.
            const auto angles = facing_angles(chosen->position, point);
            if (avatars()) {
                const auto state = engine.player(chosen->key());
                if (!state || !state->avatar || state->avatar->living.dead) return;
                const auto& client = clients_.at(chosen->id);
                const bool sneak = client.avatar && client.avatar->needs_sneak(chosen->sneaking, chosen->profile.game_mode == 3);
                if (!commands_.can_admit(sneak ? 2 : 1)) return;
                const auto& pending = client.motion;
                const bool grounded = pending ? pending->on_ground : state->avatar->on_ground;
                request_move(*chosen, server::intent::Move{std::nullopt, angles, grounded});
            } else {
                chosen->yaw = angles.first;
                chosen->pitch = angles.second;
                moved_.insert(chosen->id);
            }
            out.send(chosen->id, wire_.player_look_at(point, tracked, eyes));
        }
        using namespace protocol::nbt;
        auto reply = Tag::compound(), with = Tag::list(TagType::compound);
        with.push(display_name(*chosen, bundle_.protocol >= 772));
        reply.set("with", std::move(with));
        reply.set("translate", Tag::string("commands.rotate.success"));
        out.send(sender.id, wire_.system_chat(reply));
        return;
    }
    if (args[0] == "advancement") {
        advancement_command(sender, text, args, out);
        run_reward_functions(engine, out);
    } else if (args[0] == "recipe") {
        recipe_command(sender, text, args, out);
        run_reward_functions(engine, out);
    } else if (args[0] == "tp" || args[0] == "teleport") {
        const bool destination = args.size() == 2 || args.size() == 3;
        const bool explicit_target = args.size() != (destination ? 2u : 4u);
        if (destination && !expanded) return;
        if (!destination && explicit_target && args.size() != 5 && args.size() != 7 &&
            !(expanded && (args.size() == 8 || args.size() == 9) && args[5] == "facing")) return;
        auto* selected = explicit_target ? command_target(sender, args[1]) : &sender;
        if (!selected) return;
        auto& p = *selected;
        if (clients_.at(p.id).transfer) return;
        Vec3 to;
        const bool turn = destination || args.size() >= 7;
        float yaw{}, pitch{};
        if (destination) {
            const auto* other = command_target(sender, args.back());
            if (!other || other == selected) return;
            to = other->position;
            execution_world = other->dimension;
            yaw = other->yaw;
            pitch = other->pitch;
        } else {
            const auto first = explicit_target ? 2u : 1u;
            if (expanded) {
                const auto point = command_point(std::span(args).subspan(first, 3), origin, base_yaw, base_pitch);
                if (!point) return;
                to = *point;
            } else if (!coordinate(args[first], to.x, true) || !coordinate(args[first + 1], to.y, false) ||
                       !coordinate(args[first + 2], to.z, true)) return;
            if (args.size() == 7) {
                const auto angle = [&](std::string_view token, float base, float& value) {
                    return expanded && token.starts_with('~') ? rotation_axis(token, base, value) : number(token, value);
                };
                if (!angle(args[5], base_yaw, yaw) || !angle(args[6], base_pitch, pitch)) return;
            } else if (args.size() > 7) {
                Vec3 look;
                if (args[6] == "entity") {
                    if (args.size() == 9 && args[8] != "feet" && args[8] != "eyes") return;
                    const auto* subject = command_target(sender, args[7]);
                    if (!subject || subject == selected) return;
                    look = subject->position;
                    if (args.size() == 9 && args[8] == "eyes") {
                        const auto& view = clients_.at(subject->id).avatar;
                        look.y += eye_height(*subject, view.get(), engine, bundle_.schema.content_release);
                    }
                } else {
                    if (args.size() != 9) return;
                    const auto point = command_point(std::span(args).subspan(6), origin, base_yaw, base_pitch);
                    if (!point) return;
                    look = *point;
                }
                std::tie(yaw, pitch) = facing_angles(to, look);
            }
        }
        const auto done = [&] {
            if (!operations) return;
            const auto target = [](const Player& who) {
                const auto key = who.key();
                return server::EntityTarget{who.dimension, {}, {key.hi, key.lo}};
            };
            const std::array moved{target(p)};
            const auto* other = destination ? command_target(sender, args.back()) : nullptr;
            const auto name = [&](const BoundActor& actor) -> std::optional<protocol::nbt::Tag> {
                return display_name(players_.at(online_.at({actor.high, actor.low})), bundle_.protocol == 772);
            };
            auto line = wire_.system_chat(command_feedback::statement(
                other ? server::action_reply::moved(moved, target(*other)) : server::action_reply::moved(moved, to),
                name, bundle_.protocol == 772));
            // As above for planned commands: after the news of the arrival.
            if (execution_world != p.dimension) late_lines_.push_back({sender.id, std::move(line), 1});
            else out.send(sender.id, std::move(line));
        };
        // Validate all inputs and reserve room for both ticket pairs, the
        // relocation and any immediate turn before changing view state.
        if (!within_border(to) || std::abs(to.y) > INT32_MAX) return;
        if (execution_world != p.dimension) {
            std::optional<std::pair<float, float>> angles;
            if (turn) angles.emplace(std::fmod(yaw, 360.f), std::clamp(pitch, -90.f, 90.f));
            done();
            teleport_level(p, execution_world, to, angles, engine);
            return;
        }
        const auto column = chunk_of(block_of(to));
        const bool turn_here = avatars() && turn && engine.generation({p.dimension, column}).has_value();
        const auto tickets = column == chunk_of(block_of(p.position)) ? 0u : 4u;
        if (!commands_.can_admit(tickets + (avatars() ? 1u : 0u) + (turn_here ? 1u : 0u))) return;
        const bool stationary = to == p.position;
        // Capture eligibility before relocating the camera clears any
        // interaction or changes the player's column and presence flags.
        const bool local = selected == &sender && !turn && !p.awaiting_position && !p.presence_dirty &&
                           !clients_.at(p.id).awaiting_resume && teleport_ready(p) &&
                           clients_.at(p.id).avatar->previous->position == p.position;
        if (!relocate_camera(p, to)) return;
        done();
        if (stationary) view_.move(p.id, {p.dimension, to, p.view_distance, config_.tracking_distance});
        auto& c = clients_.at(p.id);
        c.hit.reset();
        c.pending_camera.reset();
        if (c.camera) {
            c.camera.reset();
            out.send(p.id, wire_.set_camera(p.number));
        }
        if (turn) {
            p.yaw = std::fmod(yaw, 360.0f);
            p.pitch = std::clamp(pitch, -90.0f, 90.0f);
            moved_.insert(p.id);
        }
        if (avatars()) {
            // Order the relocation before later selection and departure inputs.
            // Confirm only after the rules have resolved preceding movement.
            Action relocation{p.id};
            relocation.teleport = true;
            relocation.local_teleport = local;
            admit(PlayerPresence{p.key(), to, p.profile.game_mode == 3, true, p.held}, std::move(relocation));
            c.turn_after_load = false;
            if (turn) {
                if (turn_here)
                    admit(PlayerMove{p.key(), to, p.yaw, p.pitch}, {p.id});
                else c.turn_after_load = true;
            }
            p.presence_dirty = false;
            p.awaiting_position = true;
            c.awaiting_resume = true;
        } else send_position(p, out);
    } else if (args[0] == "gamemode" && (args.size() == 2 || args.size() == 3)) {
        const auto parsed = player_mode(args[1]);
        if (!parsed || (*parsed == 2 && (!expanded || bundle_.rules->id != portal_rules)) ||
            (*parsed == 3 && !avatars())) return;
        const auto mode = *parsed;
        if (expanded) return mode_command(sender, args.size() == 3 ? args[2] : "@s", mode, out);
        auto* player = args.size() == 3 ? command_target(sender, args[2]) : &sender;
        if (!player) return;
        if (avatars()) {
            if (!commands_.can_admit(1)) return;
            admit(PlayerMode{player->key(), mode}, {player->id});
        }
        publish_mode(*player, mode, out);
    } else if (!difficulty_ && args[0] == "difficulty" && args.size() == 2) {
        // Embedded sessions without a server setting only forward changes.
        for (std::uint8_t i = 0; i < difficulty_names.size(); ++i)
            if (args[1] == difficulty_names[i]) admit(SetDifficulty{i}, {sender.id});
    }
}

const gameplay::Scoreboard* Sessions::selector_scores(std::string_view text) const {
    if (!scores_ || (!text.contains("scores={") && !text.contains("team=") &&
                     !(text.starts_with("team ") && text.ends_with(" *")) &&
                     !(text.starts_with("scoreboard ") && (text.contains(" * ") || text.ends_with(" *"))))) return nullptr;
    // A command prefix can leave earlier writes outside the queue, still
    // awaiting publication. Neither those nor queued mutations are visible.
    if (placement_scores_ || std::ranges::any_of(score_requests_, [](const auto& request) { return !request.query; }) ||
        !commands_.all_pending([](auto, const auto& body, auto) { return !contracts::holds_alternative<ScoreMutation>(body); }))
        return nullptr;
    return &scores_->board();
}

std::optional<std::uint64_t> Sessions::settled() const {
    if (!prefix_) return settled_admission_;
    if (prefix_->pending || !prefix_->own_turns) return {};
    return prefix_->admission + 1;
}

bool Sessions::prefix_current() const {
    return prefix_ && !prefix_->pending && commands_.next_admission() - (prefix_->admission + 1) == commands_.size();
}

bool Sessions::experience_settled() const {
    // Read only published levels. Some inventory commands spend or grant
    // experience without an explicit ChangeExperience admission. A frozen
    // prefix may already have left the queue ahead of its final publication.
    // The turns of the players in it spend and grant none.
    const auto first = settled();
    return (!prefix_ || (first && commands_.next_admission() - *first == commands_.size())) &&
        commands_.all_pending([](auto, const CommandBody& body, auto) {
            return !contracts::holds_alternative<ChangeExperience>(body) && !contracts::holds_alternative<LoseExperience>(body) &&
                   !contracts::holds_alternative<PickUp>(body) && !contracts::holds_alternative<ContainerClick>(body) &&
                   !contracts::holds_alternative<ContainerButton>(body) && !contracts::holds_alternative<PlayerDeath>(body) &&
                   !contracts::holds_alternative<PlayerRespawn>(body);
        });
}

std::vector<server::CommandPlayer> Sessions::command_roster(std::string_view expression) const {
    // A function can contain selectors that aren't in its caller's text.
    const bool levels = (expression.empty() || expression.contains("level=")) && experience_settled();
    std::vector<server::CommandPlayer> players;
    players.reserve(listing_order_.size());
    for (const auto id : listing_order_) {
        const auto& player = players_.at(id);
        const auto& client = clients_.at(id);
        std::optional<gameplay::player::Stance> pose;
        if (const auto& view = client.avatar; view && view->previous && !view->previous->living.dead &&
            !view->respawning && !view->pending_death) {
            const bool sneak = player.sneaking && player.profile.game_mode != 3 && !view->flying;
            pose = gameplay::player::Pose{view->forced_pose, sneak, view->scale()}.id();
        }
        players.push_back({player.key(), player.profile.name, player.position, player.profile.game_mode,
                           !player.awaiting_position && !client.correction && !client.moving && !client.awaiting_resume,
                           player.yaw, player.pitch, pose, levels ? client.published_level : std::nullopt, player.dimension,
                           bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current});
        if (has_book() && config_.data->recipe_book->journal) {
            const auto it = books_.find(player.profile.uuid);
            if (it != books_.end()) {
                players.back().advancement_data = config_.data->recipe_book.get();
                players.back().advancements = &it->second;
            }
        }
        players.back().sneaking = player.sneaking;
        players.back().keys = client.held_keys;
    }
    return players;
}

Sessions::Player* Sessions::command_target(Player& sender, std::string_view name) {
    if ((!config_.allow_local_commands && !config_.verified_only && !config_.access) ||
        name.empty() || name.size() > 1024) return nullptr;
    if (name == "@s" || name == "@p") return &sender;
    if (avatars() && config_.chunk_projection == ChunkProjection::current) {
        const auto online = command_roster(name);
        const auto key = server::select_command_player(name, sender.key(), online, selector_scores(name));
        if (!key) {
            const auto found = name.starts_with('@') && !server::valid_player_selector(name, true) ? this->audience(sender, name)
                                                                                                    : std::vector<PlayerKey>{};
            return found.size() == 1 ? &players_.at(online_.at({found[0].hi, found[0].lo})) : nullptr;
        }
        const auto it = online_.find({key->hi, key->lo});
        return it == online_.end() ? nullptr : &players_.at(it->second);
    }
    for (auto& [_, player] : players_)
        if (player.profile.name == name) return &player;
    return nullptr;
}

} // namespace circuit::view
