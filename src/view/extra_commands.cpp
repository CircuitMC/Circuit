// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "summon_arguments.hpp"
#include "title.hpp"
#include "../server/dialog.hpp"
#include "../server/server_data.hpp"
#include "command_feedback.hpp"
#include "command_help.hpp"
#include "operation_feedback.hpp"
#include "../server/functions.hpp"
#include "../server/command_target.hpp"
#include "animal_summon.hpp"
#include "item_summon.hpp"
#include "avatar.hpp"
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/fixture_runner.hpp>
#include <circuit/gameplay/experience.hpp>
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

nbt::Tag numbers(std::initializer_list<std::int32_t> values, bool modern) {
    if (!modern) return nbt::Tag::int_array(values);
    auto list = nbt::Tag::list(nbt::TagType::int_);
    for (auto value : values) list.push(nbt::Tag::int_(value));
    return list;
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

bool Sessions::component_command(Player& sender, std::string_view text, net::Outbox& out) {
    if (permission(sender) < 2 || !avatars() || config_.chunk_projection != ChunkProjection::current) return true;
    using namespace command_feedback;
    const bool modern = bundle_.protocol == 772;
    const auto fail = [&](const CommandError& error) {
        const auto response = diagnostic(text, error, modern);
        out.send(sender.id, wire_.system_chat(response.message));
        if (response.context) out.send(sender.id, wire_.system_chat(*response.context));
        return true;
    };
    bool reads_world{};
    const ResolveText defer = [&](const nbt::Tag&) -> std::expected<nbt::Tag, CommandError> {
        reads_world = true;
        return std::unexpected(CommandError{});
    };
    const auto start = text.find(' ');
    if (start == text.npos) return fail({translated("command.unknown.command"), text.size()});
    const auto end = text.find(' ', start + 1);
    if (start + 1 == text.size() || end == start + 1)
        return fail({translated("command.unknown.argument"), start + 1});
    if (end == text.npos) return fail({translated("command.unknown.command"), text.size()});
    if (end + 1 == text.size()) return fail({translated("command.unknown.argument"), end});
    const auto payload = text.substr(end + 1);
    const bool dialog = modern && text.substr(0, start) == "dialog";
    const auto target_end = dialog ? text.find(' ', end + 1) : end;
    const auto name = dialog ? text.substr(end + 1, target_end - end - 1) : text.substr(start + 1, end - start - 1);
    const auto verb = dialog ? text.substr(start + 1, end - start - 1) : payload.substr(0, payload.find(' '));
    const bool message = text.substr(0, start) == "tellraw";
    net::Bytes packet;
    if (dialog) {
        if (verb != "clear" && verb != "show") return fail({translated("command.unknown.argument"), start + 1});
        if (name.empty()) return fail({translated("command.unknown.argument"), end + 1});
        if (verb == "clear") {
            if (target_end != text.npos) return fail({translated("command.unknown.argument"), target_end + 1});
            packet = wire_.clear_dialog();
        } else {
            if (target_end == text.npos || target_end + 1 >= text.size())
                return fail({translated("command.unknown.command"), text.size()});
            const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
            server::dialog::Registry context{registry};
            if (config_.data) context.tags = config_.data->tags;
            const auto show = server::dialog::parse(context, text.substr(target_end + 1));
            if (!show) {
                const auto& error = show.error();
                if (!error.missing.empty())
                    return fail({translated("argument.resource_or_id.no_such_element",
                                            strings({error.missing, "minecraft:dialog"})), text.size()});
                return fail({translated("argument.resource_or_id.failed_to_parse", strings({error.reason})), text.size()});
            }
            packet = std::visit([&](const auto& value) { return wire_.show_dialog(value); }, *show);
        }
    } else if (message) {

        auto component = command_component(payload, end + 1, modern, &defer);
        if (reads_world) return false;
        if (!component) return fail(component.error());
        packet = wire_.system_chat(*component);
    } else {
        auto title = title_update(wire_, payload, end + 1, &defer);
        if (reads_world) return false;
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
        audience = this->audience(sender, name);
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
    if (message) return true;

    if (dialog) audience_reply(sender, "commands.dialog." + std::string(verb), single, audience.size(), out);
    else title_reply(sender, verb, single, audience.size(), out);
    return true;
}

void Sessions::title_reply(const Player& sender, std::string_view verb, const Player* single, std::size_t count, net::Outbox& out) {
    std::string key = "commands.title.";
    if (verb == "clear") key += "cleared";
    else if (verb == "reset" || verb == "times") key += verb;
    else key.append("show.").append(verb);
    audience_reply(sender, std::move(key), single, count, out);
}

// The reply that names one player or counts several.
void Sessions::audience_reply(const Player& sender, std::string key, const Player* single, std::size_t size, net::Outbox& out) {
    const bool modern = bundle_.protocol == 772;
    key += single ? ".single" : ".multiple";
    auto reply = nbt::Tag::compound();
    if (single) {
        auto with = nbt::Tag::list(nbt::TagType::compound);
        with.push(display_name(*single, modern));
        reply.set("with", std::move(with));
    } else {
        const auto count = static_cast<std::int32_t>(size);
        if (modern) {
            auto with = nbt::Tag::list(nbt::TagType::int_);
            with.push(nbt::Tag::int_(count));
            reply.set("with", std::move(with));
        } else reply.set("with", nbt::Tag::int_array({count}));
    }
    reply.set("translate", nbt::Tag::string(std::move(key)));
    out.send(sender.id, wire_.system_chat(reply));
}

bool Sessions::extra_command(Player& p, std::string_view raw, const Words& args, net::Outbox& out,
                             const runtime::Engine& engine) {
    if (permission(p) < 2 || args.empty()) return false;
    const auto action = args.front();
    const auto target = [&](std::string_view name) -> Player* {
        if (name == "@s" || name == "@p") return &p;
        for (auto& [_, other] : players_)
            if (other.profile.name == name) return &other;
        return nullptr;
    };
    const auto count = args.size();
    const auto level = p.dimension;
    if (action == "setblock" || action == "fill")
        return server::enqueue_placement(args, block_of(p.position), bundle_, commands_, level);
    const bool spoken = config_.command_help && operation_commands(*config_.command_help);
    if (action == "summon") {
        if (count < 2) return false;
        const auto unknown = [&] {
            if (!spoken) return false;
            out.send(p.id, wire_.system_chat(command_feedback::red_line(command_feedback::translated("command.unknown.argument"))));
            return true;
        };
        if (args[1] == "item" || args[1] == "minecraft:item") {
            if (!avatars()) return false;
            auto item = item_summon(bundle_, tables_, std::span(args).subspan(2), level);
            if (!item || !engine.block(level, summon_arguments::column(bundle_.shape(level), item->position))) return unknown();
            const auto admission = commands_.admit(std::move(*item), level);
            if (admission && spoken) track_summon(*admission, p.id);
            return admission.has_value();
        }
        if (const auto species = summon_species(args[1])) {
            if (!avatars()) return false;
            const bool current = config_.chunk_projection == ChunkProjection::current &&
                                 bundle_.rules->id == portal_rules;
            const auto reject = [&](std::string key) {
                if (!current || (*species != AnimalSpecies::cow && !spoken)) return false;
                out.send(p.id, wire_.system_chat(command_feedback::red_line(command_feedback::translated(std::move(key)))));
                return true;
            };
            auto animal = animal_summon(bundle_, *species, std::span(args).subspan(2), level, p.position, &wire_);
            if (!animal) {
                if (!current || (*species != AnimalSpecies::cow && !spoken)) return false;
                Vec3 pos{};
                if (count >= 5 && summon_arguments::coordinate(args[2], pos.x, true) &&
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
                    if (tail < count && animal_summon(bundle_, *species, std::span(args).subspan(2, tail - 2), level)) {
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
            const bool walking = animal->natural || animal->mobile_cow || animal->mobile_livestock;
            const bool extended = *species == AnimalSpecies::pig || animal->wool_color || walking ||
                                  animal->controlled_cow || animal->controlled_livestock ||
                                  animal->variant != AnimalVariant::temperate;
            if (extended &&
                (!current || !supports_extension({0, *animal, level}, bundle_.rules->id, bundle_.id))) return false;
            if (!engine.block(level, summon_arguments::column(bundle_.shape(level), animal->position))) return reject("commands.summon.failed");
            const auto admission = commands_.admit(*animal, level);
            if (!admission) return reject("commands.summon.failed");
            if (current) track_summon(*admission, p.id);
            return true;
        }
        if (count < 5) return unknown();
        std::string text(action);
        for (std::size_t i = 1; i < count; ++i) {
            text += ' ';
            text += args[i];
        }
        auto summon = evidence::parse_summon(text);
        if (!summon || !within_border(summon->position) || std::abs(summon->position.y) > 4096) return unknown();
        if (!spoken) {
            admit(std::move(*summon), {p.id});
            return true;
        }
        if (const auto admission = commands_.admit(std::move(*summon), level)) track_summon(*admission, p.id);
        return true;
    }
    const auto audience = [&](std::string_view token) {
        return this->audience(p, token);
    };
    const auto connected = [&](PlayerKey key) -> Player& {
        return players_.at(online_.at({key.hi, key.lo}));
    };
    const bool current = avatars() && config_.chunk_projection == ChunkProjection::current;
    const bool modern = bundle_.protocol == 772;
    const auto error = [&](std::string key, std::optional<std::size_t> cursor = {}) {
        const auto response = command_feedback::diagnostic(raw, {message(std::move(key)), cursor}, modern);
        out.send(p.id, wire_.system_chat(response.message));
        if (response.context) out.send(p.id, wire_.system_chat(*response.context));
        return true;
    };
    if (current && (action == "xp" || action == "experience") && count >= 2 && args[1] == "query") {
        if (count < 4) return error("command.unknown.command", raw.size());
        if (args[3] != "levels" && args[3] != "points")
            return error("command.unknown.argument", args[3].data() - raw.data());
        if (count > 4) return error("command.unknown.argument", args[4].data() - raw.data());
        if (args[2].starts_with('@') && server::valid_player_selector(args[2], true) &&
            !server::valid_player_selector(args[2], false))
            return error("argument.player.toomany", 0);
        // A read never admits a command or predicts the result of an
        // earlier inventory change, death or kill in the same batch.
        const auto unsettled = [&] {
            out.send(p.id, wire_.system_chat(nbt::colored_text("Wait for the current experience update.", "red")));
            return true;
        };
        if (!experience_settled() || !commands_.all_pending([](auto, const CommandBody& body, auto) {
            return !contracts::holds_alternative<PlayerHurt>(body) && !contracts::holds_alternative<PlayerAttack>(body) &&
                   !contracts::holds_alternative<PlayerAttackAnimal>(body);
        })) return unsettled();
        const auto* chosen = command_target(p, args[2]);
        if (!chosen) return error("argument.entity.notfound.player");
        const auto inventory = engine.player(chosen->key());
        if (!inventory || clients_.at(chosen->id).published_level != inventory->xp_level) return unsettled();
        auto values = nbt::Tag::list(nbt::TagType::compound);
        values.push(display_name(*chosen, modern));
        const auto result = args[3] == "levels" ? std::optional{inventory->xp_level}
                                                 : gameplay::experience::points_at_level(*inventory);
        if (!result) return unsettled();
        auto number = nbt::Tag::compound();
        number.set("", nbt::Tag::int_(*result));
        values.push(std::move(number));
        auto reply = nbt::Tag::compound();
        reply.set("with", std::move(values));
        reply.set("translate", nbt::Tag::string("commands.experience.query." + std::string(args[3])));
        out.send(p.id, wire_.system_chat(reply));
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

        const auto selected = audience(args[2]);
        // Reserve room for the entire audience before changing anyone. The
        // points limit still depends on each player's level at execution.
        if (selected.empty()) return error("argument.entity.notfound.player");
        if (!commands_.can_admit(selected.size())) {
            out.send(p.id, wire_.system_chat(nbt::colored_text("Cannot queue all experience changes.", "red")));
            return true;
        }
        auto reply = nbt::Tag::compound();
        const auto single = selected.size() == 1;
        if (single) {
            auto values = nbt::Tag::list(nbt::TagType::compound);
            auto number = nbt::Tag::compound();
            number.set("", nbt::Tag::int_(amount));
            values.push(std::move(number));
            values.push(display_name(connected(selected.front()), modern));
            reply.set("with", std::move(values));
        } else reply.set("with", numbers({amount, static_cast<std::int32_t>(selected.size())}, modern));
        reply.set("translate", nbt::Tag::string(std::format("commands.experience.{}.{}.success.{}",
            set ? "set" : "add", levels ? "levels" : "points", single ? "single" : "multiple")));
        const auto kind = set && !levels ? PlayerNotice::Kind::points : PlayerNotice::Kind::grant;
        const auto first = commands_.next_admission();
        for (auto key : selected) change(connected(key));
        player_notices_.push_back({first, commands_.next_admission() - 1, p.id, wire_.system_chat(reply), kind});
        return true;
    }
    const auto kill_full = [&] {
        out.send(p.id, wire_.system_chat(nbt::colored_text("Cannot queue all kill targets.", "red")));
        return true;
    };
    if (action == "kill" && count == 2 && args[1] == "@e[type=item]") {
        const auto world = engine.dump();
        const auto& entities = world.level(level).entities;
        const auto items = std::ranges::count(entities, gameplay::EntityKind::item, &gameplay::Entity::kind);
        if (current && !commands_.can_admit(static_cast<std::size_t>(items))) return kill_full();
        for (const auto& entity : entities)
            if (entity.kind == gameplay::EntityKind::item) admit(RemoveEntity{entity.id}, {p.id});
        return true;
    }
    if (!avatars()) return false;
    auto& sender = AvatarView::of(clients_.at(p.id).avatar);
    if (action == "kill" && count <= 2) {
        const auto kill = [&](const Player& chosen) {
            admit(PlayerHurt{chosen.key(), std::numeric_limits<float>::max(),
                             static_cast<std::uint8_t>(gameplay::Harm::kill)}, {chosen.id});
        };
        if (!current) {
            auto* chosen = count == 1 ? &p : target(args[1]);
            if (!chosen) return false;
            kill(*chosen);
            sender.kill_feedback.push_back(wire_.system_chat(message("commands.kill.success.single", {chosen->profile.name})));
            return true;
        }
        const auto selected = count == 1 ? std::vector<PlayerKey>{p.key()} : audience(args[1]);
        if (selected.empty()) return error("argument.entity.notfound.entity");
        if (!commands_.can_admit(selected.size())) return kill_full();
        auto reply = nbt::Tag::compound();
        if (selected.size() == 1) {
            auto names = nbt::Tag::list(nbt::TagType::compound);
            names.push(display_name(connected(selected.front()), modern));
            reply.set("with", std::move(names));
            reply.set("translate", nbt::Tag::string("commands.kill.success.single"));
        } else {
            const auto size = static_cast<std::int32_t>(selected.size());
            reply.set("with", numbers({size}, modern));
            reply.set("translate", nbt::Tag::string("commands.kill.success.multiple"));
        }
        const auto first = commands_.next_admission();
        for (auto key : selected) kill(connected(key));
        player_notices_.push_back({first, commands_.next_admission() - 1, p.id, wire_.system_chat(reply), PlayerNotice::Kind::kill});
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
        // Keep the recorded order of these two historical spellings.
        for (auto& [_, other] : players_) chosen.push_back(&other);
    } else if (config_.chunk_projection == ChunkProjection::current) {
        for (auto key : audience(selector)) chosen.push_back(&connected(key));
    } else if (auto* single = target(selector)) chosen.push_back(single);
    if (chosen.empty()) return fail(message("argument.entity.notfound.entity"), 0);

    // "clear" can cost several admissions per player. Preview the commands
    // against a copy first, including effects queued earlier this tick.
    bool changed = false;
    std::vector<std::pair<net::ConnId, PlayerEffect>> changes;
    for (auto* to : chosen) {
        auto inv = engine.player(to->key());
        if (!inv || !inv->avatar || inv->avatar->living.dead) continue;
        auto& state = inv->avatar->living;
        const auto& pending = AvatarView::of(clients_.at(to->id).avatar).effect_commands;
        for (const auto& prior : pending) preview(state, prior);
        const auto cost = which ? 1u : state.effects.size();
        if (!commands_.can_admit(changes.size() + cost)) {
            out.send(p.id, wire_.system_chat(nbt::colored_text("Cannot queue all effect changes.", "red")));
            return true;
        }
        const auto stage = [&](std::uint8_t id) {
            const PlayerEffect effect{to->key(), id, amplifier, duration, count == 7 && args[6] == "true"};
            changed |= preview(state, effect);
            changes.emplace_back(to->id, effect);
        };
        if (which) stage(*which);
        else while (!state.effects.empty()) stage(state.effects.back().id);
    }
    for (const auto& [id, effect] : changes) {
        AvatarView::of(clients_.at(id).avatar).effect_commands.push_back(effect);
        admit(effect, {id});
    }
    const std::string operation = give ? "give" : which ? "clear.specific" : "clear.everything";
    const bool many = chosen.size() > 1;
    const auto subject = many ? std::to_string(chosen.size()) : chosen.front()->profile.name;
    std::vector<server::EntityTarget> named;
    for (const auto* who : chosen) named.push_back({who->dimension, {}, {who->key().hi, who->key().lo}});
    const auto feedback = changed && spoken
        ? command_feedback::statement(server::action_reply::affected(named, give, which, duration),
              [&](const BoundActor& actor) -> std::optional<nbt::Tag> { return display_name(connected({actor.high, actor.low}), modern); }, modern)
        : changed
        ? effect_reply(std::format("commands.effect.{}.success.{}", operation, many ? "multiple" : "single"), which, subject)
        : spoken ? command_feedback::red_line(message(std::format("commands.effect.{}.failed", operation)))
        : message(std::format("commands.effect.{}.failed", operation));
    sender.effect_feedback.push_back(wire_.system_chat(feedback));
    return true;
}

} // namespace circuit::view
