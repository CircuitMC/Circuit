// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include "../server/advancement_event.hpp"
#include <circuit/runtime/structures.hpp>
#include "../server/server_data.hpp"
#include "../server/world_codec.hpp"
#include <algorithm>

namespace circuit::view {
using namespace contracts;
namespace adv = server::advancement;

void Sessions::play_criteria(const Player& p, Client& c, const runtime::Engine& engine,
                             std::span<const ItemStack> changed, net::Outbox& out) {
    const auto& book = *config_.data->recipe_book;
    if (!book.journal) return;
    auto& state = books_.at(p.profile.uuid);
    const auto tick = engine.time();
    const bool step = c.criterion_tick != tick;
    c.criterion_tick = tick;
    const auto* avatar = c.avatar && c.avatar->previous ? &*c.avatar->previous : nullptr;
    const auto point = avatar ? avatar->position : p.position;
    const bool visit = step && (avatar ? avatar->living.ticks_alive : tick) % 20 == 0;
    const auto before = std::exchange(c.criterion_dimension, p.dimension);
    const bool travel = before != p.dimension;
    const bool active = c.avatar && c.avatar->use.has_value();
    std::vector<std::pair<std::uint8_t, std::int32_t>> levels;
    if (avatar) for (const auto& effect : avatar->living.effects) {
        if (!effect.levels.empty()) levels.emplace_back(effect.id, effect.levels.front().amplifier);
    }
    const bool effects_changed = levels != c.criterion_effects;
    if (effects_changed) c.criterion_effects = std::move(levels);
    const bool custom_tick = step && book.events.contains("minecraft:tick");
    if (!visit && !travel && !effects_changed && !active && !custom_tick && changed.empty() &&
        c.criteria.empty()) return;

    auto dimension = p.dimension;
    const auto locate = [&](BlockPos cell, std::optional<std::uint32_t> state) -> std::optional<adv::Location> {
        std::optional<gameplay::BlockState> block;
        if (state) {
            if (auto decoded = gameplay::BlockState::decode(*state)) block = *decoded;
        } else if (auto read = engine.block(dimension, cell)) block = *read;
        if (!block) return {};
        adv::Location result;
        result.position = {cell.x + .5, cell.y + .5, cell.z + .5};
        result.dimension = dimension_name(dimension);
        result.biome = engine.biome_at(dimension, cell);
        if (auto sites = runtime::structures_at(engine, dimension, cell)) {
            result.structures = std::move(sites->present);
            result.unresolved_structures = std::move(sites->unresolved);
            result.structures_known = true;
        }
        const auto info = tables_.state(palette().wire(*block));
        if (info) {
            result.block = info->block;
            for (const auto& [key, value] : info->properties) result.state.emplace(key, value);
            if (block->is(gameplay::BlockType::water) ||
                (result.state.contains("waterlogged") && result.state.at("waterlogged") == "true"))
                result.fluid = "minecraft:water";
            else if (gameplay::is_lava(*block)) result.fluid = "minecraft:lava";
            else result.fluid = "minecraft:empty";
        }
        return result;
    };
    const auto lookup = [&](BlockPos cell) { return locate(cell, {}); };
    const auto body = block_of(point);
    auto at = lookup(body).value_or(adv::Location{});
    at.position = point;
    at.dimension = dimension_name(p.dimension);
    if (at.biome.empty()) at.biome = engine.biome_at(p.dimension, body);
    std::optional<adv::Location> under;
    if (avatar && avatar->on_ground) under = lookup(block_of({point.x, point.y - .2, point.z}));
    adv::Entity player;
    player.type = "minecraft:player";
    player.location = &at;
    if (under) player.standing_on = &*under;
    player.flags.emplace("is_sneaking", p.sneaking);
    player.flags.emplace("is_baby", false);
    if (avatar) {
        player.effects = avatar->living.effects;
        player.flags.emplace("is_sprinting", avatar->sprinting);
        player.flags.emplace("is_on_fire", avatar->living.fire_ticks > 0);
        player.flags.emplace("is_on_ground", avatar->on_ground);
    }
    player.equipment = {{"head", c.items[5]}, {"chest", c.items[6]}, {"legs", c.items[7]}, {"feet", c.items[8]},
                        {"mainhand", c.items[hotbar_first + p.held]}, {"offhand", c.items[offhand_slot]}};
    const auto facts = [&](std::string_view trigger) {
        adv::Event event{trigger};
        if (config_.data->packs) event.packs = &*config_.data->packs;
        event.player = &player;
        event.location = &at;
        event.effects = player.effects;
        event.lookup = lookup;
        return event;
    };
    std::vector<server::CriterionRef> found;
    const auto test = [&](const adv::Event& event) {
        auto refs = adv::eligible(book, state, event);
        found.insert(found.end(), refs.begin(), refs.end());
    };
    if (visit) test(facts("minecraft:location"));
    if (custom_tick) test(facts("minecraft:tick"));
    if (effects_changed) test(facts("minecraft:effects_changed"));
    if (travel) {
        auto event = facts("minecraft:changed_dimension");
        event.ids["from"] = dimension_name(before);
        event.ids["to"] = at.dimension;
        test(event);
    }
    if (active && step) {
        auto event = facts("minecraft:using_item");
        event.items["item"] = c.avatar->use->stack;
        test(event);
    }
    if (!changed.empty() && book.events.contains("minecraft:inventory_changed")) {
        auto event = facts("minecraft:inventory_changed");
        event.inventory = std::span{c.items}.subspan(5);
        for (const auto& stack : changed) {
            event.items["item"] = stack;
            test(event);
        }
    }
    for (const auto& pending : c.criteria) {
        if (!book.events.contains(pending.trigger)) continue;
        dimension = pending.player == PlayerKey{} ? p.dimension : pending.dimension;
        auto event = facts(pending.trigger);
        adv::Entity actor;
        if (!pending.type.empty()) {
            actor.type = pending.type;
            actor.variant = pending.variant;
            if (pending.baby) actor.flags["is_baby"] = *pending.baby;
            event.actors["entity"] = &actor;
            if (pending.trigger == "minecraft:bred_animals") event.actors["child"] = &actor;
        }
        std::optional<adv::Location> place;
        if (pending.at) {
            place = locate(*pending.at, pending.block_state);
            if (place && pending.target) place->position = *pending.target;
            event.location = place ? &*place : nullptr;
            actor.location = event.location;
            if (place && !place->block.empty()) event.ids["block"] = place->block;
        }
        if (!pending.stack.empty()) event.items["item"] = pending.stack;
        if (!pending.weapon.empty()) event.items["fired_from_weapon"] = pending.weapon;
        adv::Entity direct;
        adv::Damage damage;
        if (!pending.damage.empty()) {
            const bool receive = pending.trigger == "minecraft:entity_hurt_player" ||
                                 pending.trigger == "minecraft:entity_killed_player";
            damage.type = pending.damage;
            damage.dealt = pending.dealt.value_or(0);
            damage.taken = pending.taken.value_or(0);
            damage.blocked = pending.blocked;
            damage.source = receive ? (pending.type.empty() ? nullptr : &actor) : &player;
            if (!pending.direct.empty()) {
                direct.type = pending.direct;
                direct.location = event.location;
                damage.direct = damage.source && damage.source->type == direct.type ? damage.source : &direct;
            }
            event.damage = &damage;
            if (pending.trigger == "minecraft:killed_by_arrow") {
                event.victims = std::span{&actor, 1};
                event.numbers["unique_entity_types"] = 1;
            }
        }
        if (!pending.id.empty()) {
            const auto key = pending.trigger == "minecraft:player_generates_container_loot" ? "loot_table" : "recipe_id";
            event.ids[key] = pending.id;
        }
        event.ingredients = pending.ingredients;
        if (pending.value) event.numbers["level"] = *pending.value;
        test(event);
    }
    c.criteria.clear();
    if (!found.empty()) unlocks(p, server::trigger(book, state, std::move(found)), out);
}

} // namespace circuit::view
