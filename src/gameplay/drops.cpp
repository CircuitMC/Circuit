// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include "loot_grant.hpp"
#include "pottery.hpp"
#include "internal.hpp"
#include "statistics.hpp"
#include "mob_blocks.hpp"
#include "tripwire.hpp"
#include <circuit/gameplay/flower_pot.hpp>
#include "cake.hpp"
#include <algorithm>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/survival.hpp>
#include <array>
#include <stdexcept>
#include <string_view>

namespace circuit::gameplay::detail {
namespace {
// Items dropped by blocks wait 10 ticks before players can pick them up.
constexpr std::uint16_t block_drop_delay = 10;

// A block's drop, as both official servers place it: within 0.25 of the
// block's center on each axis (lowered by half an item's height), moving 0.2
// up and up to 0.1 sideways, all drawn from the level random in that order
// (checked against their traces).
void spawn(RuleContext& ctx, BlockPos pos, ItemStack stack, std::uint16_t pickup_delay = block_drop_delay) {
    const auto offset = [&] { return -0.25 + ctx.random_double() * 0.5; };
    const double x = static_cast<double>(pos.x) + 0.5 + offset();
    const double y = static_cast<double>(pos.y) + 0.5 + offset() - 0.125;
    const double z = static_cast<double>(pos.z) + 0.5 + offset();
    // A stack of none makes no item, after its position (loot_rolls).
    if (stack.count == 0) return;
    const double vx = ctx.random_double() * 0.2 - 0.1;
    const double vz = ctx.random_double() * 0.2 - 0.1;
    Entity e;
    e.position = {x, y, z};
    e.velocity = {vx, 0.2, vz};
    e.item().stack = stack;
    e.item().pickup_delay = pickup_delay;
    record_spawn(ctx, ctx.spawn_entity(e), e);
}

// The block's own item when a block breaks; nothing for glass, water and piston parts.
std::optional<ItemStack> own_item(BlockState s) {
    switch (s.type()) {
    case BlockType::stone: return ItemStack{items::cobblestone, 1};
    case BlockType::obsidian: return ItemStack{items::obsidian, 1};
    case BlockType::redstone_block: return ItemStack{items::redstone_block, 1};
    case BlockType::slime_block: return ItemStack{items::slime_block, 1};
    case BlockType::honey_block: return ItemStack{items::honey_block, 1};
    case BlockType::redstone_lamp: return ItemStack{items::redstone_lamp, 1};
    case BlockType::redstone_wire: return ItemStack{items::redstone, 1};
    case BlockType::lever: return ItemStack{items::lever, 1};
    case BlockType::repeater: return ItemStack{items::repeater, 1};
    case BlockType::comparator: return ItemStack{items::comparator, 1};
    case BlockType::observer: return ItemStack{items::observer, 1};
    case BlockType::piston: return ItemStack{items::piston, 1};
    case BlockType::sticky_piston: return ItemStack{items::sticky_piston, 1};
    case BlockType::hopper: return ItemStack{items::hopper, 1};
    case BlockType::chest: return ItemStack{s.variant() == 1 ? items::trapped_chest : items::chest, 1};
    case BlockType::dispenser: return ItemStack{s.variant() == 1 ? items::dropper : items::dispenser, 1};
    case BlockType::crafter: return ItemStack{items::crafter, 1};
    case BlockType::brewing_stand: return ItemStack{items::brewing_stand, 1};
    case BlockType::lectern: return ItemStack{items::lectern, 1};
    case BlockType::barrel: return ItemStack{items::barrel, 1};
    case BlockType::composter: return ItemStack{items::composter, 1};
    // Without its loot table, an ender chest drops what one does without Silk Touch.
    case BlockType::ender_chest: return ItemStack{items::obsidian, 8};
    // Without its loot table, a chiseled bookshelf drops nothing (its table
    // gives itself only with Silk Touch).
    case BlockType::chiseled_bookshelf: return std::nullopt;
    case BlockType::beacon: return ItemStack{items::beacon, 1};
    case BlockType::shulker_box: {
        const auto item = items::by_name(std::string("minecraft:") + std::string(blocks::shulker_box_names[s.variant() % 17]));
        return ItemStack{item.value_or(0), 1};
    }
    case BlockType::furnace: {
        constexpr std::array<std::uint16_t, 3> kinds{items::furnace, items::smoker, items::blast_furnace};
        return ItemStack{kinds[s.variant() % 3], 1};
    }
    case BlockType::redstone_torch: case BlockType::redstone_wall_torch: return ItemStack{items::redstone_torch, 1};
    case BlockType::button: return ItemStack{button_item(s), 1};
    case BlockType::pressure_plate: case BlockType::weighted_plate: return ItemStack{plate_item(s), 1};
    case BlockType::target: return ItemStack{items::target, 1};
    case BlockType::daylight_detector: return ItemStack{items::daylight_detector, 1};
    case BlockType::note_block: return ItemStack{items::note_block, 1};
    case BlockType::rail: return ItemStack{rail_item(s), 1};
    // A door drops from its lower half.
    case BlockType::door:
        if (upper_half(s)) return std::nullopt;
        return ItemStack{opening_item(s), 1};
    case BlockType::trapdoor: case BlockType::fence_gate: return ItemStack{opening_item(s), 1};
    default: return std::nullopt;
    }
}
// Drops of a block by its loot table, when the data packs have one the rules
// evaluate (nullopt otherwise).
std::optional<std::vector<ItemStack>> table_drops(RuleContext& ctx, BlockPos pos, BlockState s, const ItemStack& tool,
                                                   bool by_entity, DestructionDrops* cause, MineRoll* preview = nullptr) {
    const auto* data = ctx.data();
    const auto state = data ? physics::registry_state_of(s) : std::nullopt;
    const auto block = state ? registry::block_of(*state) : std::nullopt;
    const auto table = block ? data->block_loot.find(*block) : decltype(data->block_loot.end()){};
    if (!block || table == data->block_loot.end()) return std::nullopt;
    if (preview) preview->table = &table->second;
    loot::BreakContext context{registry::properties(*state), tool,
                               [&](std::uint32_t enchantment) { return data->enchantment_level ? data->enchantment_level(tool, enchantment) : 0L; },
                               nullptr, {}, by_entity};
    LevelRandom level;
    std::optional<RandomSequence> named;
    if (!table->second.sequence.empty()) {
        named = ctx.preview_random_sequence(table->second.sequence, table->second.sequence_hash);
        if (!named) {
            if (preview) return std::nullopt;
            return std::vector<ItemStack>{};
        }
        context.random = &*named;
    } else {
        level = ctx.preview_level_random();
        context.level_random = &level;
    }
    if (cause) {
        context.explosion_radius = cause->radius;
        cause->handled = true;
    }
    // The block at an offset is the one named, with the properties given.
    context.location = [&](const loot::Condition& c) {
        const auto there = physics::registry_state_of(ctx.block({pos.x + c.dx, pos.y + c.dy, pos.z + c.dz}));
        if (!there || (c.block != UINT32_MAX && registry::block_of(*there) != c.block)) return false;
        const auto props = registry::properties(*there);
        return std::ranges::all_of(c.properties, [&](const loot::Condition::Property& p) {
            return std::ranges::any_of(props, [&](const auto& kv) { return kv.first == p.name && p.exact && kv.second == *p.exact; });
        });
    };
    RewardBlock source;
    RewardContext env;
    std::string id;
    std::optional<ItemStack> box;
    std::vector<ItemStack> spilled;
    bool failed{};
    if (table->second.program) {
        const auto* be = ctx.peek_block_entity(pos);
        id = "minecraft:" + std::string(registry::game_name(*block));
        source = {id, context.properties, be != nullptr};
        env.block = &source;
        env.position = pos;
        env.dimension = ctx.dimension();
        const auto sky = ctx.sky();
        env.day_time = sky.day_time;
        env.raining = sky.raining;
        env.thundering = sky.thundering;
        env.biome = ctx.biome_at(pos);
        env.queries.components = [&, be](RewardSource from) -> std::optional<contracts::ComponentPatch> {
            if (!be || from != RewardSource::block) return {};
            if (s.is(BlockType::shulker_box) && shulker_keeps_contents(ctx)) {
                // A mine never opens or spills the source inventory. In particular
                // no exploration maps can be published during this preview.
                if (preview) {
                    if (!be->loot) {
                        auto patch = data->with_container(be->components, be->slots);
                        failed = !patch;
                        return patch;
                    }
                    if (be->valid_loot() && data->with_container_loot) {
                        auto patch = data->with_container_loot(be->components, be->loot.id(), be->loot.seed);
                        failed = !patch;
                        return patch;
                    }
                    failed = true;
                    return {};
                }
                if (!box) box = shulker_box_item(ctx, pos, s, spilled, cause && cause->keep_sealed);
                return box->components;
            }
            if (is_banner(s) && !be->saved.empty() && data->collect_banner) return data->collect_banner(be->saved);
            return be->components;
        };
        context.reward = &env;
        context.data = data;
    }
    auto drops = loot::drops(table->second, context);
    if (preview) {
        if (!drops || failed) return {};
        preview->level = level;
        preview->named = named;
        std::erase_if(*drops, [](const auto& stack) { return stack.empty(); });
        return drops;
    }
    if (!drops) return std::vector<ItemStack>{};
    if (named) ctx.random_sequence(table->second.sequence, table->second.sequence_hash) = *named;
    if (context.level_random && level.draws() != ctx.preview_level_random().draws())
        ctx.random_draws([&](LevelRandom& state) { state = level; return true; });
    drops->insert(drops->end(), spilled.begin(), spilled.end());
    return drops;
}
} // namespace

std::optional<std::vector<ItemStack>> preview_mine(RuleContext& ctx, const contracts::LootGrant::Mine& mine,
                                                    MineRoll& roll) {
    const auto state = ctx.block(mine.pos);
    // kept_data records the intact pot, even with a pickaxe. No strike,
    // harvest check, block removal or loose container drops take place.
    if (is_decorated_pot(state)) return pottery::drops(ctx, mine.pos, state);
    auto drops = table_drops(ctx, mine.pos, state, mine.tool, false, nullptr, &roll);
    if (roll.table) return drops;
    const auto name = growth::name_of(state);
    if (name == "beehive") return std::vector<ItemStack>{{items::beehive, 1}};
    if (name == "bee_nest" || name == "vault" || name == "spawner" || name == "suspicious_sand")
        return std::vector<ItemStack>{};
    return {};
}

namespace {
bool names_drop(BlockState s) {
    return (is_container(s.type()) && !s.is(BlockType::shulker_box) && !s.is(BlockType::crafter) && !s.is(BlockType::chiseled_bookshelf)) ||
           s.is(BlockType::beacon) || growth::name_of(s) == "enchanting_table";
}
bool players_head(BlockState s) {
    const auto n = growth::name_of(s);
    return n == "player_head" || n == "player_wall_head";
}

// Fixed stacks from crops_dark, attached_support and attached_grounds.
// Leave other ages and random harvests to the block loot tables.
std::optional<ItemStack> plant_drop(BlockState s, std::string_view name) {
    if (name == "cocoa") {
        const auto age = growth::value_of(s, "age");
        if (age == "1") return ItemStack{items::cocoa_beans, 1};
        if (age == "2") return ItemStack{items::cocoa_beans, 3};
    }
    if (name == "pitcher_crop" && growth::value_of(s, "half") == "lower") {
        const auto age = growth::value_of(s, "age");
        if (age == "0" || age == "1") return ItemStack{items::pitcher_pod, 1};
    }
    if (name == "pitcher_plant" && growth::value_of(s, "half") == "lower") return ItemStack{items::pitcher_plant, 1};
    if (name == "potatoes" && growth::value_of(s, "age") == "2") return ItemStack{items::potato, 1};
    if (name == "beetroots" && growth::value_of(s, "age") == "1") return ItemStack{items::beetroot_seeds, 1};
    if (name == "torchflower_crop" && growth::value_of(s, "age") == "1") return ItemStack{items::torchflower_seeds, 1};
    return std::nullopt;
}
} // namespace

// Whether what this block drops has the name of the block entity, as most
// containers do (clicking_keepsakes; a crafter does not).
bool keeps_name(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (!growth::live(ctx) || !(names_drop(s) || players_head(s))) return false;
    const auto* be = ctx.peek_block_entity(pos);
    return be && !be->components.empty();
}

static std::vector<ItemStack> plain_drops(RuleContext&, BlockPos, BlockState, const ItemStack&, bool, bool, DestructionDrops*);

std::vector<ItemStack> block_drops(RuleContext& ctx, BlockPos pos, BlockState destroyed, const ItemStack& tool, bool exploded,
                                   bool by_entity, DestructionDrops* cause) {
    auto out = plain_drops(ctx, pos, destroyed, tool, exploded, by_entity, cause);
    const auto* data = ctx.data();
    if (out.size() == 1 && keeps_name(ctx, pos, destroyed) && data && data->with_component_from) {
        // A loaded container table chooses its own components. The plain
        // head and enchanting table still have separate keepsake rules.
        if (const auto block = physics::registry_state_of(destroyed).and_then(registry::block_of)) {
            const auto table = data->block_loot.find(*block);
            if (table != data->block_loot.end() && (table->second.program || is_container(destroyed.type()) ||
                out.front().item != (players_head(destroyed) ? items::player_head : items::enchanting_table))) return out;
        }
        for (const auto* kept : {"custom_name", "profile", "note_block_sound"}) {
            if (auto next = data->with_component_from(out.front().components, ctx.peek_block_entity(pos)->components, kept))
                out.front().components = std::move(*next);
            if (!players_head(destroyed)) break;
        }
    }
    return out;
}

static std::vector<ItemStack> plain_drops(RuleContext& ctx, BlockPos pos, BlockState destroyed, const ItemStack& tool, bool exploded,
                                          bool by_entity, DestructionDrops* cause) {
    // Wheat drops by its loot table when the data packs give one.
    if (destroyed.is(BlockType::wheat))
        if (auto drops = table_drops(ctx, pos, destroyed, tool, by_entity, cause)) return std::move(*drops);
    if (destroyed.is(BlockType::wheat)) {
        std::vector<ItemStack> out;
        if (destroyed.level() >= 7) out.push_back({items::wheat, 1});
        out.push_back({items::wheat_seeds, 1});
        return out;
    }
    // Called after the survival break, or before an explosion removes
    // the cell. A bare hand can release a silverfish even without a tool.
    if (destroyed.is(BlockType::other) && ctx.bundle().rules->id == contracts::portal_rules &&
        release_silverfish(ctx, pos, destroyed, tool, exploded)) return {};
    // An explosion needs no tool (stone gives cobblestone), and neither does
    // water, a piston or a lost support (random_cells_a).
    const bool mined = by_entity || !tool.empty() || ctx.bundle().rules->id != contracts::portal_rules;
    if (!exploded && mined && !harvests(destroyed, tool, ctx.data())) return {};
    if (destroyed.is(BlockType::other)) {
        if (ctx.bundle().rules->id == contracts::portal_rules && brushable(destroyed)) return {};
        if (ctx.bundle().rules->id == contracts::portal_rules && is_banner(destroyed)) {
            if (!ctx.game_rule("doTileDrops")) return {};
            if (auto drops = table_drops(ctx, pos, destroyed, tool, by_entity, cause)) return std::move(*drops);
            const auto dye = banner_block(destroyed);
            if (!dye) return {};
            const auto item = items::by_name("minecraft:" + std::string(banner_color(*dye)) + "_banner");
            if (!item) return {};
            ItemStack result{*item, 1};
            const auto* be = ctx.peek_block_entity(pos);
            if (const auto* data = ctx.data(); be && !be->saved.empty() && data && data->collect_banner)
                if (auto patch = data->collect_banner(be->saved)) result.components = std::move(*patch);
            return {std::move(result)};
        }
        if (ctx.bundle().rules->id == contracts::portal_rules && is_decorated_pot(destroyed))
            return pottery::drops(ctx, pos, destroyed);
        const auto candles = ctx.bundle().rules->id == contracts::portal_rules ? cake::candles(destroyed) : std::nullopt;
        if (candles && !ctx.game_rule("doTileDrops")) return {};
        if (auto drops = table_drops(ctx, pos, destroyed, tool, by_entity, cause)) return std::move(*drops);
        if (candles) return {*candles};
        if (ctx.bundle().rules->id == contracts::portal_rules && ctx.game_rule("doTileDrops")) {
            if (hooks::strand(destroyed)) return {{items::string, 1}};
            if (hooks::hook(destroyed)) return {{items::tripwire_hook, 1}};
            if (const auto id = registry::block_of(destroyed.registry_state())) {
                const auto name = registry::game_name(*id);
                if (!exploded)
                    if (const auto plant = plant_drop(destroyed, name)) return {*plant};
                if (name.ends_with("_hanging_sign")) {
                    auto item = std::string("minecraft:") + std::string(name);
                    if (const auto at = item.find("wall_"); at != std::string::npos) item.erase(at, 5);
                    if (auto id = items::by_name(item)) return {{*id, 1}};
                }
                if (name == "scaffolding") return {{items::scaffolding, 1}};
                if (name == "bell") return {{items::bell, 1}};
                if (name == "conduit") return {{items::conduit, 1}};
                if (name == "sponge") return {{items::sponge, 1}};
                if (name == "wet_sponge") return {{items::wet_sponge, 1}};
            }
        }
        if (ctx.bundle().rules->id == contracts::portal_rules)
            if (const auto plant = flower_pot::contents(destroyed)) {
                if (!ctx.game_rule("doTileDrops")) return {};
                std::vector<ItemStack> result{{items::flower_pot, 1}};
                if (*plant) result.push_back({*plant, 1});
                return result;
            }
        // Without a table the rules evaluate (no data packs, or one they do not
        // compile yet), blocks that need support drop as their rules say.
        if (const auto own = supported_drop(destroyed)) return {*own};
        return {};
    }
    // Modeled blocks have a registry state too. A successful empty roll
    // (glass without Silk Touch, for example) is the entire drop.
    if (auto drops = table_drops(ctx, pos, destroyed, tool, by_entity, cause)) return std::move(*drops);
    // A beacon drops itself with its name: its loot table copies the block
    // entity's custom_name alone (the official data packs); without them it
    // keeps every component the block entity holds.
    if (destroyed.is(BlockType::beacon)) {
        ItemStack beacon{items::beacon, 1};
        if (const auto* be = ctx.peek_block_entity(pos); be && !be->components.empty()) {
            const auto* data = ctx.data();
            if (!data || !data->with_component_from) beacon.components = be->components;
            else if (auto name = data->with_component_from({}, be->components, "custom_name")) beacon.components = std::move(*name);
        }
        return {beacon};
    }
    // A shulker box drops one of itself that keeps its contents and name
    // (shulker_boxes, client/shulker).
    if (destroyed.is(BlockType::shulker_box) && shulker_keeps_contents(ctx)) {
        std::vector<ItemStack> out;
        auto box = shulker_box_item(ctx, pos, destroyed, out, cause && cause->keep_sealed);
        out.insert(out.begin(), std::move(box));
        return out;
    }
    // A composter with bone meal ready drops it after itself (composter_break).
    if (composter_ready(destroyed)) return {{items::composter, 1}, {items::bone_meal, 1}};
    if (const auto item = own_item(destroyed)) return {*item};
    return {};
}

void pop_resource(RuleContext& ctx, BlockPos pos, ItemStack stack) { spawn(ctx, pos, std::move(stack)); }

// A destroyed block's drops.
void drop_items(RuleContext& ctx, BlockPos pos, BlockState destroyed, ItemStack tool, bool by_entity) {
    for (auto& d : block_drops(ctx, pos, destroyed, tool, false, by_entity)) spawn(ctx, pos, std::move(d));
}

// These recordings cover support loss only. Pistons and water can also
// break a block without a tool. Always defer to a compiled loot table,
// including when its roll gives nothing.
void growth::drop_unsupported(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto id = registry::block_of(s.registry_state());
    const auto* data = ctx.data();
    if (!id || !live(ctx) || (data && data->block_loot.contains(*id)) || !ctx.game_rule("doTileDrops") || !harvests(s, {}, data))
        return drop_items(ctx, pos, s);
    const auto name = registry::game_name(*id);
    // attached_support, pale_carpet_walls and vine_hosts.
    if (name == "pale_moss_carpet") {
        if (value_of(s, "bottom") == "true") spawn(ctx, pos, {items::pale_moss_carpet, 1});
    } else if (name == "resin_clump") {
        const auto faces = std::ranges::count_if(registry::properties(s.registry_state()), [](const auto& p) {
            return p.first != "waterlogged" && p.second == "true";
        });
        if (faces == 1) spawn(ctx, pos, {items::resin_clump, 1});
    } else if (name == "cactus_flower") {
        spawn(ctx, pos, {items::cactus_flower, 1});
    } else if (name == "leaf_litter") {
        const auto amount = value_of(s, "segment_amount");
        if (amount == "1") spawn(ctx, pos, {items::leaf_litter, 1});
        if (amount == "2") spawn(ctx, pos, {items::leaf_litter, 2});
    } else drop_items(ctx, pos, s);
}

void drop_without_tool(RuleContext& ctx, BlockPos pos, BlockState destroyed) {
    DestructionDrops cause{.keep_sealed = true};
    for (auto& d : block_drops(ctx, pos, destroyed, {}, true, false, &cause)) spawn(ctx, pos, std::move(d));
}

void drop_experience(RuleContext& ctx, BlockPos pos, BlockState destroyed, const ItemStack& tool) {
    // minecraft.wiki "Experience": ores and the sculk family give a uniform
    // amount (one draw of the level random), sculk and its catalyst,
    // sensors and shrieker a constant one, a spawner 15 and two draws of 15;
    // checked against both official servers' traces of mined ores.
    if (!destroyed.is(BlockType::other)) return;
    const auto block = registry::block_of(destroyed.registry_state());
    if (!block) return;
    const auto name = registry::game_name(*block);
    struct Range {
        std::string_view block;
        std::int32_t low, high;
    };
    if (name == "creaking_heart") {
        if (ctx.bundle().rules->id != contracts::portal_rules) return;
        const auto props = registry::properties(destroyed.registry_state());
        if (!std::ranges::any_of(props,[](const auto& p){return p.first == "natural" && p.second == "true";})) return;
    }
    static constexpr std::array<Range, 19> ranges{{
        {"creaking_heart",20,24},
        {"coal_ore", 0, 2}, {"deepslate_coal_ore", 0, 2}, {"diamond_ore", 3, 7}, {"deepslate_diamond_ore", 3, 7},
        {"emerald_ore", 3, 7}, {"deepslate_emerald_ore", 3, 7}, {"lapis_ore", 2, 5}, {"deepslate_lapis_ore", 2, 5},
        {"redstone_ore", 1, 5}, {"deepslate_redstone_ore", 1, 5}, {"nether_quartz_ore", 2, 5}, {"nether_gold_ore", 0, 1},
        {"sculk", 1, 1}, {"sculk_catalyst", 5, 5}, {"sculk_sensor", 5, 5}, {"calibrated_sculk_sensor", 5, 5},
        {"sculk_shrieker", 5, 5}, {"spawner", 15, 43}}};
    const auto it = std::ranges::find(ranges, name, &Range::block);
    if (it == ranges.end()) return;
    std::int32_t amount = it->low;
    if (it->block == "spawner") {
        amount = 15 + ctx.random_int(15);
        amount += ctx.random_int(15);
    } else if (it->high > it->low) {
        amount = it->low + ctx.random_int(it->high - it->low + 1);
    }
    // Silk Touch sets it to 0 (an enchantment's block_experience effect).
    if (const auto* data = ctx.data(); data && data->enchantment_level && !tool.empty())
        for (const auto& [enchantment, value] : data->block_experience_set)
            if (data->enchantment_level(tool, enchantment) > 0) amount = static_cast<std::int32_t>(value);
    if (amount > 0) award_experience(ctx, {pos.x + 0.5, pos.y + 0.5, pos.z + 0.5}, amount);
}

void drop_contents(RuleContext& ctx, BlockPos pos, const std::vector<ItemStack>& slots) {
    // As both official servers scatter a removed chest (fitted to their
    // traces, every value exact): each slot, empty or not, draws a point in
    // the cell, 0.125 to 0.875 across and 0 to 0.75 up; its stack leaves in
    // parts of 10 to 30 items. Each part draws the velocity every new item
    // draws (as a block drop's), then gets a velocity around (0, 0.2, 0) that
    // differs from it by the difference of two draws times a spread on each
    // axis. The spread is the only double that gives every recorded velocity
    // exactly. Parts can be picked up at once.
    constexpr double spread = 0.11485000171139836;
    const auto triangle = [&](double mode) {
        const double a = ctx.random_double();
        const double b = ctx.random_double();
        return mode + spread * (a - b);
    };
    for (const auto& slot : slots) {
        const double x = static_cast<double>(pos.x) + ctx.random_double() * 0.75 + 0.125;
        const double y = static_cast<double>(pos.y) + ctx.random_double() * 0.75;
        const double z = static_cast<double>(pos.z) + ctx.random_double() * 0.75 + 0.125;
        auto rest = slot;
        while (!rest.empty()) {
            const auto part = static_cast<std::uint8_t>(std::min<std::int32_t>(rest.count, ctx.random_int(21) + 10));
            Entity e;
            e.position = {x, y, z};
            e.item().stack = rest;
            e.item().stack.count = part;
            rest.count = static_cast<std::uint8_t>(rest.count - part);
            (void)ctx.random_double(); // the new item's own velocity, replaced below
            (void)ctx.random_double();
            const double vx = triangle(0.0);
            const double vy = triangle(0.2);
            const double vz = triangle(0.0);
            e.velocity = {vx, vy, vz};
            record_spawn(ctx, ctx.spawn_entity(e), e);
        }
    }
}

bool holds_drops(RuleContext& ctx, contracts::Vec3 at) {
    if (!contracts::within_border(at)) return false;
    const auto column = contracts::chunk_of(contracts::block_of(at));
    // Above the ceiling and below the floor the items drop too. The rule
    // sets before v15 lose them there.
    if (ctx.bundle().rules->id != contracts::portal_rules)
        return ctx.chunk_generation(column).has_value() && ctx.world().contains_position_y(at.y);
    return ctx.chunk_generation(column).has_value() || ctx.hold_drops(column);
}

void spawn_dropped(RuleContext& ctx, BlockPos cell, contracts::Vec3 position, contracts::Vec3 velocity, ItemStack stack,
                   std::uint16_t pickup_delay, contracts::PlayerKey thrower) {
    (void)cell;
    Entity e;
    e.position = position;
    e.velocity = velocity;
    e.item().stack = stack;
    e.item().pickup_delay = pickup_delay;
    if (thrower != contracts::PlayerKey{} && ctx.bundle().rules->id == contracts::portal_rules &&
        !e.set_item_thrower(entity::Uuid{thrower.hi, thrower.lo}))
        throw std::logic_error("invalid item thrower");
    record_spawn(ctx, ctx.spawn_entity(e), e);
    // Only an intentional throw carries the thrower. Death, container
    // overflow and other automatic drops have no such statistic.
    if (thrower != contracts::PlayerKey{} && ctx.bundle().rules->id == contracts::portal_rules) {
        auto& inv = ctx.player(thrower);
        statistics::item(ctx, inv, statistics::dropped, stack.item, stack.count);
        statistics::award(ctx, inv, "minecraft:drop");
    }
}

void record_spawn(RuleContext& ctx, EntityId id, const Entity& e) {
    const auto cell = contracts::block_of(e.position);
    ctx.record(TraceKind::entity_spawned, cell, id.value, entity_payload(e), static_cast<std::uint64_t>(e.kind));
    ctx.record(TraceKind::entity_spawn_position, cell, contracts::double_bits(e.position.x), contracts::double_bits(e.position.y),
               contracts::double_bits(e.position.z));
    ctx.record(TraceKind::entity_spawn_velocity, cell, contracts::double_bits(e.velocity.x), contracts::double_bits(e.velocity.y),
               contracts::double_bits(e.velocity.z));
}

} // namespace circuit::gameplay::detail
