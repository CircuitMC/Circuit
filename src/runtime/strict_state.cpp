// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/game_data.hpp>
#include <set>
#include "../gameplay/boat.hpp"
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/avatars.hpp>
#include "../gameplay/entity_turn.hpp"
#include "strict_world.hpp"
#include <circuit/runtime/biome_seed.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace circuit::runtime::detail {
namespace {

[[noreturn]] void invalid(std::string_view field) {
    throw std::invalid_argument(std::format("strict: invalid state: {}", field));
}

bool valid_inventory(const PlayerInventory& p) {
    using namespace gameplay;
    const auto stack = [](const contracts::ItemStack& item) {
        if (!item.item) return !item.count && !item.damage && item.components.empty();
        return items::valid(item.item) && item.count && item.count <= items::max_stack(item) && items::valid_damage(item);
    };
    const auto slots = [&](const auto& list) { return std::ranges::all_of(list, stack); };
    return stack(p.cursor) && slots(p.slots) && slots(p.table) && slots(p.cutter) && slots(p.smith) &&
           slots(p.grind) && slots(p.loom) && slots(p.anvil) && slots(p.enchant) &&
           p.table_recipe >= -1 && p.cutter_recipe >= -1 && p.loom_pattern >= -1 &&
           p.xp_level >= 0 && p.xp_total >= 0 && p.xp_progress >= 0 && p.xp_progress <= 1 &&
           p.anvil_name.size() <= 4 * contracts::max_item_name && p.anvil_cost >= 0 &&
           std::ranges::all_of(p.enchant_costs, [](auto n) { return n >= 0; }) &&
           std::ranges::all_of(p.enchant_clues, [](auto n) { return n >= -1; }) &&
           std::ranges::all_of(p.enchant_clue_levels, [](auto n) { return n >= -1; }) &&
           p.drag_stage <= 1 && p.drag_type <= 2 && p.drag_slots.size() <= 256 &&
           std::ranges::all_of(p.drag_slots, [](auto slot) { return slot >= 0 && slot < 256; });
}

void validate_entity(const Entity& e, const contracts::VersionBundle& bundle, const contracts::WorldShape& shape, const WorldDump& state) {
    const auto floor = static_cast<double>(shape.min_y) - 131072;
    const auto ceiling = static_cast<double>(shape.min_y) + shape.height + 4096;
    const auto kind = static_cast<std::uint8_t>(e.kind);
    if (!kind || kind >= gameplay::entity_kind_count) invalid("entity kind");
    if (!e.id.value || e.id.value >= state.next_entity_id) invalid("entity id");
    if (e.returns && e.returns <= state.time) invalid("entity return");
    if (!contracts::within_border(e.position)) invalid("entity position");
    if (e.position.y < floor || e.position.y >= ceiling + e.rocket_ascent()) invalid("entity height");
    if (gameplay::animal_species(e.kind) && (e.last_tick > state.time || !gameplay::valid_animal_height(e, bundle, shape)))
        invalid("stationary animal tick or position");
    if (!gameplay::valid_velocity(e.velocity)) invalid("entity velocity");
    if (e.piston_tick > state.time || !contracts::finite(e.piston_push) ||
        std::max({std::abs(e.piston_push.x), std::abs(e.piston_push.y), std::abs(e.piston_push.z)}) > 0.51)
        invalid("entity piston push");
    if (!(e.fall_distance >= 0 && e.fall_distance <= ceiling - floor)) invalid("entity fall distance");
    if (const auto fault = gameplay::entity_payload_fault(e)) invalid(*fault);
}

// The stores append their blocks in canonical order. Do not sort millions
// of cells again; the ordinary full sort takes the other fields.
void canonicalize_snapshot(WorldDump& state) {
    std::array<decltype(LevelDump::blocks), contracts::dimension_count> ordered;
    const auto by_pos = [](const auto& b) { return b.first; };
    for (auto& level : state.levels) {
        auto& blocks = level.blocks;
        if (!std::ranges::is_sorted(blocks, {}, by_pos)) throw std::logic_error("strict: blocks out of order");
        ordered[static_cast<std::size_t>(level.dimension)].swap(blocks);
    }
    gameplay::canonicalize(state);
    for (auto& level : state.levels) {
        auto& blocks = ordered[static_cast<std::size_t>(level.dimension)];
        if (!blocks.empty()) level.blocks.swap(blocks);
    }
}

} // namespace

