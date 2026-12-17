// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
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

std::optional<BlockPos> position_arg(const Words& args, std::size_t first, BlockPos here) {
    const auto coordinate = [&](std::int32_t& axis) {
        auto token = args[first++];
        const bool relative = token.starts_with('~');
        if (relative) token.remove_prefix(1);
        if (relative && token.empty()) return true;
        std::int32_t offset;
        if (!integer(token, offset)) return false;
        const auto value = static_cast<std::int64_t>(offset) + (relative ? axis : 0);
        if (!std::in_range<std::int32_t>(value)) return false;
        axis = static_cast<std::int32_t>(value);
        return true;
    };
    if (!coordinate(here.x) || !coordinate(here.y) || !coordinate(here.z) || !within_border(here)) return {};
    return here;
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
    if (action == "setblock" || action == "fill") {
        const bool fill = action == "fill";
        if (count != (fill ? 8u : 5u)) return false;
        const auto here = block_of(p.position);
        const auto a = position_arg(args, 1, here), b = fill ? position_arg(args, 4, here) : a;
        if (!a || !b || !bundle_.world.contains_y(a->y) || !bundle_.world.contains_y(b->y)) return false;
        const BlockPos low{std::min(a->x, b->x), std::min(a->y, b->y), std::min(a->z, b->z)};
        const BlockPos high{std::max(a->x, b->x), std::max(a->y, b->y), std::max(a->z, b->z)};
        const auto volume = std::int64_t{high.x - low.x + 1} * (high.z - low.z + 1) * (high.y - low.y + 1);
        if (volume > 32768) return false;
        auto name = std::string(args.back());
        if (!name.contains(':')) name.insert(0, "minecraft:");
        const bool placement = avatars();
        auto block = mapping_.block(name);
        if (!block && placement) {
            // Complete only these placement states from the selected protocol's
            // palette. Keep transient piston parts and trace notation explicit.
            static constexpr std::string_view defaults[]{
                "minecraft:chest", "minecraft:comparator", "minecraft:hopper", "minecraft:lever",
                "minecraft:observer", "minecraft:piston", "minecraft:redstone_lamp", "minecraft:redstone_wire",
                "minecraft:repeater", "minecraft:sticky_piston", "minecraft:trapped_chest", "minecraft:water", "minecraft:wheat",
            };
            const auto spec = evidence::parse_state(name);
            if (!spec || std::ranges::find(defaults, spec->id) == std::end(defaults)) return false;
            const auto state = tables_.state_id(spec->id, spec->properties);
            if (!state) return false;
            const auto full = tables_.notation(*state);
            if (!full) return false;
            block = mapping_.block(*full);
        }
        if (!block) return false;
        // Validate the complete box before admission. The queue may already
        // contain writes at these coordinates from this same input batch.
        std::vector<std::uint64_t> admitted;
        for (auto y = low.y; y <= high.y; ++y) {
            for (auto z = low.z; z <= high.z; ++z) {
                for (auto x = low.x; x <= high.x; ++x) {
                    const BlockPos pos{x, y, z};
                    const auto id = commands_.admit(SetBlock{pos, block->raw(), {}, placement}, level);
                    if (!id) {
                        for (auto previous : admitted) commands_.cancel(previous);
                        return false;
                    }
                    admitted.push_back(*id);
                }
            }
        }
        return true;
    }
    if (action == "summon") {
        if (count < 5) return false;
        if (args[1] == "item" || args[1] == "minecraft:item") {
            if (!avatars()) return false;
            auto item = item_summon(bundle_, tables_, std::span(args).subspan(2));
            if (!item || !engine.block(level, block_of(item->position))) return false;
            return commands_.admit(std::move(*item), level).has_value();
        }
        if (const auto species = summon_species(args[1])) {
            if (!avatars()) return false;
            auto animal = stationary_summon(bundle_, *species, std::span(args).subspan(2));
            if (!animal || !engine.block(level, block_of(animal->position))) return false;
            return commands_.admit(*animal, level).has_value();
        }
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
        auto* chosen = target(args[2]);
        std::int32_t amount;
        if (!chosen || !integer(args[3], amount) || (set && amount < 0)) return false;
        if (count == 5 && args[4] != "levels" && args[4] != "points") return false;
        Action change{chosen->id};
        change.experience_command = true;
        admit(ChangeExperience{chosen->key(), amount, count == 5 && args[4] == "levels", set}, std::move(change));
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
