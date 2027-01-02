// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include "attribute_query.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "../server/command_target.hpp"
#include "../server/entity_target.hpp"
#include "../server/functions.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace circuit::view {
namespace {
using namespace command_feedback;
namespace attr = gameplay::attributes;
std::string canonical(std::string_view key) {
    if (key.starts_with(':')) key.remove_prefix(1);
    return (key.contains(':') ? "" : "minecraft:") + std::string(key);
}

} // namespace

std::expected<AttributeQuery, CommandError> parse_attribute(std::string_view text, std::span<const std::string_view> args, std::int32_t protocol,
                                                             bool creatures) {
    const auto at = [&](std::size_t i) -> std::size_t {
        return i < args.size() ? args[i].data() - text.data() : text.size();
    };
    const auto unexpected = [&](std::size_t i) {
        return std::unexpected(CommandError{
            translated(i < args.size() ? "command.unknown.argument" : "command.unknown.command"), at(i)});
    };
    const auto invalid = [&](std::size_t i) {
        const auto bad = args[i].find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._:/-");
        if (bad != text.npos)
            return std::unexpected(CommandError{translated("command.expected.separator"), at(i) + bad});
        return std::unexpected(CommandError{translated("argument.id.invalid"), at(i)});
    };
    if (args.size() < 2) return unexpected(1);
    const auto* tables = creatures ? protocol::ContentTables::for_protocol(protocol) : nullptr;
    if (args[1].starts_with('@') && !server::valid_player_selector(args[1], false) &&
        !(tables && server::validate_entity_target(args[1], *tables, false, true, true))) {
        if (server::valid_player_selector(args[1], true))
            return std::unexpected(CommandError{translated("argument.entity.toomany"), 0});
        if (const auto error = server::player_selector_error(args[1]))
            return std::unexpected(CommandError{translated(std::string(error->reason)), at(1) + error->offset});
        return unexpected(1);
    }
    if (args.size() < 3) return unexpected(2);
    if (!protocol::valid_identifier(args[2])) return invalid(2);
    const auto key = canonical(args[2]);
    const auto attribute = contracts::attribute_key(key);
    if (!attribute || !contracts::attribute_exists(*attribute, protocol))
        return std::unexpected(CommandError{translated("argument.resource.not_found", strings({key, "minecraft:attribute"})),
                                            at(2) + args[2].size()});
    if (args.size() < 4) return unexpected(3);
    AttributeQuery request{args[1], *attribute};
    std::size_t i = 4;
    if (args[3] == "base") {
        if (i >= args.size() || args[i] != "get") return unexpected(i);
        request.base = true;
        ++i;
    } else if (args[3] == "modifier") {
        for (auto literal : {"value", "get"}) {
            if (i >= args.size() || args[i] != literal) return unexpected(i);
            ++i;
        }
        if (i >= args.size()) return unexpected(i);
        if (!protocol::valid_identifier(args[i])) return invalid(i);
        request.modifier = canonical(args[i++]);
    } else if (args[3] != "get") return unexpected(3);
    if (i == args.size()) return request;

    // The optional scale controls the integer command result, not the
    // chat component.
    const auto token = args[i];
    const auto number = token.substr(0, token.find_first_not_of("0123456789.-"));
    if (number.empty()) return std::unexpected(CommandError{translated("parsing.double.expected"), at(i)});
    double scale{};
    const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), scale, std::chars_format::fixed);
    if (error != std::errc{} || end != number.data() + number.size() || !std::isfinite(scale))
        return std::unexpected(CommandError{translated("parsing.double.invalid", strings({number})), at(i)});
    if (number != token)
        return std::unexpected(CommandError{translated("command.expected.separator"), at(i) + number.size()});
    if (++i != args.size()) return unexpected(i);
    request.scale = scale;
    return request;
}

namespace {
Tag wrapped(Tag value) {
    auto entry = Tag::compound();
    entry.set("", std::move(value));
    return entry;
}

bool matches(std::string_view name, std::string_view prefix) {
    for (;;) {
        if (name.starts_with(prefix)) return true;
        const auto next = name.find_first_of("_./");
        if (next == name.npos) return false;
        name.remove_prefix(next + 1);
    }
}
} // namespace