StrictLevel::StrictLevel(const contracts::VersionBundle& bundle, const LevelDump& state)
    : store(bundle.shape(state.dimension), state), events(state.block_events.begin(), state.block_events.end()), queued(events.begin(), events.end()),
      next_tick(state.next_suborder), next_block_entity(state.next_block_entity_order), last_active(state.last_active) {
    const auto& shape = bundle.shape(state.dimension);
    std::set<std::uint64_t> suborders;
    auto room = gameplay::PendingStructureColumn::max_total;
    if (state.pending_structures.size() > gameplay::PendingStructureColumn::max_columns)
        invalid("too many unfinished structure columns");
    for (const auto& [pos, entry] : state.pending_structures) {
        if (bundle.rules->id != contracts::portal_rules || !entry.accepts(bundle.protocol, state.dimension, pos) ||
            entry.bytes().size() > room) invalid("invalid pending structure");
        room -= entry.bytes().size();
    }
    for (const auto& c : state.chunks) {
        if (c.structures && (bundle.rules->id != contracts::portal_rules ||
                             !c.structures.accepts(bundle.protocol, state.dimension, c.pos)))
            invalid("invalid or inactive structures");
        if (c.inhabited_time < 0 || (c.inhabited_time && bundle.rules->id != contracts::portal_rules))
            invalid("invalid or inactive inhabited time");
        if (c.level != gameplay::ChunkLevel::unloaded) {
            if (c.saved_at) invalid("save tick on loaded column");
            loaded.emplace(c.pos, gameplay::ChunkLevels{c.load, c.simulation});
            update_activity(c.pos);
        } else if (c.resumes) invalid("resume tick on saved column");
        if (auto* data = store.payload(c.pos)) {
            for (auto& e : data->entities) {
                by_id.emplace(e->id, e.get());
                if (const auto rider = e->jockey(); rider.value && !riders.emplace(rider, e->id).second)
                    invalid("duplicate mounted rider");
                if (e->is_vehicle())
                    for (const auto& seat : e->vehicle_ride().read().seats)
                        if (seat.creature.value && !riders.emplace(seat.creature, e->id).second)
                            invalid("duplicate boat passenger");
                if (e->kind == gameplay::EntityKind::warden) wardens.insert(e->id);
                if (e->kind == gameplay::EntityKind::fishing_bobber &&
                    !lines.emplace(e->fishing().owner, e->id).second) invalid("duplicate fishing line");
                if (gameplay::indexed_actor(*e) && e->uuid != entity::Uuid{} &&
                    !shooters.emplace(e->uuid, e->id).second) invalid("duplicate shooter identity");
                if (e->kind == gameplay::EntityKind::ender_pearl) pearls.insert(e->id);
            }
        }
    }
    for (const auto& pending : state.ticks) {
        const auto& t = pending.tick;
        if (t.suborder >= next_tick || !suborders.insert(t.suborder).second) invalid("scheduled tick order");
        if (!gameplay::valid_tick_target(bundle, pending.list, t)) invalid("scheduled tick target");
        if (this->pending(pending.list, t.pos, t.block, t.registry_target)) invalid("duplicate or ambiguous scheduled tick");
        scheduled.emplace(pending.list, t.pos, t.block, t.registry_target);
    }
    for (const auto& [pos, entries] : store.awaiting_first_load())
        for (const auto& e : entries) {
            if (e->kind == gameplay::EntityKind::endermite) invalid("endermite without terrain");
            if (e->kind == gameplay::EntityKind::fishing_bobber) invalid("fishing line without terrain");
            if (e->uses_mob_payload()) invalid("ground mob without terrain");
            if (e->spider_family()) invalid("spider without terrain");
            if (e->kind == gameplay::EntityKind::creeper) invalid("creeper without terrain");
            if (e->fish_family()) invalid("fish without terrain");
            if (e->undead_family()) invalid("zombie without terrain");
            if (gameplay::animal_species(e->kind)) invalid("stationary animal without terrain");
            if (e->command_summoned_item()) invalid("command item without terrain");
            if (e->item_owner()) invalid("item recipient without terrain");
            if (e->item_thrower()) invalid("item thrower without terrain");
            if (e->has_item_portal_state()) invalid("portal item without terrain");
            by_id.emplace(e->id, e.get());
            if (e->kind == gameplay::EntityKind::ender_pearl) pearls.insert(e->id);
        }
    for (const auto& event : events)
        if (!gameplay::in_world(shape, event.pos) || !store.record(chunk_of(event.pos))) invalid("event position");
    for (const auto& [name, s] : state.sequences)
        if (name.empty() || !sequences.emplace(name, s).second) invalid("random sequence");
    for (const auto& p : state.presences) players.emplace(p.player, p);
}

