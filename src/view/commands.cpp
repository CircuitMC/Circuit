// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
namespace {
using Words = std::vector<std::string_view>;

Words split(std::string_view text) {
    Words words;
    while (!text.empty()) {
        const auto start = text.find_first_not_of(' ');
        if (start == std::string_view::npos) break;
        text.remove_prefix(start);
        const auto end = text.find(' ');
        words.push_back(text.substr(0, end));
        if (end == std::string_view::npos) break;
        text.remove_prefix(end);
    }
    return words;
}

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

void Sessions::send_position(Player& p, net::Outbox& out) {
    auto& c = clients_.at(p.id);
    if (c.teleport == INT32_MAX) throw std::overflow_error("teleport number exhausted");
    p.awaiting_position = true;
    out.send(p.id, wire_.player_position(++c.teleport, p.position, p.yaw, p.pitch));
}

void Sessions::publish_mode(Player& p, std::uint8_t mode, net::Outbox& out) {
    const bool hidden = p.profile.game_mode == 3;
    p.profile.game_mode = mode;
    if (hidden != (mode == 3)) moved_.insert(p.id);
    auto& client = clients_.at(p.id);
    client.digging.reset();
    client.sprinting = false;
    const auto abilities = wire_.player_abilities(mode == 3 ? 7 : mode == 1 ? 0x0d : 0, 0.05f, 0.1f);
    out.send(p.id, abilities);
    out.send(p.id, wire_.game_event(3, static_cast<float>(mode)));
    const auto change = wire_.player_info_game_mode(p.profile.uuid, mode);
    for (const auto& [id, _] : clients_) out.send(id, change);
    out.send(p.id, abilities);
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
}

void Sessions::local_command(Player& sender, std::string_view text, net::Outbox& out, const runtime::Engine& engine) {
    // Only the explicitly enabled loopback server dispatches these commands.
    // Use complete tokens and never interpret an arbitrary target as the sender.
    if (text.size() > 1024) return;
    const auto args = split(text);
    if (extra_command(sender, args, out, engine)) return;
    if (args.empty()) return;
    const auto target = [&](std::string_view name) -> Player* {
        if (name == "@s" || name == "@p") return &sender;
        for (auto& [_, player] : players_)
            if (player.profile.name == name) return &player;
        return nullptr;
    };
    if (args[0] == "recipe") {
        recipe_command(sender, args, out);
    } else if (args[0] == "time" || args[0] == "weather") {
        calendar_command(sender, args, out, engine);
    } else if (args[0] == "tp" || args[0] == "teleport") {
        const auto first = args.size() == 4 ? 1u : 2u;
        if (first == 2 && args.size() != 5 && args.size() != 7) return;
        auto* selected = first == 2 ? target(args[1]) : &sender;
        if (!selected) return;
        auto& p = *selected;
        Vec3 to;
        if (!coordinate(args[first], to.x, true) || !coordinate(args[first + 1], to.y, false) ||
            !coordinate(args[first + 2], to.z, true)) return;
        const bool turn = args.size() == 7;
        float yaw{}, pitch{};
        if (turn && (!number(args[5], yaw) || !number(args[6], pitch))) return;
        if (!relocate_camera(p, to)) return;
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
            admit(PlayerPresence{p.key(), to, p.profile.game_mode == 3, true, p.held}, {p.id});
            c.turn_after_load = false;
            if (turn) {
                if (engine.column({DimensionId::overworld, chunk_of(block_of(to))}))
                    admit(PlayerMove{p.key(), to, p.yaw, p.pitch}, {p.id});
                else c.turn_after_load = true;
            }
            p.presence_dirty = false;
            p.awaiting_position = true;
            c.awaiting_resume = true;
        } else send_position(p, out);
    } else if (args[0] == "gamemode" && (args.size() == 2 || args.size() == 3)) {
        auto* player = args.size() == 3 ? target(args[2]) : &sender;
        if (!player) return;
        std::uint8_t mode;
        if (args[1] == "creative" || args[1] == "survival") mode = args[1] == "creative";
        else if (args[1] == "spectator" && avatars()) mode = 3;
        else return;
        if (avatars()) admit(PlayerMode{player->key(), mode}, {player->id});
        publish_mode(*player, mode, out);
    } else if (args[0] == "gamerule" && args.size() == 3) {
        const auto* rule = bundle_.schema.game_rule(args[1]);
        if (!rule) return;
        SetGameRule set{std::string(args[1]), 0};
        if (rule->type == GameRuleType::boolean) {
            if (args[2] != "true" && args[2] != "false") return;
            set.value = args[2] == "true";
        } else if (!number(args[2], set.value)) return;
        if (gameplay::check_game_rule(bundle_, set)) {
            if (set.name == "doDaylightCycle") daylight_ = set.value != 0;
            if (config_.use_spawn_radius && set.name == "spawnRadius") spawn_radius_ = set.value;
            admit(std::move(set), {sender.id});
        }
    } else if (args[0] == "difficulty" && args.size() == 2) {
        constexpr std::string_view names[]{"peaceful", "easy", "normal", "hard"};
        for (std::uint8_t i = 0; i < std::size(names); ++i)
            if (args[1] == names[i]) admit(SetDifficulty{i}, {sender.id});
    }
}

} // namespace circuit::view