std::optional<gameplay::PlayerInventory> Sessions::command_inventory(const Player& player,
                                                                      const runtime::Engine& engine, bool reading) const {
    const auto& client = clients_.at(player.id);
    // A frozen world still gives players their turns. Questions read the
    // last committed one. Writes wait for the tick that they belong to.
    const bool open = prefix_ && published_ == engine.time() && !prefix_->pending;
    if ((prefix_ && !(reading && open)) || client.transfer || client.awaiting_resume || !client.avatar || (client.avatar->pending_death && !reading) ||
        client.avatar->respawning || !commands_.all_pending([&](auto, const contracts::CommandBody& body, auto) {
            // Gear, the held stack and active effects can change before the
            // next publication. A different player's motion cannot change them.
            return contracts::visit([&](const auto& action) {
                using T = std::decay_t<decltype(action)>;
                if constexpr (std::same_as<T, contracts::PlayerMove> || std::same_as<T, contracts::PlayerSneak> ||
                              std::same_as<T, contracts::PlayerShield>)
                    return true;
                if constexpr (std::same_as<T, contracts::PlayerFrozenTick>) return reading;
                // Learned recipes change no stack, and no command writes them back (rel-1.21.8).
                if constexpr (std::same_as<T, contracts::KnowRecipes>) return true;
                if constexpr (std::same_as<T, contracts::PlayerAttack>)
                    if (action.target == player.key()) return false;
                if constexpr (requires { action.player; }) return action.player != player.key();
                return true;
            }, body);
        })) return {};
    auto inventory = open ? inventory_at(engine, player.key()) : engine.player(player.key());
    if (!inventory || !inventory->avatar) return {};
    const auto& avatar = *inventory->avatar;
    // The dead answer questions until they return (survival/drinking).
    if ((avatar.living.dead && !reading) || avatar.awaiting_credits || player.profile.game_mode != avatar.game_mode ||
        player.held != avatar.held || client.sprinting != avatar.sprinting) return {};
    return inventory;
}

bool Sessions::standing_still(const Player& player, const runtime::Engine& engine) const {
    if (published_ != engine.time()) return false;
    if (!prefix_) return settled_admission_ == commands_.next_admission();
    return !prefix_->pending && commands_.all_pending([&](auto, const contracts::CommandBody& body, auto) {
        const auto* step = contracts::get_if<contracts::PlayerMove>(&body);
        return !step || step->player != player.key();
    });
}

std::optional<gameplay::player::Attributes> Sessions::player_attributes(const Player& player, const runtime::Engine& engine) const {
    const auto inventory = command_inventory(player, engine, true);
    if (!inventory) return {};
    return gameplay::player::attributes(*inventory, config_.data ? config_.data->game.get() : nullptr);
}

void Sessions::attribute_command(Player& sender, std::string_view text, std::span<const std::string_view> args,
                                 const runtime::Engine& engine, net::Outbox& out) {
    if (!current_roster(sender) || illegal_chat_text(text)) return;
    const auto fail = [&](const CommandError& reason) {
        const auto error = diagnostic(text, reason, bundle_.protocol == 772);
        out.send(sender.id, wire_.system_chat(error.message));
        if (error.context) out.send(sender.id, wire_.system_chat(*error.context));
    };
    const auto query = parse_attribute(text, args, bundle_.protocol);
    if (!query) return fail(query.error());
    auto* player = command_target(sender, query->target);
    if (!player || !current_roster(*player)) return fail({translated("argument.entity.notfound.entity")});
    const auto current = player_attributes(*player, engine);
    if (!current) {
        out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text("Player attributes are not yet available", "red")));
        return;
    }

    auto reply = attribute_reply(*query, Tag::string(player->profile.name), player_reading(*query, *current));
    if (!reply) return fail(reply.error());
    out.send(sender.id, wire_.system_chat(*reply));
}

std::optional<double> AttributeQuery::read(const gameplay::AttributeReading& current) const {
    if (modifier.empty()) return base ? current.base : current.value;
    const auto found = std::ranges::find(current.modifiers, modifier, &contracts::AttributeModifier::id);
    return found == current.modifiers.end() ? std::nullopt : std::optional(found->amount);
}

// Toward zero and within the range of an integer.
std::int32_t AttributeQuery::result(double value) const noexcept {
    const auto scaled = value * scale;
    if (std::isnan(scaled)) return 0;
    return static_cast<std::int32_t>(std::clamp(scaled, -2147483648., 2147483647.));
}

namespace {
Tag bare(const Tag& shown) {
    auto name = plain_name(shown);
    return name.type() == TagType::compound ? name : wrapped(std::move(name));
}
} // namespace

CommandError attribute_body_error(const Tag& name) {
    auto fields = Tag::list(TagType::compound);
    fields.push(bare(name));
    return {translated("commands.attribute.failed.entity", std::move(fields))};
}