StrictWorld::StrictWorld(const contracts::VersionBundle& bundle, std::uint64_t world_seed,
                         const EngineOptions& options, const WorldDump* initial)
    : RuleContext(bundle, options.data.get()), store_number(options.store_number), block_interpreter(options.block_interpreter),
      world_generator(options.generator), structure_host(options.templates),
      structure_programs(options.structure_programs),
      live_columns(options.chunk_lifecycle == ChunkLifecycle::live), spatial(options.terrain),
      void_start_platform(options.void_start_platform),
      overworld_spawn(options.overworld_spawn), overworld_spawn_angle(options.overworld_spawn_angle),
      native_plains_habitat(options.native_plains_habitat),
      flat_biome(options.flat_biome), biome_seed(hashed_world_seed(world_seed)),
      seed(world_seed),
      sequence_seed(options.sequence_seed.value_or(static_cast<std::int64_t>(seed))), packs(options.data) {
    if (!bundle.rules) throw std::invalid_argument("strict: bundle has no executable rules");
    if (native_plains_habitat && (bundle.rules->id != contracts::portal_rules || options.flat_tree || void_start_platform ||
        (spatial ? !spatial->has_population() : !options.overworld_floor_y && options.flat_layers.empty())))
        invalid("natural spawning requires v15 plains or biome population tables");
    if (!std::isfinite(overworld_spawn_angle)) invalid("non-finite overworld spawn angle");
    if (!contracts::within_border(overworld_spawn)) invalid("overworld spawn outside the border");
    if (spatial && (!spatial->matches(bundle, seed) || options.overworld_floor_y || !options.flat_layers.empty() ||
                    options.flat_tree || void_start_platform))
        invalid("overworld terrain does not match the selected world");
    for (const auto level : contracts::level_order) {
        const auto& pass = structure_programs[static_cast<std::size_t>(level)];
        const auto* field = spatial ? spatial->select(level) : nullptr;
        if (field && field->structures() && field->structures() != pass)
            invalid("missing or replaced structure stage");
        if (pass && (bundle.rules->id != contracts::portal_rules || void_start_platform || options.flat_tree ||
                     (spatial ? !field : level != DimensionId::overworld ||
                                           (!options.overworld_floor_y && options.flat_layers.empty())) ||
                     !pass->matches_terrain(field) || !pass->matches(bundle, seed, level)))
            invalid("structure pass does not match this world");
    }
    if (void_start_platform && (options.overworld_floor_y || !options.flat_layers.empty()))
        invalid("conflicting overworld generators");
    std::vector<std::pair<std::int32_t, BlockState>> terrain;
    if (const auto floor = options.overworld_floor_y) {
        if (!options.flat_layers.empty()) invalid("conflicting overworld generators");
        if (!bundle.shape(DimensionId::overworld).contains_y(*floor)) invalid("overworld floor height");
        terrain.emplace_back(*floor, gameplay::blocks::stone());
    } else if (!options.flat_layers.empty()) {
        const auto rows = gameplay::expand_flat_layers(bundle, options.flat_layers);
        if (!rows) invalid(rows.error());
        auto y = bundle.world.min_y;
        for (const auto state : *rows) {
            if (!state.is_air()) terrain.emplace_back(y, state);
            ++y;
        }
    }
    header.next_entity_id = 1;
    if (initial) restore(*initial);
    else if (contracts::persistent_rules(bundle.rules->id)) invalid("missing persistent world namespace");
    for (auto id : contracts::level_order) {
        auto& slot = levels[static_cast<std::size_t>(id)];
        if (slot) continue;
        LevelDump empty;
        empty.dimension = id;
        slot = std::make_unique<StrictLevel>(bundle, empty);
        slot->random = gameplay::initial_level_random(seed, id, options.level_random_seed);
        slot->random_tick = gameplay::initial_random_tick(seed, id, options.level_random_seed);
    }
    gameplay::FlatDecorations decorations;
    if (options.flat_tree && options.flat_tree->varies()) {
        auto plan = gameplay::FlatGrove::compile(bundle, options.flat_layers, *options.flat_tree, seed);
        if (!plan) invalid(plan.error());
        grove = std::move(*plan);
    } else if (options.flat_tree) {
        auto cells = gameplay::flat_decorations(bundle, options.flat_layers, *options.flat_tree);
        if (!cells) invalid(cells.error());
        decorations = std::move(*cells);
    }
    level(DimensionId::overworld).store.set_flat_terrain(terrain, decorations);
#ifdef NDEBUG
    constexpr bool audit = false;
#else
    constexpr bool audit = true;
#endif
    for (auto id : contracts::level_order) level(id).store.track(header.time, audit);
    current = headers();
    previous = current;
}

