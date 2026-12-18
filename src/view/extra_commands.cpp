// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "summon_arguments.hpp"
#include "title.hpp"
#include "command_feedback.hpp"
#include "../server/functions.hpp"
#include "../server/command_target.hpp"
#include "animal_summon.hpp"
#include "item_summon.hpp"
#include "avatar.hpp"
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/fixture_runner.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <charconv>
#include <format>
#include <limits>
#include <utility>

namespace circuit::view {
using namespace contracts;
namespace {
namespace effects = gameplay::effects;
namespace living = gameplay::living;
namespace nbt = protocol::nbt;
using Words = std::vector<std::string_view>;

bool integer(std::string_view token, std::int32_t& value) {
    const auto [end, ec] = std::from_chars(token.data(), token.data() + token.size(), value);
    return ec == std::errc{} && end == token.data() + token.size();
}

nbt::Tag message(std::string key, std::initializer_list<std::string> values = {}) {
    auto tag = nbt::Tag::compound();
    tag.set("translate", nbt::Tag::string(std::move(key)));
    if (values.size()) {
        auto args = nbt::Tag::list(nbt::TagType::string);
        for (const auto& value : values) args.push(nbt::Tag::string(value));
        tag.set("with", std::move(args));
    }
    return tag;
}

nbt::Tag effect_reply(std::string key, std::optional<std::uint8_t> id, const std::string& target) {
    auto reply = message(std::move(key));
    auto args = nbt::Tag::list(nbt::TagType::compound);
    if (id) args.push(message("effect.minecraft." + std::string(effects::names()[*id])));
    auto who = nbt::Tag::compound();
    who.set("text", nbt::Tag::string(target));
    args.push(std::move(who));
    reply.set("with", std::move(args));
    return reply;
}

// Include effects already queued for this player when two commands share a tick.
// Only the rule tick mutates the persistent state.
bool preview(gameplay::LivingState& state, const PlayerEffect& e) {
    if (!e.duration) return living::clear(state, e.id);
    return living::give(state, e.id, {e.amplifier, e.duration, e.ambient, !e.hidden, !e.hidden});
}
} // namespace

void Sessions::component_command(Player& sender, std::string_view text, net::Outbox& out) {
    if (!config_.allow_local_commands || !avatars() || config_.chunk_projection != ChunkProjection::current) return;
    using namespace command_feedback;
    const bool modern = bundle_.protocol == 772;
    const auto fail = [&](const CommandError& error) {
        const auto response = diagnostic(text, error, modern);
        out.send(sender.id, wire_.system_chat(response.message));
        if (response.context) out.send(sender.id, wire_.system_chat(*response.context));
    };
    const auto start = text.find(' ');
    if (start == text.npos) return fail({translated("command.unknown.command"), text.size()});
    const auto end = text.find(' ', start + 1);
    if (start + 1 == text.size() || end == start + 1)
        return fail({translated("command.unknown.argument"), start + 1});
    if (end == text.npos) return fail({translated("command.unknown.command"), text.size()});
    if (end + 1 == text.size()) return fail({translated("command.unknown.argument"), end});
    const auto payload = text.substr(end + 1);
    const auto name = text.substr(start + 1, end - start - 1);
    const bool message = text.substr(0, start) == "tellraw";
    net::Bytes packet;
    if (message) {
        auto component = command_component(payload, end + 1, modern);
        if (!component) return fail(component.error());
        packet = wire_.system_chat(*component);
    } else {
        auto title = title_update(wire_, payload, end + 1);
        if (!title) return fail(title.error());
        packet = std::move(*title);
    }

    // Resolve once, after validating the entire payload. Shared frames keep
    // a multi-recipient title from being compressed once per connection.
    const Player* single{};
    std::vector<PlayerKey> audience;
    const auto player = [&](PlayerKey key) -> const Player& {
        return players_.at(online_.at({key.hi, key.lo}));
    };
    if (name.starts_with('@')) {
        audience = server::select_command_audience(name, sender.key(), command_roster(name), selector_scores(name));
        if (audience.size() == 1) single = &player(audience.front());
    } else single = command_target(sender, name);
    if (single) {
        if (!message || single->chat_visibility != 2) out.send(single->id, packet);
    } else {
        if (audience.empty()) return fail({translated("argument.entity.notfound.player")});
        const auto frame = out.share(packet);
        for (const auto key : audience) {
            const auto& receiver = player(key);
            if (!message || receiver.chat_visibility != 2) out.send(receiver.id, frame);
        }
    }
    if (message) return;

    const auto verb = payload.substr(0, payload.find(' '));
    std::string key = "commands.title.";
    if (verb == "clear") key += "cleared";
    else if (verb == "reset" || verb == "times") key += verb;
    else key.append("show.").append(verb);
    key += single ? ".single" : ".multiple";
    auto reply = nbt::Tag::compound();
    if (single) {
        auto with = nbt::Tag::list(nbt::TagType::compound);
        with.push(display_name(*single, modern));
        reply.set("with", std::move(with));
    } else {
        const auto count = static_cast<std::int32_t>(audience.size());
        if (modern) {
            auto with = nbt::Tag::list(nbt::TagType::int_);
            with.push(nbt::Tag::int_(count));
            reply.set("with", std::move(with));
        } else reply.set("with", nbt::Tag::int_array({count}));
    }
    reply.set("translate", nbt::Tag::string(std::move(key)));
    out.send(sender.id, wire_.system_chat(reply));
}

bool Sessions::extra_command(Player& p, const Words& args, net::Outbox& out, const runtime::Engine& engine) {
    if (!config_.allow_local_commands || args.empty()) return false;
    const auto action = args.front();
    const auto target = [&](std::string_view name) -> Player* {
        if (name == "@s" || name == "@p") return &p;
        for (auto& [_, other] : players_)
            if (other.profile.name == name) return &other;
        return nullptr;
    };
    const auto count = args.size();
    constexpr auto level = DimensionId::overworld;
    if (action == "setblock" || action == "fill")
        return server::enqueue_placement(args, block_of(p.position), bundle_, commands_);
    if (action == "summon") {
        if (count < 2) return false;
        if (args[1] == "item" || args[1] == "minecraft:item") {
            if (!avatars()) return false;
            auto item = item_summon(bundle_, tables_, std::span(args).subspan(2));
            if (!item || !engine.block(level, block_of(item->position))) return false;
            return commands_.admit(std::move(*item), level).has_value();
        }
        if (const auto species = summon_species(args[1])) {
            if (!avatars()) return false;
            const bool current = config_.chunk_projection == ChunkProjection::current &&
                                 bundle_.rules->id == portal_rules;
            const auto reject = [&](std::string key) {
                if (!current || *species != AnimalSpecies::cow) return false;
                out.send(p.id, wire_.system_chat(command_feedback::red_line(command_feedback::translated(std::move(key)))));
                return true;
            };
            auto animal = animal_summon(bundle_, *species, std::span(args).subspan(2));
            if (!animal) {
                if (!current || *species != AnimalSpecies::cow) return false;
                Vec3 pos{};
                if (count >= 6 && summon_arguments::coordinate(args[2], pos.x, true) &&
                    summon_arguments::coordinate(args[3], pos.y, false) &&
                    summon_arguments::coordinate(args[4], pos.z, true) && !within_border(pos))
                    return reject("commands.summon.invalidPosition");

                reject("command.unknown.argument");
                // Only a complete, supported compound determines a valid
                // error cursor. An inner attribute can also end with '}'.
                if (count > 6) {
                    const auto close = std::ranges::find_if(args.begin() + 5, args.end() - 1,
                                                           [](auto word) { return word.ends_with('}'); });
                    const auto tail = static_cast<std::size_t>(close - args.begin()) + 1;
                    if (tail < count && animal_summon(bundle_, *species, std::span(args).subspan(2, tail - 2))) {
                        std::string input;
                        std::size_t cursor{};
                        for (std::size_t i = 0; i < count; ++i) {
                            if (i) input += ' ';
                            if (i == tail) cursor = input.size();
                            input += args[i];
                        }
                        out.send(p.id, wire_.system_chat(command_feedback::context(input, cursor, bundle_.protocol == 772, "")));
                    }
                }
                return true;
            }
            if ((animal->controlled_cow || animal->mobile_cow || animal->controlled_livestock) &&
                (!current || !supports_extension({0, *animal, level}, bundle_.rules->id))) return false;
            if (!engine.block(level, block_of(animal->position))) return reject("commands.summon.failed");
            const auto admission = commands_.admit(*animal, level);
            if (!admission) return reject("commands.summon.failed");
            if (animal->mobile_cow) actions_.emplace(*admission, Action{.id = p.id, .mobile_summon = true});
            return true;
        }
        if (count < 5) return false;
        std::string text(action);
        for (std::size_t i = 1; i < count; ++i) {
            text += ' ';
            text += args[i];
        }
        auto summon = evidence::parse_summon(text);
        if (!summon || !within_border(summon->position) || std::abs(summon->position.y) > 4096) return false;
        admit(std::move(*summon), {p.id});
        return true;
    }
    if (action == "xp" || action == "experience") {
        if ((count != 4 && count != 5) || (args[1] != "add" && args[1] != "set")) return false;
        const bool set = args[1] == "set";
        std::int32_t amount;
        if (!integer(args[3], amount) || (set && amount < 0)) return false;
        if (count == 5 && args[4] != "levels" && args[4] != "points") return false;
        const bool levels = count == 5 && args[4] == "levels";
        const auto change = [&](const Player& chosen) {
            admit(ChangeExperience{chosen.key(), amount, levels, set}, {.id = chosen.id, .experience_command = true});
        };
        if (!avatars() || config_.chunk_projection != ChunkProjection::current) {
            auto* chosen = target(args[2]);
            if (!chosen) return false;
            change(*chosen);
            return true;
        }

        const auto selected = server::select_command_audience(args[2], p.key(), command_roster(args[2]),
                                                               selector_scores(args[2]));
        // Reserve room for the entire audience before changing anyone. The
        // points limit still depends on each player's level at execution.
        if (selected.empty() || !commands_.can_admit(selected.size())) return false;
        for (auto key : selected) change(players_.at(online_.at({key.hi, key.lo})));
        return true;
    }
    if (action == "kill" && count == 2 && args[1] == "@e[type=item]") {
        for (const auto& world : engine.dump().levels)
            if (world.dimension == level)
                for (const auto& entity : world.entities)
                    if (entity.kind == gameplay::EntityKind::item) admit(RemoveEntity{entity.id}, {p.id});
        return true;
    }
    if (!avatars()) return false;
    auto& sender = AvatarView::of(clients_.at(p.id).avatar);
    if (action == "kill" && count <= 2) {
        auto* chosen = count == 1 ? &p : target(args[1]);
        if (!chosen) return false;
        admit(PlayerHurt{chosen->key(), std::numeric_limits<float>::max(),
                         static_cast<std::uint8_t>(gameplay::Harm::kill)}, {chosen->id});
        sender.kill_feedback.push_back(wire_.system_chat(message("commands.kill.success.single", {chosen->profile.name})));
        return true;
    }
    if (action != "effect" || count < 2) return false;
    const bool give = args[1] == "give";
    if (give ? count < 4 || count > 7 : args[1] != "clear" || count > 4) return false;
    const auto fail = [&](const nbt::Tag& error, std::size_t cursor) {
        out.send(p.id, wire_.system_chat(error));
        // For syntax errors the client also sees the last ten characters
        // before the cursor and the rejected suffix.
        if (cursor) {
            std::string input;
            for (auto token : args) {
                if (!input.empty()) input += ' ';
                input += token;
            }
            auto start = cursor;
            for (int i = 0; i < 10 && start; ++i) {
                --start;
                while (start && (static_cast<unsigned char>(input[start]) & 0xc0) == 0x80) --start;
            }
            auto hint = nbt::Tag::compound();
            hint.set("text", nbt::Tag::string((start ? "..." : "") + input.substr(start)));
            auto extra = nbt::Tag::list(nbt::TagType::compound);
            extra.push(message("command.context.here"));
            hint.set("extra", std::move(extra));
            out.send(p.id, wire_.system_chat(hint));
        }
        return false;
    };
    const auto cursor = [&](std::size_t index) {
        std::size_t n = 0;
        for (std::size_t i = 0; i < index; ++i) n += args[i].size() + 1;
        return n;
    };
    std::optional<std::uint8_t> which;
    if (count >= 4) {
        which = effects::id(args[3]);
        if (!which) {
            auto name = std::string(args[3]);
            if (!name.contains(':')) name.insert(0, "minecraft:");
            return fail(message("argument.resource.not_found", {name, "minecraft:mob_effect"}), cursor(4) - 1);
        }
    }
    const auto bounded = [&](std::size_t i, std::int32_t low, std::int32_t high, std::int32_t& value) {
        if (!integer(args[i], value)) return false;
        if (value < low || value > high) {
            const auto key = value < low ? "argument.integer.low" : "argument.integer.big";
            return fail(message(key, {std::to_string(value < low ? low : high), std::to_string(value)}), cursor(i));
        }
        return true;
    };
    std::int32_t duration = 0, amplifier = 0;
    if (give) {
        const auto instant = effects::instant(*which);
        duration = instant ? 1 : 600;
        if (count >= 5) {
            if (args[4] == "infinite") duration = effects::infinite;
            else if (!bounded(4, 1, 1000000, duration)) return false;
            else if (!instant) duration *= 20;
        }
        if (count >= 6 && !bounded(5, 0, 255, amplifier)) return false;
        if (count == 7 && args[6] != "true" && args[6] != "false") return false;
    }
    const auto selector = count >= 3 ? args[2] : "@s";
    std::vector<Player*> chosen;
    if (selector == "@a" || selector == "@e") {
        for (auto& [_, other] : players_) chosen.push_back(&other);
    } else if (auto* single = target(selector)) chosen.push_back(single);
    if (chosen.empty()) return fail(message("argument.entity.notfound.entity"), 0);
    bool changed = false;
    for (auto* to : chosen) {
        auto inv = engine.player(to->key());
        if (!inv || !inv->avatar || inv->avatar->living.dead) continue;
        auto& state = inv->avatar->living;
        auto& pending = AvatarView::of(clients_.at(to->id).avatar).effect_commands;
        for (const auto& prior : pending) preview(state, prior);
        const auto submit = [&](std::uint8_t id) {
            const PlayerEffect effect{to->key(), id, amplifier, duration, count == 7 && args[6] == "true"};
            changed |= preview(state, effect);
            pending.push_back(effect);
            admit(effect, {to->id});
        };
        if (which) submit(*which);
        else while (!state.effects.empty()) submit(state.effects.back().id);
    }
    const std::string operation = give ? "give" : which ? "clear.specific" : "clear.everything";
    const bool many = chosen.size() > 1;
    const auto subject = many ? std::to_string(chosen.size()) : chosen.front()->profile.name;
    const auto feedback = changed
        ? effect_reply(std::format("commands.effect.{}.success.{}", operation, many ? "multiple" : "single"), which, subject)
        : message(std::format("commands.effect.{}.failed", operation));
    sender.effect_feedback.push_back(wire_.system_chat(feedback));
    return true;
}

} // namespace circuit::view