std::optional<gameplay::AttributeReading> player_reading(const AttributeQuery& query, const gameplay::player::Attributes& values) {
    const auto attribute = attr::by_key(query.attribute);
    if (!attribute) return {};
    const auto& current = values[static_cast<std::size_t>(*attribute)];
    gameplay::AttributeReading out{attr::base(current), attr::value(current), {}};
    for (const auto& m : current.modifiers) out.modifiers.push_back({canonical(m.id), m.amount, m.operation});
    return out;
}

std::expected<Tag, CommandError> attribute_reply(const AttributeQuery& query, const Tag& shown,
                                                  const std::optional<gameplay::AttributeReading>& reading) {
    const auto title = translated("attribute.name." + std::string(contracts::attribute_name(query.attribute)));
    auto fields = Tag::list(TagType::compound);
    auto name = bare(shown);
    if (!reading) {
        fields.push(std::move(name));
        fields.push(title);
        return std::unexpected(CommandError{translated("commands.attribute.failed.no_attribute", std::move(fields))});
    }
    const auto& current = *reading;
    fields.push(title);
    fields.push(std::move(name));
    const auto key = [&](std::string reason, Tag data) {
        auto line = Tag::compound();
        line.set("with", std::move(data));
        line.set("translate", Tag::string(std::move(reason)));
        return line;
    };
    if (query.modifier.empty()) {
        fields.push(wrapped(Tag::double_(*query.read(current))));
        return key(query.base ? "commands.attribute.base_value.get.success" : "commands.attribute.value.get.success",
                   std::move(fields));
    }
    const auto amount = query.read(current);
    auto id = wrapped(Tag::string(query.modifier));
    if (!amount) {
        fields.push(std::move(id));
        return std::unexpected(CommandError{translated("commands.attribute.failed.no_modifier", std::move(fields))});
    }
    auto result = Tag::list(TagType::compound);
    result.push(std::move(id));
    for (const auto& field : fields.items()) result.push(field);
    result.push(wrapped(Tag::double_(*amount)));
    return key("commands.attribute.modifier.value.get.success", std::move(result));
}

bool Sessions::attribute_matches(Player& sender, const server::Wire::Completion& input, const runtime::Engine& engine,
                                 net::Outbox& out) {
    const auto empty = [&] { out.send(sender.id, wire_.suggestions(input.transaction, 0, 0, {})); return true; };
    if (permission(sender) < 2 || !current_roster(sender) || illegal_chat_text(input.text) ||
        std::ranges::any_of(input.text, [](unsigned char c) { return c >= 128; })) return empty();
    std::string_view line = input.text;
    if (line.starts_with('/')) line.remove_prefix(1);
    const auto cursor = line.rfind(' ');
    if (cursor == line.npos) return false;
    const auto words = server::command_words(line.substr(0, cursor));
    if (words.size() != 6 || words[3] != "modifier" || words[4] != "value" || words[5] != "get") return false;
    if (words[1].starts_with('@') && !server::valid_player_selector(words[1], false)) {
        const auto hints = server::player_target_hints(words[1]);
        if (hints.options.empty()) return empty();
        const auto start = static_cast<std::int32_t>(words[1].data() - input.text.data() + hints.start);
        out.send(sender.id, wire_.suggestions(input.transaction, start, static_cast<int>(input.text.size()) - start,
                                            hints.options));
        return true;
    }
    const auto property = attr::by_name(words[2]);
    if (!property) return empty();
    const auto* player = command_target(sender, words[1]);
    if (!player || !current_roster(*player)) return empty();
    const auto current = player_attributes(*player, engine);
    if (!current) return empty();
    const auto token = line.substr(cursor + 1);
    std::string prefix(token);
    for (auto& c : prefix) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    std::vector<std::string> names;
    for (const auto& modifier : (*current)[static_cast<std::size_t>(*property)].modifiers) {
        auto name = canonical(modifier.id);
        const std::string_view id = name;
        const auto colon = id.find(':');
        if (token != id && (prefix.contains(':') ? matches(id, prefix) :
            matches(id.substr(0, colon), prefix) || (id.starts_with("minecraft:") && matches(id.substr(colon + 1), prefix))))
            names.push_back(std::move(name));
    }
    if (names.empty()) return empty();
    std::ranges::sort(names);
    const std::vector<std::string_view> options(names.begin(), names.end());
    // All matched tokens are ASCII, so their byte and UTF-16 lengths agree.
    out.send(sender.id, wire_.suggestions(input.transaction, static_cast<int>(input.text.size() - token.size()),
                                        static_cast<int>(token.size()), options));
    return true;
}
} // namespace circuit::view