void StrictWorld::restore(const WorldDump& state) {
    for (const auto& level : state.levels)
        for (const auto& e : level.entities) {
            if (!gameplay::detail::active_in_level(e, bundle().rules->id, level.dimension, native_plains_habitat)) invalid("invalid or inactive entity kind");
            if (e.has_breeding_activity() && state.started > state.time) invalid("future breeding startup");
            if (e.item_owner() && e.last_tick > state.time) invalid("future item recipient tick");
            if (e.item_thrower() && e.last_tick > state.time) invalid("future item thrower tick");
            if (e.has_item_portal_state()) {
                if (bundle().rules->id != contracts::portal_rules) invalid("item portal state is not active");
                if (e.last_tick > state.time || !e.item().portal.accepts(level.dimension)) invalid("invalid item portal state");
            }
        }
    if (!state.valid_saved_pearls(bundle())) invalid("invalid saved pearl");
    const bool extended_players = bundle().rules->id == contracts::portal_rules;
    if (state.spawn_monsters && !extended_players) invalid("monster spawning requires v15");
    if (state.traders != gameplay::TraderSchedule{} && (!state.traders.valid() || !extended_players))
        invalid("invalid wandering trader schedule");
    if (!state.schedule.empty() && !extended_players) invalid("scheduled functions require v15");
    if (!state.siege.valid() || (state.siege != gameplay::SiegeState{} && !state.spawn_monsters)) invalid("invalid zombie siege");
    if (state.insomnia_delay && (!state.spawn_monsters || state.insomnia_delay > 2380)) invalid("invalid insomnia countdown");
    if (state.patrol_delay && (!state.spawn_monsters || state.patrol_delay > 13199)) invalid("invalid patrol countdown");
    if (!state.raids.empty() && (!extended_players || !state.raids.valid())) invalid("invalid raid state");
    if (state.spawn_water_ambient && !extended_players) invalid("water ambient spawning requires v15");
    if (state.default_game_mode && (!extended_players || *state.default_game_mode > 3)) invalid("default game mode");
    if (state.end_fight && (!extended_players || !state.end_fight->valid())) invalid("End fight");
    if (!gameplay::valid_avatars(state, contracts::has_player_rules(bundle().rules->id), extended_players, extended_players,
                                 extended_players)) invalid("player avatar");
    if (!extended_players)
        for (const auto& row : state.players)
            if (row.avatar && !row.avatar->labels.values().empty()) invalid("command tags require v15");
    if (bundle().protocol != 772)
        for (const auto& row : state.players)
            if (row.avatar && row.avatar->locator.read().active()) invalid("unsupported locator");
    if (!gameplay::detail::boats::valid_links(state)) invalid("boat passengers");
    if (contracts::persistent_rules(bundle().rules->id)) {
        identities.emplace(state);
        header.entity_namespace = identities->world_namespace();
    } else if (state.has_entity_identity()) invalid("persistent entity identities require newer rules");
    for (const auto& [key, value] : state.game_rules)
        if (!gameplay::check_game_rule(bundle(), {key, value}, packs && packs->minecart_improvements)) invalid("game rule");
    if (state.day_time < 0 || state.difficulty > contracts::max_difficulty || !gameplay::valid_weather(state.weather))
        invalid("world settings");
    header.time = state.time;
    header.started = state.started;
    header.next_entity_id = state.next_entity_id;
    if (!state.command_storage.empty()) {
        if (bundle().rules->id != contracts::portal_rules || !command_store.restore(state.command_storage.image()))
            invalid("inactive or invalid command storage");
        header.command_storage = state.command_storage;
    }
    if (!state.templates.empty() && bundle().rules->id != contracts::portal_rules) invalid("inactive structure templates");
    header.templates = structure_library = state.templates;
    if (!state.bossbars.empty()) {
        if (bundle().rules->id != contracts::portal_rules || !bossbars.restore(state.bossbars.image()))
            invalid("inactive or invalid boss bars");
        header.bossbars = state.bossbars;
    }
    if (!state.scores.empty()) {
        if (bundle().rules->id != contracts::portal_rules) invalid("inactive scoreboard");
        auto scores = gameplay::Scoreboard::restore(state.scores.image());
        if (!scores) invalid("scoreboard");
        scoreboard = std::move(*scores);
        header.scores = state.scores;
    }
    header.game_rules = state.game_rules;
    header.day_time = state.day_time;
    header.difficulty = state.difficulty;
    if (state.command_blocks && !extended_players) invalid("command block setting");
    if (state.forced_modes && !state.command_blocks) invalid("forced command modes");
    header.command_blocks = state.command_blocks;
    header.forced_modes = state.forced_modes;
    if (state.world_spawn && (!extended_players || !state.world_spawn->valid())) invalid("overworld spawn");
    header.world_spawn = state.world_spawn;
    header.default_game_mode = state.default_game_mode;
    header.spawn_monsters = state.spawn_monsters;
    header.traders = state.traders;
    header.schedule = state.schedule;
    header.insomnia_delay = state.insomnia_delay;
    header.siege = state.siege;
    header.patrol_delay = state.patrol_delay;
    header.raids = state.raids;
    header.spawn_water_ambient = state.spawn_water_ambient;
    header.end_fight = state.end_fight;
    header.weather = state.weather;
    header.sequence_settings = state.sequence_settings;
    header.last_map_id = state.last_map_id;
    darken = gameplay::sky_darken(header.weather, header.day_time - (game_rule("doDaylightCycle") != 0));

    std::set<EntityId> ids;
    std::set<PlayerKey> present;
    std::optional<DimensionId> last;
    for (const auto& l : state.levels) {
        const auto id = l.dimension;
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(id)) || (last && id <= *last)) invalid("level order");
        last = id;
        const auto& shape = bundle().shape(id);
        if (l.random > gameplay::LevelRandom::mask) invalid("level random");
        for (const auto& p : l.presences) {
            if (p.arrival && !extended_players) invalid("section order requires v15");
            if (!present.insert(p.player).second) invalid("duplicate presence");
        }
        for (const auto& e : l.entities) {
            validate_entity(e, bundle(), shape, state);
            if (!e.supports_leash(bundle(), shape)) invalid("unsupported leash");
            if (!e.supports_locator(bundle())) invalid("unsupported locator");
            if (!e.labels.values().empty() && !extended_players) invalid("command tags require v15");
            if (!e.supports_animal_variant(bundle()) || !e.supports_animal_attacker(bundle()) ||
                !e.supports_animal_effect_profile(bundle()) || !e.supports_animal_traits(bundle()) ||
                !e.supports_animal_name(bundle()) ||
                !e.supports_egg(bundle()) ||
                (e.kind == gameplay::EntityKind::egg && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid player egg");
            if (!e.supports_breeze(bundle()) || !e.supports_equipped(bundle()) ||
                !e.supports_hut_resident(bundle()) ||
                !e.supports_fire_mob(bundle()) || !e.supports_enderman(bundle()) || !e.supports_endermite(bundle()) ||
                (e.kind == gameplay::EntityKind::endermite && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid endermite");
            if (!e.supports_trident(bundle()) ||
                (e.kind == gameplay::EntityKind::trident && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid trident");
            if (!e.supports_cart(bundle())) invalid("invalid minecart");
            if ((e.kind == gameplay::EntityKind::minecart || e.kind == gameplay::EntityKind::boat) &&
                e.vehicle_load() && e.vehicle_load()->loot &&
                !gameplay::can_open_vehicle(packs.get(), e.vehicle_load()->loot))
                invalid("sealed vehicle requires its loot table");
            if (!e.supports_ominous_item(bundle()) || !e.supports_hanging(bundle()) || !e.supports_exhibit(bundle()) || !e.supports_eye(bundle()) ||
                ((e.kind == gameplay::EntityKind::ominous_item_spawner || e.kind == gameplay::EntityKind::eye_of_ender || e.exhibition() || e.hanging() || e.kind == gameplay::EntityKind::evoker_fangs) && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid ominous item");
            if (!e.supports_fireball(bundle()) ||
                (e.directional_projectile() && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid fireball");
            if (!e.supports_rocket(bundle()) ||
                (e.kind == gameplay::EntityKind::firework_rocket && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid firework rocket");
            if (e.kind == gameplay::EntityKind::fishing_bobber &&
                (bundle().rules->id != contracts::portal_rules || !e.seeded || e.last_tick > state.time ||
                 e.fishing().target.value >= state.next_entity_id)) invalid("invalid fishing line");
            if (e.uses_mob_payload() && (!e.seeded || e.last_tick > state.time))
                invalid("invalid ground mob");
            if (e.spider_family() && (!e.seeded || e.last_tick > state.time))
                invalid("invalid spider");
            if (e.kind == gameplay::EntityKind::creeper && (!e.seeded || e.last_tick > state.time))
                invalid("invalid creeper");
            if (!e.supports_fish(bundle()) ||
                (e.fish_family() && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid fish");
            if (!e.supports_zombie(bundle()) || !e.supports_skeleton(bundle()) ||
                (e.undead_family() && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid zombie");
            if (!e.supports_pearl(bundle()) ||
                (e.kind == gameplay::EntityKind::ender_pearl && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid player ender pearl");
            if (!e.supports_crossbow(bundle(), state.next_entity_id)) invalid("invalid crossbow shot");
            if (!e.supports_snowball(bundle())) invalid("invalid snowball");
            if (!e.supports_splash(bundle()) ||
                (e.kind == gameplay::EntityKind::splash && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid player splash potion");
            if (!e.supports_bottle(bundle()) ||
                (e.kind == gameplay::EntityKind::experience_bottle && (!e.seeded || e.last_tick > state.time)))
                invalid("invalid player experience bottle");
            if (!e.supports_item_origin(bundle()) ||
                (e.command_summoned_item() && e.last_tick > state.time))
                invalid("invalid command item");
            if (!ids.insert(e.id).second) invalid("duplicate entity id");
        }
        std::set<BlockPos> positions;
        if (!l.pending_hoppers_have_blocks()) invalid("missing hopper block");
        if (!l.valid_bound_inventories(false, false)) invalid("invalid bound block inventory");
        if (!l.valid_spawners(false, false)) invalid("invalid configured spawner");
        for (const auto& [pos, be] : l.block_entities) {
            if (!positions.insert(pos).second) invalid("duplicate block entity");
            if (be.loot && (bundle().rules->id != contracts::portal_rules ||
                (!be.components.empty() && be.components.protocol() != bundle().protocol)))
                invalid("inactive loot chest or incompatible components");
            if (be.loot && !gameplay::can_open_loot(packs.get(), be.loot))
                invalid("sealed inventory requires its loot table");
            if (be.bound_inventory() && (bundle().rules->id != contracts::portal_rules || !be.bound_protocol(bundle().protocol)))
                invalid("inactive or incompatible bound inventory");
            if (be.spawner && (bundle().rules->id != contracts::portal_rules || !be.bound_protocol(bundle().protocol))) invalid("inactive spawner");
            if (!be.valid_cooldown(contracts::has_player_rules(bundle().rules->id))) invalid("block entity cooldown");
        }
        for (const auto& entry : l.turn_offs)
            if (entry.second > state.time) invalid("torch turn-off");
        try {
            auto entry = std::make_unique<StrictLevel>(bundle(), l);
            entry->random = gameplay::LevelRandom::from_state(l.random);
            entry->random_tick = l.random_tick;
            levels[static_cast<std::size_t>(id)] = std::move(entry);
        } catch (const std::out_of_range&) {
            invalid("position outside the world");
        }
    }
    for (const auto& t : state.tickets)
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(t.dimension)) || !tickets.restore(t, bundle().limits))
            invalid("ticket");
    std::set<contracts::EntityId> customers;
    for (const auto& p : state.players) {
        if (!p.valid_merchant(bundle()) || (p.merchant.read().open() &&
            !customers.insert(p.merchant.read().target).second)) invalid("invalid merchant session");
        if (!p.statistics.empty() && (bundle().rules->id != contracts::portal_rules || p.player == contracts::PlayerKey{} ||
                                      !p.statistics.valid(bundle().protocol)))
            invalid("incompatible player statistics");
        if (!p.profile.empty() && (bundle().rules->id != contracts::portal_rules || !p.valid_profile()))
            invalid("incompatible player profile");
        if (!p.knowledge.empty() && (bundle().rules->id != contracts::portal_rules || p.player == contracts::PlayerKey{}))
            invalid("incompatible player knowledge");
        if (!p.valid_extra_equipment(bundle()) || !valid_inventory(p) || !inventories.restore(p.player, p)) invalid("player inventory");
    }
    if (state.last_map_id < -1) invalid("last map id");
    for (const auto& m : state.maps)
        if (m.id < 0 || m.id > state.last_map_id || m.scale > gameplay::max_map_scale ||
            !contracts::valid_dimension(static_cast<std::uint8_t>(m.dimension)) || !m.valid_markers() || m.colors.size() != gameplay::map_pixels ||
            !maps.restore(m.id, m)) invalid("map");
}

WorldDump StrictWorld::headers() const {
    auto out = header;
    out.tickets = tickets.list();
    std::ranges::sort(out.tickets, {}, &gameplay::Ticket::id);
    for (auto id : contracts::level_order) {
        const auto& src = level(id);
        if (src.store.empty() && src.players.empty() && !src.last_active && src.sequences.empty()) continue;
        auto& dst = out.level(id);
        dst.last_active = src.last_active;
        dst.random = src.random.state();
        dst.random_tick = src.random_tick;
        dst.next_suborder = src.next_tick;
        dst.next_block_entity_order = src.next_block_entity;
        dst.block_events.assign(src.events.begin(), src.events.end());
        dst.sequences.assign(src.sequences.begin(), src.sequences.end());
        for (const auto& [key, p] : src.players) dst.presences.push_back(p);
    }
    return out;
}

WorldDump StrictWorld::dump() const {
    auto out = current;
    for (auto& entry : out.levels) level(entry.dimension).store.append_to(entry, header.time);
    for (const auto& [key, p] : inventories)
        if (!p.empty()) out.players.push_back(p);
    for (const auto& [key, m] : maps) out.maps.push_back(m);
    canonicalize_snapshot(out);
    return out;
}

std::optional<PlayerInventory> StrictWorld::saved_player(PlayerKey key) const {
    const auto* p = inventories.find(key);
    if (!p || p->empty()) return std::nullopt;
    return *p;
}

// Closes the tick: changes_between() and persistence_between() of the dumps
// at its two ends, from the parts that the tick touched.
void StrictWorld::publish() {
    current = headers();
    published = {};
    auto& [feed, dirty, work, gone, found] = published;
    for (auto id : contracts::level_order) {
        level(id).store.publish(header.time, published);
        const auto& before = std::as_const(previous).level(id);
        const auto& after = std::as_const(current).level(id);
        if (has_level(previous, id) != has_level(current, id) || level_changed(before, after) || level(id).store.pending_changed()) dirty.levels.push_back(id);
        if (!std::ranges::equal(before.presences, after.presences, {}, &Presence::player, &Presence::player)) {
            for (const auto& p : before.presences) gone.add(p);
            for (const auto& p : after.presences) found.add(p);
        }
    }
    feed.world = world_changed(previous, current);
    dirty.world = world_header_changed(previous, current);
    inventories.publish([&](const PlayerInventory* old, const PlayerInventory* now) {
        ++work.records;
        // The state leaves out an inventory with nothing in it.
        if (old && old->empty()) old = nullptr;
        if (now->empty()) now = nullptr;
        if (!old && !now) return;
        if (!old || !now || *old != *now) feed.world = dirty.world = true;
        else if (!same_inventory(*old, *now)) dirty.world = true;
        if (old) gone.add(*old);
        if (now) found.add(*now);
    });
    maps.publish([&](const MapData* old, const MapData* now) {
        ++work.records;
        if (!old || *old != *now) feed.world = dirty.world = true;
        if (old) gone.add(*old);
        found.add(*now);
    });
}

} // namespace circuit::runtime::detail
