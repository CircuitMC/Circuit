// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "difficulty.hpp"
#include "avatar.hpp"
#include "calendar_feedback.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "../server/server_data.hpp"
#include "../server/command_target.hpp"
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <numbers>
#include <ranges>
#include <span>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
namespace {
protocol::nbt::Tag mode_reply(std::string key, std::uint8_t mode, protocol::nbt::Tag name = {}) {
    using namespace protocol::nbt;
    auto fields = Tag::list(TagType::compound);
    if (name.type() != TagType::end) fields.push(std::move(name));
    fields.push(command_feedback::translated(mode == 1 ? "gameMode.creative" :
                                              mode == 3 ? "gameMode.spectator" : "gameMode.survival"));
    auto result = Tag::compound();
    result.set("with", std::move(fields));
    result.set("translate", Tag::string(std::move(key)));
    return result;
}

protocol::nbt::Tag seed_reply(std::int64_t seed, bool modern) {
    using protocol::nbt::Tag;
    const auto wrap = [](std::string key, Tag value) {
        auto values = Tag::list(protocol::nbt::TagType::compound);
        values.push(std::move(value));
        auto message = Tag::compound();
        message.set("with", std::move(values));
        message.set("translate", Tag::string(std::move(key)));
        return message;
    };
    auto body = Tag::compound(), click = Tag::compound(), hover = Tag::compound(), hint = Tag::compound();
    const auto text = std::to_string(seed);
    click.set("action", Tag::string("copy_to_clipboard"));
    click.set("value", Tag::string(text));
    hint.set("translate", Tag::string("chat.copy.click"));
    if (modern) {
        hover.set("action", Tag::string("show_text"));
        hover.set("value", std::move(hint));
        body.set("click_event", std::move(click));
    } else {
        hover.set("contents", std::move(hint));
        hover.set("action", Tag::string("show_text"));
        body.set("hoverEvent", std::move(hover));
        body.set("clickEvent", std::move(click));
    }
    body.set("color", Tag::string("green"));
    body.set("insertion", Tag::string(text));
    body.set("text", Tag::string(text));
    if (modern) body.set("hover_event", std::move(hover));
    return wrap("commands.seed.success", wrap("chat.square_brackets", std::move(body)));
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

bool rotation_axis(std::string_view token, float base, float& out) {
    const bool relative = token.starts_with('~');
    if (relative) token.remove_prefix(1);
    float value{};
    if (!(relative && token.empty()) &&
        (token.find_first_not_of("-.0123456789") != token.npos || !number(token, value))) return false;
    out = relative ? base + value : value;
    return std::isfinite(out);
}

std::optional<Vec3> command_point(std::span<const std::string_view> args, Vec3 origin, float yaw, float pitch) {
    Vec3 result;
    if (args[0].starts_with('^')) {
        const auto local = [](std::string_view token, double& value) {
            return token.starts_with('^') && (token.size() == 1 || coordinate(token.substr(1), value, false));
        };
        Vec3 offset{};
        if (!local(args[0], offset.x) || !local(args[1], offset.y) || !local(args[2], offset.z)) return {};
        // Express left, up and forward in the command source's local basis.
        constexpr float radians = std::numbers::pi_v<float> / 180;
        const float heading = (yaw + 90) * radians;
        const auto direction = [heading](float elevation) {
            const float horizontal = gameplay::table_cos(elevation);
            return Vec3{gameplay::table_cos(heading) * horizontal, gameplay::table_sin(elevation),
                        gameplay::table_sin(heading) * horizontal};
        };
        const auto forward = direction(-pitch * radians);
        const auto up = direction((90 - pitch) * radians);
        const Vec3 left{up.y * forward.z - up.z * forward.y, up.z * forward.x - up.x * forward.z,
                        up.x * forward.y - up.y * forward.x};
        const auto axis = [&](double Vec3::*member) {
            return origin.*member + (forward.*member * offset.z + up.*member * offset.y + left.*member * offset.x);
        };
        result = {axis(&Vec3::x), axis(&Vec3::y), axis(&Vec3::z)};
    } else {
        const auto axis = [](std::string_view token, double base, bool center, double& value) {
            if (!token.starts_with('~')) return coordinate(token, value, center);
            if (token.size() != 1 && !coordinate(token.substr(1), value, false)) return false;
            value += base;
            return true;
        };
        if (!axis(args[0], origin.x, true, result.x) ||
            !axis(args[1], origin.y, false, result.y) ||
            !axis(args[2], origin.z, true, result.z)) return {};
    }
    if (!finite(result)) return {};
    return result;
}

float eye_height(const Sessions::Player& subject, const AvatarView* view, const runtime::Engine& engine,
                 std::string_view release) {
    if (subject.profile.game_mode == 3) return 1.62f;
    const bool flying = view && view->flying;
    auto pose = view ? view->forced_pose : 0;
    if (flying) {
        // Flying suppresses the sneak key and the published pose cache,
        // but a low ceiling still lowers the target's eye anchor.
        const auto shapes = [&](BlockPos cell) -> std::span<const gameplay::registry::Box> {
            const auto state = engine.block(DimensionId::overworld, cell);
            if (!state) return {};
            return gameplay::physics::collision_boxes(*state, release);
        };
        pose = gameplay::player::forced_pose(subject.position, shapes);
    }
    if (pose == 3) return 0.4f;
    if (pose == 5 || (subject.sneaking && !flying)) return 1.27f;
    return 1.62f;
}

std::pair<float, float> facing_angles(Vec3 from, Vec3 to) {
    constexpr auto degrees = 180.0 / std::numbers::pi;
    const double dx = to.x - from.x, dz = to.z - from.z;
    float yaw = static_cast<float>(std::atan2(dz, dx) * degrees) - 90;
    if (yaw < -180) yaw += 360;
    return {yaw, static_cast<float>(-std::atan2(to.y - from.y, std::hypot(dx, dz)) * degrees)};
}
} // namespace

void Sessions::send_position(Player& p, net::Outbox& out) {
    auto& c = clients_.at(p.id);
    if (c.teleport == INT32_MAX) throw std::overflow_error("teleport number exhausted");
    p.awaiting_position = true;
    if (c.avatar) c.avatar->flight = {};
    out.send(p.id, wire_.player_position(++c.teleport, p.position, p.yaw, p.pitch));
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
    if (find(notice.sender)) out.send(notice.sender, notice.reply);
}

void Sessions::mode_command(Player& sender, std::string_view token, std::uint8_t mode, net::Outbox& out) {
    const auto selected = server::select_command_audience(token, sender.key(), command_roster(token), selector_scores(token));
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
        admit(PlayerMode{p->key(), mode}, {p->id});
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
    client.digging.reset();
    client.sprinting = false;
    if (client.avatar && (mode == 1 || mode == 3)) {
        client.avatar->flight = {};
        client.avatar->flight.ignore_before = commands_.next_admission();
    }
    std::uint8_t flags = mode == 3 ? 7 : mode == 1 ? 0x0d : 0;
    if (client.avatar && config_.chunk_projection == ChunkProjection::current) {
        // Re-entering creative from spectator retains flight.
        client.avatar->flying = mode == 3 || (mode == 1 && (hidden || client.avatar->flying));
        if (client.avatar->flying) flags |= 2;
    }
    if (!deferred) mode_frames(p, mode, flags, out);
    if (mode != 3 && client.camera) {
        client.camera.reset();
        out.send(p.id, wire_.set_camera(p.number));
        send_position(p, out);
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

void Sessions::local_command(Player& sender, std::string_view text, net::Outbox& out, const runtime::Engine& engine) {
    // Only the explicitly enabled loopback server dispatches these commands.
    // Use complete tokens and never interpret an arbitrary target as the sender.
    if (text.size() > 1024) return;
    if (avatars() && config_.local_seed && text == "seed") {
        out.send(sender.id, wire_.system_chat(seed_reply(*config_.local_seed, bundle_.protocol == 772)));
        return;
    }
    if (difficulty_ && (text == "difficulty" || text.starts_with("difficulty ")))
        return difficulty_command(sender, text, out);
    if (text == "forceload" || text.starts_with("forceload ")) return forceload_command(sender, text, out);
    if (text == "gamerule" || text.starts_with("gamerule ")) return gamerule_command(sender, text, out);
    const auto root = text.substr(0, text.find(' '));
    if (config_.command_help && (root == "list" || root == "help")) return directory_command(sender, text, out);
    if (scores_ && root == "scoreboard") return score_command(sender.id, text, out);
    if (scores_ && root == "bossbar") return bar_command(sender, text, out);
    if (root == "title" || root == "tellraw") return component_command(sender, text, out);
    if (root == "time" || root == "weather") {
        // Keep empty arguments, including the last one. Their exact position
        // determines whether to run the command or underline the separator.
        Words fields;
        for (auto field : std::views::split(text, ' ')) fields.emplace_back(field.begin(), field.end());
        return calendar_command(sender, fields, out, engine);
    }
    const auto args = server::command_words(text);
    if (!args.empty() && (args.front() == "function" || args.front() == "execute" ||
                          (args.size() >= 2 && args.front() == "place" && args[1] == "template"))) {
        const auto message = [&](std::string text, std::string_view color = "red") {
            out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text(std::move(text), color)));
        };
        const server::Functions empty;
        const auto& functions = config_.data ? config_.data->functions : empty;
        const std::string_view fingerprint = config_.data ? std::string_view(config_.data->fingerprint()) : std::string_view{};
        const auto sky = engine.globals();
        const auto& peer = clients_.at(sender.id);
        const auto roster = scores_ ? command_roster() : std::vector<server::CommandPlayer>{};
        const server::CommandSource source{
            block_of(sender.position), bundle_, fingerprint, game_rules_, engine, day_time_.value_or(sky.day_time),
            !prefix_ && published_ == engine.time() ? std::optional{settled_admission_} : std::nullopt,
            peer.correction || peer.moving || peer.awaiting_resume || sender.awaiting_position, DimensionId::overworld,
            scores_ ? &scores_->board() : nullptr, {config_.allow_local_commands, sender.profile.name, roster},
            !score_requests_.empty(), score_requests_.size() < score_reply_limit};
        const auto result = functions.execute(text, source, commands_);
        if (!result) return message(result.error());
        if (result->last_score)
            score_requests_.push_back({result->last_score, sender.id, {},
                                       result->reply != server::CommandReport::Reply::score,
                                       result->score_receipts, result->score_sources});
        // Record effects only once every operation has passed admission.
        // Calendar changes keep their ordinary action IDs and clock order.
        for (const auto& clock : result->clocks) {
            if (clock.admission) actions_.emplace(clock.admission, Action{sender.id});
            if (const auto* change = std::get_if<SetDayTime>(&clock.result.change)) {
                day_time_ = change->time;
                broadcast(wire_.set_time(engine.time(), *day_time_, daylight_.value_or(sky.daylight_cycle)), out);
            }
        }
        using Reply = server::CommandReport::Reply;
        switch (result->reply) {
        case Reply::score_read: return read_hud(sender.id, *result->query, out);
        case Reply::score: return; // report success or failure only when committed
        case Reply::passed: return message("Test passed", "gray");
        case Reply::failed: return message("Test failed");
        case Reply::skipped: return message("Condition did not match.", "gray");
        case Reply::placement: return message(std::format("Queued {} block writes.", result->writes), "gray");
        case Reply::calendar:
            out.send(sender.id, wire_.system_chat(command_feedback::calendar_reply(result->clocks.front().result,
                                                                                  bundle_.protocol == 772)));
            return;
        case Reply::group:
            return message(std::format("Queued {} changes, processed {} score queries and {} clock operations, "
                                       "skipped {} branches.", result->admissions, result->reads,
                                       result->clocks.size(), result->skipped), "gray");
        case Reply::function:
            if (result->reads)
                return message(std::format("Function {} queued {} changes, ran {} score queries and skipped {} conditions.",
                                           result->function, result->admissions, result->reads, result->skipped), "gray");
            if (!result->last_score && result->clocks.empty() && !result->skipped)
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
    if (args[0] == "recipe") {
        recipe_command(sender, args, out);
    } else if (args[0] == "tp" || args[0] == "teleport") {
        const bool destination = args.size() == 2 || args.size() == 3;
        const bool explicit_target = args.size() != (destination ? 2u : 4u);
        if (destination && !expanded) return;
        if (!destination && explicit_target && args.size() != 5 && args.size() != 7 &&
            !(expanded && (args.size() == 8 || args.size() == 9) && args[5] == "facing")) return;
        auto* selected = explicit_target ? command_target(sender, args[1]) : &sender;
        if (!selected) return;
        auto& p = *selected;
        Vec3 to;
        const bool turn = destination || args.size() >= 7;
        float yaw{}, pitch{};
        if (destination) {
            const auto* other = command_target(sender, args.back());
            if (!other || other == selected) return;
            to = other->position;
            yaw = other->yaw;
            pitch = other->pitch;
        } else {
            const auto first = explicit_target ? 2u : 1u;
            if (expanded) {
                const auto point = command_point(std::span(args).subspan(first, 3), sender.position, base_yaw, base_pitch);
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
                    const auto point = command_point(std::span(args).subspan(6), sender.position, base_yaw, base_pitch);
                    if (!point) return;
                    look = *point;
                }
                std::tie(yaw, pitch) = facing_angles(to, look);
            }
        }
        // Validate all inputs and reserve room for both ticket pairs, the
        // relocation and any immediate turn before changing view state.
        if (!within_border(to) || std::abs(to.y) > INT32_MAX) return;
        const auto column = chunk_of(block_of(to));
        const bool turn_here = avatars() && turn && engine.column({DimensionId::overworld, column}).has_value();
        const auto tickets = column == chunk_of(block_of(p.position)) ? 0u : 4u;
        if (!commands_.can_admit(tickets + (avatars() ? 1u : 0u) + (turn_here ? 1u : 0u))) return;
        const bool stationary = to == p.position;
        // Capture eligibility before relocating the camera clears any
        // interaction or changes the player's column and presence flags.
        const bool local = selected == &sender && !turn && !p.awaiting_position && !p.presence_dirty &&
                           !clients_.at(p.id).awaiting_resume && teleport_ready(p) &&
                           clients_.at(p.id).avatar->previous->position == p.position;
        if (!relocate_camera(p, to)) return;
        if (stationary) view_.move(p.id, {DimensionId::overworld, to, p.view_distance, config_.tracking_distance});
        auto& c = clients_.at(p.id);
        c.digging.reset();
        c.hit.reset();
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
        std::uint8_t mode;
        if (args[1] == "creative" || args[1] == "survival") mode = args[1] == "creative";
        else if (args[1] == "spectator" && avatars()) mode = 3;
        else return;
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
    if (!scores_ || !text.contains("scores={")) return nullptr;
    // A command prefix can leave earlier writes outside the queue, still
    // awaiting publication. Neither those nor queued mutations are visible.
    if (std::ranges::any_of(score_requests_, [](const auto& request) { return !request.query; }) ||
        !commands_.all_pending([](auto, const auto& body, auto) { return !std::holds_alternative<ScoreMutation>(body); }))
        return nullptr;
    return &scores_->board();
}

bool Sessions::experience_settled() const {
    // Read only published levels. Some inventory commands spend or grant
    // experience without an explicit ChangeExperience admission. A frozen
    // prefix may already have left the queue ahead of its final publication.
    return !prefix_ &&
        commands_.all_pending([](auto, const CommandBody& body, auto) {
            return !std::holds_alternative<ChangeExperience>(body) && !std::holds_alternative<LoseExperience>(body) &&
                   !std::holds_alternative<PickUp>(body) && !std::holds_alternative<ContainerClick>(body) &&
                   !std::holds_alternative<ContainerButton>(body) && !std::holds_alternative<PlayerDeath>(body) &&
                   !std::holds_alternative<PlayerRespawn>(body);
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
        std::optional<std::int32_t> pose;
        if (const auto& view = client.avatar; view && view->previous && !view->previous->living.dead &&
            !view->respawning && !view->pending_death) {
            const bool sneak = player.sneaking && player.profile.game_mode != 3 && !view->flying;
            pose = gameplay::player::Pose{view->forced_pose, sneak}.id();
        }
        players.push_back({player.key(), player.profile.name, player.position, player.profile.game_mode,
                           !player.awaiting_position && !client.correction && !client.moving && !client.awaiting_resume,
                           player.yaw, player.pitch, pose, levels ? client.published_level : std::nullopt});
    }
    return players;
}

Sessions::Player* Sessions::command_target(Player& sender, std::string_view name) {
    if (!config_.allow_local_commands || name.empty() || name.size() > 1024) return nullptr;
    if (name == "@s" || name == "@p") return &sender;
    if (avatars() && config_.chunk_projection == ChunkProjection::current) {
        const auto online = command_roster(name);
        const auto key = server::select_command_player(name, sender.key(), online, selector_scores(name));
        if (!key) return nullptr;
        const auto it = online_.find({key->hi, key->lo});
        return it == online_.end() ? nullptr : &players_.at(it->second);
    }
    for (auto& [_, player] : players_)
        if (player.profile.name == name) return &player;
    return nullptr;
}

} // namespace circuit::view
