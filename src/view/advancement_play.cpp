// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include "../server/advancement_event.hpp"
#include "../server/reward_tables.hpp"
#include <circuit/runtime/structures.hpp>
#include "../server/server_data.hpp"
#include "../server/world_codec.hpp"
#include "../gameplay/block_ray.hpp"
#include "../gameplay/hive.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <set>

namespace circuit::view {
using namespace contracts;
namespace adv = server::advancement;
namespace {

// The body on which a player's gaze rests, within the reach of a spyglass
// (probe progress/event_facts: up to 101.68 blocks and less than 101.75).
std::optional<gameplay::Entity> gaze(const runtime::Engine& engine, const VersionBundle& bundle, DimensionId level,
                                     Vec3 eye, float yaw, float pitch, EntityId vehicle) {
    constexpr double reach = 101.7, degrees = std::numbers::pi / 180.;
    const auto near = engine.entities_near(level, block_of(eye), 120);
    if (!near) return {};
    const double y = yaw * degrees, p = pitch * degrees;
    const std::array<double, 3> from{eye.x, eye.y, eye.z}, way{-std::sin(y) * std::cos(p), -std::sin(p), std::cos(y) * std::cos(p)};
    const gameplay::Entity* found{};
    double best = reach;
    for (const auto* body : *near) {
        if (body->id == vehicle || body->kind == gameplay::EntityKind::item || body->kind == gameplay::EntityKind::experience_orb) continue;
        const auto box = gameplay::entity_bounds(*body);
        const std::array<double, 3> low{box.min_x, box.min_y, box.min_z}, high{box.max_x, box.max_y, box.max_z};
        double enter = 0, leave = best;
        for (std::size_t i = 0; i < 3; ++i) {
            if (std::abs(way[i]) < 1e-9) {
                if (from[i] < low[i] || from[i] > high[i]) enter = reach + 1;
                continue;
            }
            const double a = (low[i] - from[i]) / way[i], b = (high[i] - from[i]) / way[i];
            enter = std::max(enter, std::min(a, b));
            leave = std::min(leave, std::max(a, b));
        }
        if (enter > leave || (found && enter == best && found->id < body->id)) continue;
        best = enter;
        found = body;
    }
    if (!found) return {};
    const Vec3 end{eye.x + way[0] * best, eye.y + way[1] * best, eye.z + way[2] * best};
    const auto read = [&](BlockPos at) { return engine.block(level, at).value_or(gameplay::blocks::air()); };
    if (!gameplay::detail::clear_view(eye, end, bundle, read)) return {};
    return *found;
}

} // namespace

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
    auto& watch = c.criterion_watch;
    const bool primed = std::exchange(watch.primed, true);
    const auto before = std::exchange(c.criterion_dimension, p.dimension);
    const bool travel = primed && before != p.dimension;
    const bool active = c.avatar && c.avatar->use.has_value();
    std::vector<std::pair<std::uint8_t, std::int32_t>> levels;
    if (avatar) for (const auto& effect : avatar->living.effects) {
        if (!effect.levels.empty()) levels.emplace_back(effect.id, effect.levels.front().amplifier);
    }
    const bool effects_changed = levels != c.criterion_effects;
    if (effects_changed) c.criterion_effects = std::move(levels);
    const auto wanted = [&](std::string_view trigger) { return book.events.contains(trigger); };
    const bool custom_tick = step && wanted("minecraft:tick");
    // Continuing movements (phase3-20261223/packs/advancement_triggers): a
    // fall starts at the position after its first downward step and counts
    // when its distance is reset, also by water or a ladder; levitation
    // starts where the effect was first seen, a ride where its mount was
    // first over lava.
    const auto continuing = [&](std::optional<CriterionWatch::Since>& since, bool now) {
        if (now && !since) since = CriterionWatch::Since{p.dimension, point, tick};
        return now;
    };
    const bool sinks = primed && step && avatar && !travel && !p.awaiting_position && point.y < watch.last.y;
    const bool resumed = watch.fall.has_value();
    const bool falling = avatar && avatar->fall_distance > 0;
    if (avatar) continuing(watch.fall, falling || sinks);
    const bool landed = step && avatar && !falling && watch.fall;
    const bool floats = avatar && step && gameplay::living::amplifier(avatar->living, *gameplay::effects::id("levitation"));
    const bool levitates = continuing(watch.levitation, floats);
    if (step && !floats) watch.levitation.reset();
    std::optional<gameplay::Entity> mount;
    if (avatar && avatar->vehicle.value && (step || travel)) mount = engine.entity(p.dimension, avatar->vehicle);
    const bool mounted = mount && watch.vehicle != mount->id;
    if (step) watch.vehicle = avatar ? avatar->vehicle : EntityId{};
    const auto lava_at = [&](Vec3 at) {
        const auto found = engine.block(p.dimension, block_of(at));
        return found && gameplay::is_lava(*found);
    };
    const bool over_lava = step && mount &&
        (lava_at(mount->position) || lava_at({mount->position.x, mount->position.y - .2, mount->position.z}));
    const bool lava_ride = continuing(watch.lava, over_lava);
    if (step && !over_lava) watch.lava.reset();
    const bool in_nether = p.dimension == DimensionId::the_nether;
    std::optional<Vec3> nether_from;
    if (in_nether && (travel || !primed)) {
        const auto self = engine.player(p.key());
        watch.nether_entry = self ? self->profile.entered_nether : std::nullopt;
        // A command's teleport counts too, though no portal noted it.
        if (!watch.nether_entry && travel && before == DimensionId::overworld) watch.nether_entry = watch.last;
    } else if (!in_nether) {
        const auto entry = std::exchange(watch.nether_entry, std::nullopt);
        if (travel && before == DimensionId::the_nether && p.dimension == DimensionId::overworld) nether_from = entry;
    }
    watch.last = point;
    const bool inside = step && wanted("minecraft:enter_block");
    const bool slides = step && tick % 20 == 0 && avatar && !avatar->on_ground &&
                        wanted("minecraft:slide_down_block");
    if (!visit && !travel && !effects_changed && !active && !custom_tick && !landed && !levitates && !mounted &&
        !lava_ride && !inside && !slides && !(watch.knock && step) && changed.empty() && c.criteria.empty()) return;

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
    adv::Entity ride, passenger;
    adv::Location ride_at, passenger_at;
    std::optional<gameplay::Entity> companion;
    if (mount) {
        ride.type = entity_kind_name(mount->kind);
        ride_at.position = mount->position;
        ride_at.dimension = at.dimension;
        ride.location = &ride_at;
        player.vehicle = &ride;
        // Whoever sat in the boat first (probe progress/event_facts).
        if (mount->kind == gameplay::EntityKind::boat)
            for (const auto& seat : mount->vehicle_ride().read().seats)
                if (seat.creature.value && !ride.passenger) companion = engine.entity(p.dimension, seat.creature);
        if (companion) {
            passenger.type = entity_kind_name(companion->kind);
            passenger_at.position = companion->position;
            passenger_at.dimension = at.dimension;
            passenger.location = &passenger_at;
            ride.passenger = &passenger;
        }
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
        event.component = [this](const ItemStack& stack, std::string_view type, const auth::Json& expected,
                                 bool partial) -> std::optional<bool> {
            const auto& data = *config_.data;
            if (!data.game || !data.packs) return {};
            const auto test = server::compile_component_test(type, expected, partial, *data.game, *data.packs, tables_,
                                                             wire_.components(), data.components);
            return test ? std::optional{test(stack)} : std::nullopt;
        };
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
    adv::Location origin;
    const auto test_from = [&](std::string_view trigger, DimensionId from, Vec3 where, std::optional<double> duration = {}) {
        if (!wanted(trigger)) return;
        origin = {};
        origin.position = where;
        origin.dimension = dimension_name(from);
        auto event = facts(trigger);
        event.start = &origin;
        if (duration) event.numbers["duration"] = *duration;
        test(event);
    };
    if (nether_from) test_from("minecraft:nether_travel", DimensionId::overworld, *nether_from);
    if (landed) {
        test_from("minecraft:fall_from_height", watch.fall->dimension, watch.fall->position);
        // Sinking on without ground is a short fall of its own.
        if (resumed && sinks && !avatar->on_ground) test_from("minecraft:fall_from_height", p.dimension, point);
        watch.fall.reset();
    }
    if (levitates)
        test_from("minecraft:levitation", watch.levitation->dimension, watch.levitation->position,
                  static_cast<double>(tick - watch.levitation->tick));
    if (lava_ride) test_from("minecraft:ride_entity_in_lava", watch.lava->dimension, watch.lava->position);
    if (mounted && wanted("minecraft:started_riding")) test(facts("minecraft:started_riding"));
    if (inside || slides) {
        // The blocks whose cells the player's box reaches.
        constexpr double half = .3, skin = 1e-5;
        const double height = avatar && avatar->glide ? .6 : p.sneaking ? 1.5 : 1.8;
        const auto low = block_of({point.x - half + skin, point.y + skin, point.z - half + skin});
        const auto high = block_of({point.x + half - skin, point.y + height - skin, point.z + half - skin});
        bool slid{};
        for (auto x = low.x; x <= high.x; ++x)
            for (auto y = low.y; y <= high.y; ++y)
                for (auto z = low.z; z <= high.z; ++z) {
                    const auto cell = engine.block(p.dimension, {x, y, z});
                    if (!cell || cell->is_air()) continue;
                    const auto met = locate({x, y, z}, {});
                    if (!met || met->block.empty()) continue;
                    const auto touch = [&](std::string_view trigger) {
                        auto event = facts(trigger);
                        event.location = &*met;
                        event.ids["block"] = met->block;
                        test(event);
                    };
                    if (inside) touch("minecraft:enter_block");
                    // Beside the honey, a sixteenth narrower than its cell and
                    // below its top, as honey_slide has it for entities.
                    const bool beside = point.y <= y + .9375 - 1e-7 &&
                        std::max(std::abs(x + .5 - point.x), std::abs(z + .5 - point.z)) + 1e-7 > .4375 + half;
                    if (slides && !slid && beside && cell->is(gameplay::BlockType::honey_block)) {
                        slid = true;
                        touch("minecraft:slide_down_block");
                    }
                }
    }
    adv::Entity seen;
    adv::Location seen_at;
    if (active && step && wanted("minecraft:using_item")) {
        const Vec3 eye{point.x, point.y + gameplay::player::tall(avatar && avatar->glide ? .4 : p.sneaking ? 1.27 : 1.62, scale(p)), point.z};
        if (const auto body = gaze(engine, bundle_, p.dimension, eye, p.yaw, p.pitch, avatar ? avatar->vehicle : EntityId{})) {
            seen.type = entity_kind_name(body->kind);
            seen_at.position = body->position;
            seen_at.dimension = at.dimension;
            seen.location = &seen_at;
            player.looking_at = &seen;
        }
        auto event = facts("minecraft:using_item");
        event.items["item"] = c.avatar->use->stack;
        test(event);
        player.looking_at = nullptr;
    }
    if (!changed.empty() && book.events.contains("minecraft:inventory_changed")) {
        auto event = facts("minecraft:inventory_changed");
        event.inventory = std::span{c.items}.subspan(5);
        for (const auto& stack : changed) {
            event.items["item"] = stack;
            test(event);
        }
    }
    // The fall that an explosion caused counts from its first step down, once
    // and still in the air. A player it did not lift has no such fall.
    constexpr std::string_view thrown = "minecraft:fall_after_explosion";
    std::optional<gameplay::Criterion> fall;
    if (watch.knock && sinks) fall = std::move(watch.knock->first);
    if (fall || (watch.knock && step && avatar && avatar->on_ground && tick - watch.knock->second > 10)) watch.knock.reset();
    for (auto& pending : c.criteria)
        if (pending.trigger == thrown) watch.knock.emplace(std::move(pending), tick);
    std::erase_if(c.criteria, [&](const auto& pending) { return pending.trigger == thrown; });
    if (fall) c.criteria.push_back(std::move(*fall));
    const auto wear = [](adv::Entity& body, const std::optional<gameplay::Criterion::Gear>& gear) {
        if (!gear) return;
        for (const auto slot : gear_names) body.equipment.emplace(slot, ItemStack{});
        for (const auto& [slot, stack] : *gear) body.equipment[slot] = stack;
    };
    for (const auto& pending : c.criteria) {
        if (!book.events.contains(pending.trigger)) continue;
        dimension = pending.player == PlayerKey{} ? p.dimension : pending.dimension;
        auto event = facts(pending.trigger);
        adv::Entity actor;
        if (!pending.type.empty()) {
            actor.type = pending.type;
            actor.variant = pending.variant;
            if (pending.baby) actor.flags["is_baby"] = *pending.baby;
            wear(actor, pending.gear);
            event.actors["entity"] = &actor;
            if (pending.trigger == "minecraft:bred_animals") event.actors["child"] = &actor;
        }
        std::optional<adv::Location> place;
        if (pending.at) {
            place = locate(*pending.at, pending.block_state);
            if (place && pending.target) place->position = *pending.target;
            if (place) place->smokey = gameplay::detail::hives::smoked(*pending.at, [&](BlockPos cell) -> std::optional<gameplay::BlockState> {
                const auto read = engine.block(dimension, cell);
                return read ? std::optional(*read) : std::nullopt;
            }, bundle_.schema.content_release);
            event.location = place ? &*place : nullptr;
            actor.location = event.location;
            if (place && !place->block.empty()) event.ids["block"] = place->block;
        }
        if (!pending.stack.empty()) event.items["item"] = pending.stack;
        if (!pending.weapon.empty()) event.items["fired_from_weapon"] = pending.weapon;
        // The other entities the condition names, and those it lists.
        std::vector<adv::Location> spots;
        std::vector<adv::Entity> others, victims, bystanders;
        spots.reserve(pending.actors.size() + pending.victims.size() + pending.bystanders.size());
        others.reserve(pending.actors.size());
        const auto body_of = [&](const gameplay::Criterion::Actor& who) {
            adv::Entity result;
            result.type = who.type;
            result.variant = who.variant;
            if (who.baby) result.flags["is_baby"] = *who.baby;
            if (who.fires) result.fires = *who.fires;
            wear(result, who.gear);
            if (who.position) {
                auto spot = locate(block_of(*who.position), {}).value_or(adv::Location{});
                spot.position = *who.position;
                spot.dimension = dimension_name(dimension);
                result.location = &spots.emplace_back(std::move(spot));
            }
            return result;
        };
        for (const auto& who : pending.actors) event.actors[who.role] = &others.emplace_back(body_of(who));
        for (const auto& who : pending.victims) victims.push_back(body_of(who));
        for (const auto& who : pending.bystanders) bystanders.push_back(body_of(who));
        if (pending.trigger == "minecraft:lightning_strike") event.bystanders = bystanders;
        if (pending.trigger == "minecraft:villager_trade" && !pending.type.empty()) event.actors["villager"] = &actor;
        for (const auto& [name, number] : pending.numbers) event.numbers[name] = number;
        if (pending.start) {
            origin = {};
            origin.position = pending.start->position;
            origin.dimension = dimension_name(pending.start->dimension);
            event.start = &origin;
        }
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
            if (pending.trigger == "minecraft:killed_by_arrow" && victims.empty()) {
                event.victims = std::span{&actor, 1};
                event.numbers["unique_entity_types"] = 1;
            } else if (pending.trigger == "minecraft:killed_by_arrow") {
                std::set<std::string_view> kinds;
                for (const auto& victim : victims) kinds.insert(victim.type);
                event.numbers["unique_entity_types"] = static_cast<double>(kinds.size());
            }
        }
        if (!pending.id.empty()) {
            const auto key = pending.trigger == "minecraft:player_generates_container_loot" ? "loot_table" :
                             pending.trigger == "minecraft:brewed_potion" ? "potion" : "recipe_id";
            event.ids[key] = pending.id;
        }
        if (!victims.empty()) event.victims = victims;
        event.ingredients = pending.ingredients;
        if (pending.value) event.numbers["level"] = *pending.value;
        test(event);
    }
    c.criteria.clear();
    if (!found.empty()) unlocks(p, server::trigger(book, state, std::move(found)), out);
}

} // namespace circuit::view
