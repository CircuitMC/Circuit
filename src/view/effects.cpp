// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "effect_options.hpp"
#include "operation_feedback.hpp"
#include "player_label.hpp"
#include "program_effect.hpp"
#include <circuit/runtime/block_program.hpp>
#include "command_point.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "../server/command_target.hpp"
#include "../server/particle_options.hpp"
#include "../server/snbt.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <vector>

namespace circuit::view {
namespace {
using namespace command_feedback;
using contracts::Vec3;
using Fields = std::span<const std::string_view>;

std::optional<std::string> canonical(std::string_view key) {
    if (!protocol::valid_identifier(key)) return {};
    if (key.starts_with(':')) key.remove_prefix(1);
    if (key.contains(':')) return std::string(key);
    return "minecraft:" + std::string(key);
}

template<class T>
bool decimal(std::string_view text, T& value) {
    if (text.empty() || text.find_first_not_of("-.0123456789") != text.npos) return false;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() && std::isfinite(value);
}

// The particle with its options, and the offset behind it. The options may
// contain spaces, so the words of the command do not show where they end.
std::expected<std::size_t, CommandError> read_particle(CommandEffect& e, std::string_view text, std::size_t at, std::int32_t protocol,
                                                       const protocol::ComponentContext& components) {
    namespace options = server::particle_options;
    const auto refuse = [](std::string key, std::optional<std::size_t> cursor, Tag with = {}) {
        return std::unexpected(CommandError{translated(std::move(key), std::move(with)), cursor});
    };
    auto end = std::min(text.size(), text.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._:/-", at));
    const auto name = text.substr(at, end - at);
    const auto id = canonical(name);
    if (!id && !name.empty()) return refuse("argument.id.invalid", at);
    e.name = id.value_or("minecraft:");
    const auto plain = server::effect_data::particle(protocol, e.name);
    const auto known = options::type(protocol, e.name);
    if (!plain && !known) return refuse("particle.notFound", end, strings({e.name}));
    auto given = Tag::compound();
    if (end < text.size() && text[end] == '{') {
        auto value = server::snbt::read(text, end, protocol >= 770);
        if (!value) return std::unexpected(command_failure(value.error(), protocol >= 770));
        given = std::move(value->tag);
        end = value->end;
    }
    if (known) {
        auto bytes = options::encode(protocol, e.name, given, components);
        if (!bytes) return refuse("particle.invalidOptions", {}, strings({bytes.error()}));
        e.options = std::move(*bytes);
    }
    if (end < text.size() && text[end] != ' ') return refuse("command.expected.separator", end);
    return end;
}
} // namespace

bool known_particle(std::int32_t protocol, std::string_view name) {
    return server::effect_data::particle(protocol, name) || server::particle_options::type(protocol, name);
}

std::optional<CommandError> parse_effect(CommandEffect& e, std::string_view text, Fields args, std::int32_t protocol,
                                         float yaw, float pitch, std::optional<Vec3> local_origin,
                                         const protocol::ComponentContext& components) {
    using Kind = CommandEffect::Kind;
    std::vector<std::string_view> joined;
    if (args[0] == "particle" && args.size() > 1) {
        e.kind = Kind::particle;
        const auto at = static_cast<std::size_t>(args[1].data() - text.data());
        const auto end = read_particle(e, text, at, protocol, components);
        if (!end) return end.error();
        joined = {args[0], text.substr(at, *end - at)};
        for (const auto arg : args.subspan(2))
            if (arg.data() >= text.data() + *end) joined.push_back(arg);
        args = joined;
    }
    e.kind = args[0] == "playsound" ? Kind::play : args[0] == "stopsound" ? Kind::stop : Kind::particle;
    const auto count = args.size();
    const auto at = [&](std::size_t index) -> std::size_t {
        return index >= count ? text.size() : args[index].data() - text.data();
    };
    const auto syntax = [&](std::size_t i) {
        return CommandError{translated(i >= count ? "command.unknown.command" : "command.unknown.argument"), at(i)};
    };
    if (count < 2) return syntax(1);
    if (e.kind != CommandEffect::Kind::particle && count >= 3) {
        const auto names = server::effect_data::sources(protocol);
        const auto it = std::ranges::find(names, args[2]);
        if (it != names.end()) e.source = static_cast<std::uint8_t>(it - names.begin());
        else if (e.kind != CommandEffect::Kind::stop || args[2] != "*") return syntax(2);
    }
    if (e.kind == CommandEffect::Kind::stop) {
        e.target = args[1];
        if (count == 3 && !e.source) return syntax(3);
        if (count >= 4) {
            const auto sound = canonical(args[3]);
            if (!sound) return syntax(3);
            e.name = *sound;
        }
        if (count > 4) return syntax(4);
        return {};
    }
    const bool play = e.kind == CommandEffect::Kind::play;
    if (play) {
        const auto name = args[1];
        const auto id = canonical(name);
        if (!id) {
            const auto bad = name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._:/-");
            if (bad != name.npos) return CommandError{translated("command.expected.separator"), at(1) + bad};
            return CommandError{translated("argument.id.invalid"), at(1)};
        }
        e.name = *id;
        if (!e.source) e.source = 0;
        e.target = count >= 4 ? args[3] : "@s";
    } else {
        e.target = "@a";
    }
    const auto pos = play ? 4u : 2u;
    if (count <= pos) return {};
    const auto origin = e.position;
    const auto location_error = [&](std::size_t start) {
        for (auto i = start + 1; i < std::min(count, start + 3); ++i)
            if (args[i].starts_with('^') != args[start].starts_with('^'))
                return CommandError{translated("argument.pos.mixed"), at(i)};
        // Each coordinate is read before the next one is missed.
        for (auto i = start; i < std::min(count, start + 3); ++i)
            if (args[i].empty() || std::string_view("0123456789-.~^").find(args[i].front()) == std::string_view::npos)
                return CommandError{translated("parsing.double.expected"), at(i)};
        return CommandError{translated("argument.pos3d.incomplete"), at(start)};
    };
    const auto base = [&](std::size_t index) {
        return index < count && args[index].starts_with('^') ? local_origin.value_or(origin) : origin;
    };
    const auto point = command_point(args.subspan(pos), base(pos), yaw, pitch);
    if (!point) return location_error(pos);
    e.position = *point;
    if (count == pos + 3) return {};
    const auto value = [&](std::size_t i, float& output, float high = std::numeric_limits<float>::max())
            -> std::optional<CommandError> {
        if (count <= i) return syntax(i);
        if (!decimal(args[i], output)) return CommandError{translated("parsing.float.invalid", strings({args[i]})), at(i)};
        if (output >= 0 && output <= high) return {};
        auto arguments = Tag::list(TagType::float_);
        arguments.push(Tag::float_(output < 0 ? 0 : high));
        arguments.push(Tag::float_(output));
        return CommandError{translated(output < 0 ? "argument.float.low" : "argument.float.big",
                                       std::move(arguments)), at(i)};
    };
    if (play) {
        if (auto error = value(7, e.volume)) return error;
        if (count >= 9) {
            if (auto error = value(8, e.pitch, 2)) return error;
        }
        if (count >= 10) {
            if (auto error = value(9, e.minimum, 1)) return error;
        }
        if (count > 10) return syntax(10);
    } else {
        // Relative delta coordinates still resolve against the command
        // source, even when the destination differs from that source.
        const auto delta = command_point(args.subspan(5), base(5), yaw, pitch, false);
        if (!delta || !server::effect_data::delta_valid(*delta)) return location_error(5);
        e.delta = *delta;
        if (auto error = value(8, e.speed)) return error;
        if (count <= 9) return syntax(9);
        if (!decimal(args[9], e.count))
            return CommandError{translated("parsing.int.invalid", strings({args[9]})), at(9)};
        if (e.count < 0) {
            auto values = Tag::int_array({0, e.count});
            if (protocol == 772) {
                values = Tag::list(TagType::int_);
                values.push(Tag::int_(0));
                values.push(Tag::int_(e.count));
            }
            auto reason = translated("argument.integer.low");
            reason.set("with", std::move(values));
            return CommandError{std::move(reason), at(9)};
        }
        if (count >= 11) {
            e.force = args[10] == "force";
            if (!e.force && args[10] != "normal") return syntax(10);
        }
        if (count >= 12) e.target = args[11];
        if (count > 12) return syntax(12);
    }
    return {};
}

namespace {
Tag feedback(std::string key, Tag values) {
    auto result = Tag::compound();
    if (!values.items().empty()) result.set("with", std::move(values));
    result.set("translate", Tag::string(std::move(key)));
    return result;
}

bool sees_particle(const CommandEffect& effect, Vec3 location) {
    const auto pos = effect.position;
    const double radius = effect.force ? 512 : 32;
    const double x = pos.x - (std::floor(location.x) + 0.5);
    const double y = pos.y - (std::floor(location.y) + 0.5);
    const double z = pos.z - (std::floor(location.z) + 0.5);
    return x * x + y * y + z * z < radius * radius;
}

struct Sound {
    Vec3 at;
    float volume;
};

std::optional<Sound> heard(const CommandEffect& effect, Vec3 location) {
    const auto pos = effect.position;
    const double radius = std::max(1.0f, effect.volume) * 16.0;
    const double x = pos.x - location.x, y = pos.y - location.y, z = pos.z - location.z;
    const double distance = std::hypot(x, y, z);
    auto at = pos;
    auto volume = effect.volume;
    if (distance > radius) {
        if (!effect.minimum) return {};
        volume = effect.minimum;
        at = {location.x + 2 * (x / distance), location.y + 2 * (y / distance), location.z + 2 * (z / distance)};
    }
    return Sound{at, volume};
}

Tag play_reply(const CommandEffect& effect, std::int32_t protocol, std::size_t selected, std::size_t delivered, Tag listener) {
    // 769 reports the full selection even when some targets are out of
    // range. 772 names the only listener if just one received a sound.
    const auto reported = protocol == 769 ? selected : delivered;
    auto args_out = Tag::list(TagType::compound);
    auto name = Tag::compound();
    name.set("", Tag::string(effect.name));
    args_out.push(std::move(name));
    if (reported == 1) {
        args_out.push(std::move(listener));
        return feedback("commands.playsound.success.single", std::move(args_out));
    }
    auto count = Tag::compound();
    count.set("", Tag::int_(static_cast<std::int32_t>(reported)));
    args_out.push(std::move(count));
    return feedback("commands.playsound.success.multiple", std::move(args_out));
}

Tag stop_reply(const CommandEffect& effect, std::int32_t protocol) {
    std::string suffix = effect.source ? "source." : "sourceless.";
    auto values = Tag::list(TagType::string);
    if (!effect.name.empty()) values.push(Tag::string(effect.name));
    if (effect.source)
        values.push(Tag::string(std::string(server::effect_data::sources(protocol)[*effect.source])));
    return feedback("commands.stopsound.success." + suffix + (effect.name.empty() ? "any" : "sound"), std::move(values));
}
} // namespace

std::optional<Tag> stage_effect(const CommandEffect& effect, const server::Wire& wire,
                                std::span<const server::CommandPlayer* const> players, runtime::BlockEffects& effects,
                                std::int32_t& reached) {
    runtime::BlockMessage message;
    if (effect.kind == CommandEffect::Kind::play) {
        const server::CommandPlayer* last{};
        std::size_t delivered{};
        for (const auto* player : players) {
            if (!player->positioned) return {};
            const auto sound = heard(effect, player->position);
            if (!sound) continue;
            last = player;
            ++delivered;
            if (sound->at == effect.position && sound->volume == effect.volume) {
                message.audience.push_back(player->key);
                continue;
            }
            runtime::BlockMessage distant{.audience = {player->key}};
            distant.packet = wire.play_named_sound(effect.name, *effect.source, sound->at, sound->volume,
                                                    effect.pitch, effect.seed);
            if (!effects.send(std::move(distant))) return {};
        }
        if (!last) return Tag{};
        reached = static_cast<std::int32_t>(delivered);
        if (!message.audience.empty()) {
            message.packet = wire.play_named_sound(effect.name, *effect.source, effect.position, effect.volume,
                                                    effect.pitch, effect.seed);
            if (!effects.send(std::move(message))) return {};
        }
        return play_reply(effect, wire.protocol(), players.size(), delivered,
                          player_label(effect.scores, {last->key.hi, last->key.lo}, std::string(last->name), wire.protocol() == 772));
    }
    if (effect.kind == CommandEffect::Kind::particle) {
        for (const auto* player : players) {
            if (player->dimension != effect.level) continue;
            if (!player->positioned) return {};
            if (sees_particle(effect, player->position)) message.audience.push_back(player->key);
        }
        if (message.audience.empty()) return Tag{};
        reached = static_cast<std::int32_t>(message.audience.size());
        message.packet = wire.simple_particle(effect.name, effect.position, effect.delta, effect.speed,
                                               effect.count, effect.force, effect.options);
        if (!effects.send(std::move(message))) return {};
        return feedback("commands.particle.success", strings({effect.name}));
    }
    for (const auto* player : players) message.audience.push_back(player->key);
    reached = static_cast<std::int32_t>(message.audience.size());
    message.packet = wire.stop_sound(effect.source, effect.name);
    if (!effects.send(std::move(message))) return {};
    return stop_reply(effect, wire.protocol());
}

void Sessions::effect_command(Player& sender, std::string_view text, Fields args, float yaw, float pitch, net::Outbox& out) {
    using namespace command_feedback;
    if (permission(sender) < 2 || !current_roster(sender) || illegal_chat_text(text)) return;
    const auto fail = [&](CommandError error) {
        const auto message = diagnostic(text, error, bundle_.protocol == 772);
        out.send(sender.id, wire_.system_chat(message.message));
        if (message.context) out.send(sender.id, wire_.system_chat(*message.context));
    };
    CommandEffect effect{};
    using Kind = CommandEffect::Kind;
    effect.position = sender.position;
    if (const auto error = parse_effect(effect, text, args, bundle_.protocol, yaw, pitch, {}, wire_.component_context())) return fail(*error);
    const auto selected = this->audience(sender, effect.target);
    const auto target = [&](const contracts::PlayerKey& key) -> const Player& {
        return players_.at(online_.at({key.hi, key.lo}));
    };
    if (selected.empty() || !std::ranges::all_of(selected, [&](auto key) { return current_roster(target(key)); }))
        return fail({translated("argument.entity.notfound.player")});

    const auto reply = [&](std::string key, Tag values) {
        out.send(sender.id, wire_.system_chat(feedback(std::move(key), std::move(values))));
    };
    if (effect.kind == Kind::stop) {
        const auto packet = out.share(wire_.stop_sound(effect.source, effect.name));
        for (auto key : selected) out.send(target(key).id, packet);
        return out.send(sender.id, wire_.system_chat(stop_reply(effect, bundle_.protocol)));
    }

    const auto pos = effect.position;
    if (effect.kind == Kind::particle) {
        bool sent = false;
        const auto frame = out.share(wire_.simple_particle(effect.name, pos, effect.delta, effect.speed,
                                                           effect.count, effect.force, effect.options));
        for (auto key : selected) {
            const auto& observer = target(key);
            if (sender.dimension != observer.dimension || !sees_particle(effect, observer.position)) continue;
            out.send(observer.id, frame);
            sent = true;
        }
        if (!sent) return fail({translated("commands.particle.failed")});
        return reply("commands.particle.success", strings({effect.name}));
    }

    // The packet seed belongs to this presentation, shared by all listeners.
    // It does not consume simulation randomness or enter a world journal.
    std::size_t delivered = 0;
    const Player* last_listener{};
    const auto seed = static_cast<std::int64_t>(server::scatter(sound_seed_.count()));
    for (auto key : selected) {
        const auto& listener = target(key);
        const auto sound = heard(effect, listener.position);
        if (!sound) continue;
        out.send(listener.id, wire_.play_named_sound(effect.name, *effect.source, sound->at, sound->volume, effect.pitch, seed));
        last_listener = &listener;
        ++delivered;
    }
    if (!delivered) return fail({translated("commands.playsound.failed")});
    sound_seed_ += 1;

    out.send(sender.id, wire_.system_chat(play_reply(effect, bundle_.protocol, selected.size(), delivered,
                                                     display_name(*last_listener, bundle_.protocol == 772))));
}

} // namespace circuit::view
