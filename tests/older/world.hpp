// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// A random world under a rule set before v15: what a number stands for never
// changes, and every tick leaves one line of hashes. Two sources build this
// file (tools/older_rules.py), so it uses only what both declare.
#include "../oracle/oracle_engine.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cxxabi.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <typeinfo>

namespace circuit::test::older {
using Level = DimensionId;
constexpr int floor_y = 63, reach = 6; // the worlds lie around the corner of four chunks

inline BlockPos neighbor(BlockPos p, Direction d) {
    const auto by = offset(d);
    return {p.x + by.dx, p.y + by.dy, p.z + by.dz};
}
inline std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h * 0x100000001b3ULL;
}
inline std::uint64_t hash(std::span<const std::byte> bytes) {
    std::uint64_t h = bytes.size();
    for (const auto b : bytes) h = (h ^ std::to_integer<std::uint64_t>(b)) * 0x100000001b3ULL;
    return h;
}
inline std::string command_name(const CommandBody& body) {
    return circuit::contracts::visit([](const auto& b) {
        int status{};
        char* text = abi::__cxa_demangle(typeid(b).name(), nullptr, nullptr, &status);
        std::string out = text ? text : typeid(b).name();
        std::free(text);
        return out.substr(out.rfind(':') + 1);
    }, body);
}

struct Options {
    std::filesystem::path folder;
    int ticks{100};
    bool oracle{}, write_saves{}, read_saves{}, cover{true};
    int state_at{-1}, trace_at{-1};
    int scene{-1}; // this one in every world
    std::filesystem::path state_file;
    std::shared_ptr<const GameData> (*data)(const VersionBundle&){}; // the packs of a release
};

enum Scene { soup, pistons, wires, rails, hoppers, fluids, fire, falling, growth, doors, blasts, portals, machines, creatures, people, sculk, travel, scene_count };
constexpr std::array<std::string_view, scene_count> scene_names{"soup", "pistons", "wires", "rails", "hoppers", "fluids", "fire", "falling",
    "growth", "doors", "blasts", "portals", "machines", "creatures", "people", "sculk", "travel"};

using Names = std::vector<std::string_view>;
inline const Names& palette(int scene) {
    static const std::array<Names, scene_count> all{{
        {}, // soup: every block
        {"piston", "sticky_piston", "slime_block", "honey_block", "stone", "redstone_block", "observer", "obsidian", "white_glazed_terracotta", "sand",
         "chest", "rail", "powered_rail", "torch", "redstone_wire", "lever", "stone_button", "oak_slab", "glass", "red_carpet", "cactus", "melon", "note_block",
         "oak_leaves", "gravel", "scaffolding", "pointed_dripstone", "oak_trapdoor", "iron_trapdoor", "target", "redstone_lamp", "water", "bell", "lantern",
         "iron_chain", "chain", "anvil", "dragon_egg", "shulker_box", "oak_fence", "cobblestone_wall", "copper_bulb", "detector_rail", "moving_piston"},
        {"redstone_wire", "redstone_wire", "redstone_wire", "repeater", "comparator", "redstone_torch", "redstone_wall_torch", "redstone_lamp", "redstone_block",
         "lever", "stone_button", "oak_button", "stone_pressure_plate", "oak_pressure_plate", "light_weighted_pressure_plate", "observer", "target",
         "copper_bulb", "oxidized_copper_bulb", "waxed_copper_bulb", "stone", "glass", "chest", "hopper", "dispenser", "dropper", "piston", "sticky_piston",
         "note_block", "iron_door", "iron_trapdoor", "powered_rail", "daylight_detector", "trapped_chest", "oak_slab", "stone_stairs", "tripwire_hook", "tripwire",
         "composter", "cauldron", "water_cauldron", "cake", "jukebox", "lectern", "crafter", "lightning_rod", "barrel", "furnace", "sea_lantern"},
        {"rail", "rail", "powered_rail", "powered_rail", "detector_rail", "activator_rail", "redstone_block", "redstone_torch", "redstone_wire", "stone", "lever",
         "comparator", "sand", "piston", "hopper", "oak_slab", "glass"},
        {"hopper", "hopper", "hopper", "chest", "trapped_chest", "barrel", "dropper", "dispenser", "furnace", "blast_furnace", "smoker", "brewing_stand", "composter",
         "comparator", "redstone_wire", "redstone_block", "lever", "shulker_box", "crafter", "chiseled_bookshelf", "decorated_pot", "jukebox", "stone", "ender_chest",
         "stone_button", "observer", "repeater", "redstone_torch", "beehive"},
        {"water", "water", "lava", "stone", "ice", "sponge", "oak_slab", "oak_fence", "oak_stairs", "kelp", "kelp_plant", "seagrass", "tall_seagrass", "sea_pickle",
         "bubble_column", "soul_sand", "magma_block", "sand", "ladder", "oak_sign", "torch", "redstone_wire", "rail", "white_concrete_powder", "basalt", "blue_ice", "soul_soil", "cobweb", "oak_door",
         "sugar_cane", "lily_pad", "farmland", "hopper", "oak_trapdoor", "cauldron", "packed_ice", "obsidian", "brain_coral", "tube_coral_block", "brain_coral_fan", "conduit", "snow", "mangrove_roots", "copper_grate"},
        {"fire", "fire", "soul_fire", "netherrack", "oak_planks", "oak_leaves", "white_wool", "tnt", "lava", "hay_block", "coal_block", "bookshelf", "vine", "short_grass",
         "oak_log", "campfire", "soul_sand", "stone", "water", "ice", "oak_fence", "dead_bush", "scaffolding", "target", "white_carpet", "bamboo", "candle"},
        {"sand", "gravel", "red_sand", "anvil", "chipped_anvil", "white_concrete_powder", "dragon_egg", "pointed_dripstone", "dripstone_block", "scaffolding", "torch", "oak_slab", "water",
         "stone", "cobweb", "snow", "suspicious_sand", "suspicious_gravel", "soul_sand", "lava", "glass", "oak_fence", "redstone_wire", "hanging_roots", "lantern", "piston", "redstone_block", "pale_hanging_moss"},
        {"farmland", "wheat", "carrots", "potatoes", "beetroots", "melon_stem", "pumpkin_stem", "attached_melon_stem", "cocoa", "jungle_log", "sugar_cane", "cactus", "bamboo", "bamboo_sapling",
         "oak_sapling", "birch_sapling", "spruce_sapling", "cherry_sapling", "mangrove_propagule", "pale_oak_sapling", "oak_leaves", "azalea", "grass_block", "dirt", "mycelium", "podzol", "vine", "cave_vines", "twisting_vines", "weeping_vines",
         "kelp", "ice", "frosted_ice", "snow", "snow_block", "sweet_berry_bush", "nether_wart", "chorus_flower", "chorus_plant", "end_stone", "brown_mushroom", "red_mushroom", "moss_block", "rooted_dirt",
         "copper_block", "exposed_copper", "cut_copper_stairs", "copper_door", "copper_trapdoor", "copper_grate", "copper_bulb", "budding_amethyst", "small_amethyst_bud", "pointed_dripstone", "cauldron", "water", "turtle_egg",
         "sniffer_egg", "torchflower_crop", "pitcher_crop", "sculk_vein", "soul_sand", "crimson_nylium", "warped_nylium", "crimson_fungus", "netherrack", "sea_pickle", "seagrass", "glow_lichen", "pink_petals", "wildflowers", "leaf_litter",
         "pale_moss_block", "pale_moss_carpet", "creaking_heart", "pale_oak_log", "big_dripleaf", "small_dripleaf", "mud", "clay", "magma_block", "red_mushroom_block", "firefly_bush", "bush", "cactus_flower", "short_dry_grass", "eyeblossom", "open_eyeblossom", "closed_eyeblossom", "oak_log", "redstone_ore"},
        {"oak_door", "iron_door", "copper_door", "oak_trapdoor", "iron_trapdoor", "oak_fence_gate", "oak_button", "stone_button", "lever", "oak_pressure_plate", "stone_pressure_plate", "heavy_weighted_pressure_plate",
         "tripwire", "tripwire_hook", "bell", "note_block", "stone", "redstone_wire", "redstone_block", "white_bed", "ladder", "oak_sign", "oak_wall_sign", "oak_hanging_sign", "white_banner", "torch", "wall_torch", "lantern", "flower_pot", "potted_cactus",
         "candle", "sea_pickle", "cake", "candle_cake", "item_frame", "oak_fence", "cobblestone_wall", "glass_pane", "iron_bars", "oak_stairs", "red_carpet", "skeleton_skull", "white_wall_banner", "end_rod", "amethyst_cluster", "lightning_rod", "big_dripleaf"},
        {"tnt", "tnt", "stone", "sand", "redstone_block", "redstone_torch", "lever", "fire", "obsidian", "water", "glass", "chest", "oak_planks", "hopper", "dispenser", "rail", "anvil", "respawn_anchor", "white_bed", "dirt", "oak_leaves", "slime_block", "piston", "decorated_pot", "redstone_wire", "stone_button"},
        {"obsidian", "obsidian", "nether_portal", "end_portal", "end_portal_frame", "end_gateway", "fire", "stone", "water", "lava", "sand", "crying_obsidian", "soul_sand", "rail", "redstone_block"},
        {"furnace", "blast_furnace", "smoker", "brewing_stand", "campfire", "soul_campfire", "composter", "crafter", "jukebox", "lectern", "chiseled_bookshelf", "beehive", "bee_nest", "cauldron", "water_cauldron", "lava_cauldron", "powder_snow_cauldron",
         "spawner", "beacon", "conduit", "bell", "enchanting_table", "ender_chest", "crafting_table", "stonecutter", "loom", "cartography_table", "smithing_table", "grindstone", "anvil", "respawn_anchor", "lodestone", "daylight_detector",
         "iron_block", "redstone_block", "comparator", "redstone_wire", "hopper", "dispenser", "dropper", "command_block", "structure_block", "jigsaw", "trial_spawner", "vault", "pointed_dripstone", "lava", "fire", "water", "bookshelf", "decorated_pot", "dragon_egg", "flower_pot", "oak_sign",
         "carved_pumpkin", "pumpkin", "wither_skeleton_skull", "copper_golem_statue", "barrel", "shulker_box", "chest", "trapped_chest"},
        {"grass_block", "stone", "oak_fence", "water", "lava", "farmland", "wheat", "powder_snow", "cactus", "sweet_berry_bush", "magma_block", "campfire", "oak_pressure_plate", "tripwire", "slime_block", "honey_block", "cobweb", "soul_sand", "ice", "bubble_column", "ladder",
         "white_bed", "oak_slab", "hopper", "oak_door", "detector_rail", "nether_portal", "fire", "turtle_egg", "sand", "wither_rose", "hay_block"},
        {"chest", "crafting_table", "furnace", "oak_door", "lever", "stone_button", "white_bed", "cake", "bell", "note_block", "farmland", "grass_block", "water", "lava", "cauldron", "water_cauldron", "composter", "jukebox", "flower_pot", "oak_log", "pumpkin", "tnt", "obsidian", "sand", "torch", "oak_sign",
         "repeater", "comparator", "oak_fence_gate", "respawn_anchor", "campfire", "candle", "beehive", "cactus", "ladder", "honey_block", "slime_block", "cobweb", "oak_pressure_plate", "tripwire", "detector_rail", "rail", "barrel", "dispenser", "decorated_pot", "chiseled_bookshelf", "lectern", "enchanting_table", "anvil", "dragon_egg", "nether_portal", "powder_snow", "sweet_berry_bush"},
        {"sculk_sensor", "calibrated_sculk_sensor", "sculk_shrieker", "sculk_catalyst", "sculk", "sculk_vein", "redstone_wire", "redstone_lamp", "comparator", "piston", "white_wool", "white_carpet", "note_block", "lever", "water", "stone", "amethyst_block", "hopper", "dispenser", "oak_door", "redstone_block"},
        {"rail", "rail", "powered_rail", "detector_rail", "activator_rail", "white_bed", "red_bed", "respawn_anchor", "stone", "water", "ice", "packed_ice", "blue_ice", "redstone_block", "lever", "oak_fence", "oak_slab",
         "nether_portal", "slime_block", "honey_block", "soul_sand", "cobweb", "ladder", "oak_trapdoor", "glass", "hopper", "lily_pad", "powder_snow"}
    }};
    return all[static_cast<std::size_t>(scene)];
}

class World {
public:
    World(int number, const Options& options, std::ostream& out) : options_(options), number_(number), out_(out), random_(static_cast<unsigned>(number) * 2654435761U + 17U) {
        constexpr std::array versions{"java-1.21.4", "java-1.21.8"};
        constexpr std::array rules{std::string_view{}, identity_rules, player_rules, player_rules};
        const auto* version = versions[static_cast<std::size_t>(number % 2)];
        const auto set = rules[static_cast<std::size_t>(number / 2 % 4)];
        bundle_ = set.empty() ? *BundleRegistry::select_for_simulation(version) : *BundleRegistry::select_for_replay(version, set);
        players_ = has_player_rules(bundle_->rules->id);
        scene_ = options.scene >= 0 ? options.scene % scene_count : number / 8 % scene_count;
        with_data_ = below(3) != 0;
        engine_options_.data = with_data_ && options_.data ? options_.data(*bundle_) : nullptr;
        with_data_ = engine_options_.data != nullptr;
        if (below(2)) engine_options_.chunk_lifecycle = circuit::runtime::ChunkLifecycle::live;
        if (below(4)) engine_options_.overworld_floor_y = floor_y;
        out_ << std::format("world {} {} {} {} {}\n", number, version, set.empty() ? "first" : set, scene_names[static_cast<std::size_t>(scene_)], with_data_ ? "packs" : "bare");
        WorldDump fresh;
        fresh.next_entity_id = 1;
        if (persistent_rules(bundle_->rules->id)) fresh.entity_namespace = circuit::entity::Uuid{27, static_cast<std::uint64_t>(51 + number)};
        open(fresh);
    }
    void run() {
        begin();
        for (int i = 0; i < options_.ticks; ++i) {
            for (const auto user : {first, second})
                if (const auto* self = avatar(user); self && self->living.dead && below(3) == 0) add(PlayerRespawn{user, {.5, floor_y + 1., .5}}, self->dimension);
            if (i && below(45) == 0) reopen();
            for (int n = below(4); n > 0; --n) act();
            if (below(3) == 0) machine_step();
            tick();
        }
        if (!options_.cover) return;
        for (const auto& [name, count] : seen_) out_ << "cover " << name << ' ' << count << '\n';
        out_ << "end\n";
    }

private:
    int below(int n) { return static_cast<int>(random_() % static_cast<unsigned>(n)); }
    bool one_in(int n) { return below(n) == 0; }
    double part() { return below(1024) / 1024.0; }
    template <class T> const auto& any(const T& list) { return list[static_cast<std::size_t>(below(static_cast<int>(list.size())))]; }

    void open(const WorldDump& state) {
        engine_ = (options_.oracle ? circuit::oracle::oracle_engine_factory() : circuit::runtime::strict_engine_factory())(*bundle_, 7, engine_options_, &state);
        now_ = engine_->dump();
    }
    std::filesystem::path save_name() const { return options_.folder / std::format("{}.{}.save", number_, now_.time); }
    void reopen() {
        std::vector<std::byte> bytes;
        if (options_.read_saves && std::filesystem::exists(save_name())) {
            std::ifstream in(save_name(), std::ios::binary);
            const std::string text{std::istreambuf_iterator<char>(in), {}};
            bytes.assign(reinterpret_cast<const std::byte*>(text.data()), reinterpret_cast<const std::byte*>(text.data()) + text.size());
        } else {
            bytes = circuit::storage::encode_checkpoint({std::string(bundle_->id), std::string(bundle_->rules->id), 7, now_, {}});
            if (options_.write_saves) std::ofstream(save_name(), std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
        const auto back = circuit::storage::decode_checkpoint(bytes);
        if (!back) throw std::runtime_error("a save does not open: " + back.error());
        if (!(back->state == now_)) throw std::runtime_error("a save differs: " + first_difference(now_, back->state).substr(0, 400));
        open(back->state);
        out_ << std::format("reopened {} {:x}\n", now_.time, digest(now_));
        ++seen_["save opened"];
    }

    void add(CommandBody body, Level level = Level::overworld) {
        Command command{admission_ + 1, std::move(body), level};
        if (!circuit::contracts::supports_extension(command, bundle_->rules->id, bundle_->id)) {
            ++seen_["unsupported " + command_name(command.body)];
            return;
        }
        ++admission_;
        input_.push_back(std::move(command));
    }
    void tick() {
        for (const auto& c : input_) ++seen_["command " + command_name(c.body)];
        std::string what;
        for (const auto& c : input_) {
            what += ' ' + command_name(c.body);
            if (const auto* set = circuit::contracts::get_if<SetBlock>(&c.body)) {
                const auto state = BlockState::decode(set->state);
                what += state ? "(" + block_notation(*state).substr(10) + ")" : "(?)";
            }
        }
        const auto input = hash(circuit::contracts::encode_tick_input({engine_->dump().time, input_}));
        const auto batch = std::exchange(input_, {});
        engine_->advance(batch);
        now_ = engine_->dump();
        std::uint64_t trace = 1;
        for (const auto& e : engine_->trace()) {
            for (const auto value : {static_cast<std::uint64_t>(e.kind), e.a, e.b, e.c, static_cast<std::uint64_t>(e.dimension),
                                     static_cast<std::uint64_t>(static_cast<std::int64_t>(e.pos.x)), static_cast<std::uint64_t>(static_cast<std::int64_t>(e.pos.y)),
                                     static_cast<std::uint64_t>(static_cast<std::int64_t>(e.pos.z))}) trace = mix(trace, value);
            ++seen_[std::format("trace {}", static_cast<int>(e.kind))];
        }
        std::string refused;
        for (const auto& e : of_kind(engine_->events(), TraceKind::command_rejected)) {
            refused += std::format("{}/{} ", e.a, e.b);
            for (const auto& c : batch)
                if (c.admission == e.a) ++seen_[std::format("refused {}/{}", command_name(c.body), e.b)];
        }
        for (const auto& level : now_.levels) {
            for (const auto& [at, raw] : level.blocks) ++raws_[raw];
            for (const auto& e : level.entities)
                ++seen_["entity " + std::string(entity_kind_name(e.kind))];
        }
        for (const auto& [raw, count] : std::exchange(raws_, {})) {
            auto& name = names_[raw];
            if (name.empty()) {
                const auto state = BlockState::decode(raw);
                name = state ? block_notation(*state) : std::format("raw {}", raw);
                name = "block " + name.substr(0, name.find('['));
            }
            ++seen_[name];
        }
        out_ << std::format("{} input {:x} state {:x} trace {:x} refused {}|{}\n", now_.time, input, digest(now_), trace, refused, what);
        out_.flush();
        if (options_.trace_at == static_cast<int>(now_.time))
            for (const auto& e : engine_->trace())
                out_ << std::format("  {} at {} {} {} level {}: {} {} {}\n", static_cast<int>(e.kind), e.pos.x, e.pos.y, e.pos.z, static_cast<int>(e.dimension), e.a, e.b, e.c);
        if (options_.state_at == static_cast<int>(now_.time)) {
            const auto bytes = circuit::storage::encode_checkpoint({std::string(bundle_->id), std::string(bundle_->rules->id), 7, now_, {}});
            std::ofstream(options_.state_file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
    }

    // ---- blocks ----
    std::optional<std::uint32_t> block_id(std::string_view name) const { return registry::find_block(bundle_->schema.content_release, name); }
    static BlockState of_registry(std::uint32_t raw) {
        if (const auto modeled = physics::modeled_state_of(raw)) return *modeled;
        return BlockState::registered(raw);
    }
    BlockState state_of(std::uint32_t block, bool usual) {
        const auto info = registry::block(block);
        return of_registry(usual ? info.default_state : info.first_state + static_cast<std::uint32_t>(below(static_cast<int>(info.state_count))));
    }
    BlockState some_state(int scene) {
        if (scene == soup) {
            for (;;) {
                const auto block = static_cast<std::uint32_t>(below(static_cast<int>(registry::block_count())));
                if (block_id(registry::game_name(block)) == block) return state_of(block, below(3) != 0);
            }
        }
        for (;;)
            if (const auto block = block_id(any(palette(scene)))) return state_of(*block, below(3) == 0);
    }
    BlockState with(std::string_view name, std::vector<registry::Property> properties = {}) const {
        const auto block = block_id(name);
        const auto raw = block ? registry::state_of(*block, properties) : std::nullopt;
        return raw ? of_registry(*raw) : blocks::air();
    }
    BlockPos some_cell() {
        if (!touched_.empty() && below(3)) {
            const auto p = any(touched_);
            return one_in(2) ? p : neighbor(p, static_cast<Direction>(below(6)));
        }
        return {below(2 * reach) - reach, floor_y + 1 + below(below(3) ? 3 : 8), below(2 * reach) - reach};
    }
    // A block that is there, mostly one that somebody put there.
    BlockPos some_block() {
        const auto& all = now_.overworld().blocks;
        for (int n = 0; n < 40 && !all.empty(); ++n) {
            const auto p = n < 20 && !touched_.empty() ? any(touched_) : any(all).first;
            if ((p.y > floor_y || one_in(12)) && !state_at(now_, p).is_air()) return p;
        }
        return some_cell();
    }
    // One that answers a click.
    BlockPos some_control() {
        for (int n = 0; n < 40; ++n) {
            const auto p = some_block();
            const auto s = state_at(now_, p);
            if (s.is(BlockType::lever) || s.is(BlockType::repeater) || s.is(BlockType::comparator)) return p;
            const auto name = block_notation(s);
            for (const auto* word : {"button", "door", "gate", "note_block", "cake", "bell", "daylight", "candle"})
                if (name.find(word) != name.npos) return p;
        }
        return some_block();
    }
    void put(BlockPos p, BlockState s, Level level = Level::overworld) {
        add(SetBlock{p, s.raw(), std::nullopt}, level);
        if (touched_.size() < 400) touched_.push_back(p);
        else touched_[static_cast<std::size_t>(below(400))] = p;
    }
    Level some_level() { return one_in(scene_ == portals ? 3 : 25) ? (one_in(2) ? Level::the_nether : Level::the_end) : Level::overworld; }
    ItemStack some_item() {
        static constexpr std::array usual{"stone", "redstone", "water_bucket", "lava_bucket", "bucket", "bone_meal", "flint_and_steel", "fire_charge", "tnt", "sand", "minecart", "oak_boat", "arrow", "snowball", "egg",
            "shears", "honeycomb", "glass_bottle", "potion", "splash_potion", "experience_bottle", "iron_pickaxe", "diamond_axe", "iron_shovel", "iron_hoe", "iron_sword", "coal", "iron_ore", "beef", "wheat", "wheat_seeds", "carrot",
            "oak_sapling", "iron_helmet", "elytra", "carved_pumpkin", "shulker_box", "ender_pearl", "ender_eye", "armor_stand", "firework_rocket", "powder_snow_bucket", "cod_bucket", "music_disc_cat", "book", "writable_book", "map",
            "name_tag", "lead", "bow", "trident", "shield", "oak_sign", "white_bed", "oak_door", "rail", "hopper", "chest", "dispenser", "repeater", "comparator", "redstone_torch", "piston", "lever", "scaffolding", "ladder", "torch",
            "nether_wart", "blaze_powder", "glowstone", "cow_spawn_egg", "wind_charge", "brush", "mace", "sugar_cane", "kelp", "bamboo", "cactus", "vine", "lily_pad", "painting", "item_frame", "flower_pot", "end_crystal", "goat_horn", "glowstone_dust", "gunpowder", "golden_apple", "milk_bucket", "honey_bottle", "chorus_fruit", "lava_bucket", "sponge"};
        std::uint16_t id{};
        if (below(5)) id = items::by_name("minecraft:" + std::string(any(usual))).value_or(1);
        else id = static_cast<std::uint16_t>(1 + below(items::max_id));
        const int most = items::max_stack(id);
        ItemStack stack{id, static_cast<std::uint8_t>(one_in(2) ? 1 : 1 + below(most))};
        if (const int wear = items::max_damage(stack); wear > 1 && one_in(3)) stack.damage = static_cast<std::uint16_t>(wear - 1 - (one_in(2) ? 0 : below(wear - 1)));
        else if (one_in(25)) stack = named(id, stack.count, "odd", 0, bundle_->protocol);
        return stack;
    }

    // ---- the world at the start ----
    static constexpr PlayerKey first{9, 9}, second{9, 10};
    PlayerKey who() { return one_in(3) ? second : first; }
    void begin() {
        add(ticket(1, {-1, -1}, 2));
        for (const auto level : {Level::the_nether, Level::the_end})
            if (scene_ == portals || one_in(4)) add(ticket(level == Level::the_nether ? 2 : 3, {-1, -1}, 2), level);
        add(SetGameRule{"randomTickSpeed", scene_ == growth || scene_ == fire ? 30 + below(200) : one_in(3) ? 0 : 3 * (1 + below(30))});
        if (bundle_->schema.game_rule("doMobSpawning") && players_ && below(3)) add(SetGameRule{"doMobSpawning", 0});
        if (one_in(3)) add(SetWeather{static_cast<WeatherKind>(below(3)), below(2000)});
        if (one_in(2)) add(SetDayTime{below(24000)});
        if (one_in(2)) add(SetDifficulty{static_cast<std::uint8_t>(below(4))});
        tick();
        if (!engine_options_.overworld_floor_y)
            for (int x = -reach - 1; x <= reach; ++x) for (int z = -reach - 1; z <= reach; ++z)
                add(place({x, floor_y, z}, with(one_in(12) ? "grass_block" : "stone")));
        if (players_ || scene_ == people || scene_ == creatures || one_in(2)) {
            add(PlayerPresence{first, {.5, floor_y + 1., .5}, false, true, static_cast<std::uint8_t>(below(9))});
            add(PlayerPresence{second, {3.5, floor_y + 1., -2.5}, false, true, 0});
            if (players_) add(PlayerMode{first, static_cast<std::uint8_t>(one_in(3))}), add(PlayerMode{second, 0});
        }
        for (const auto player : {first, second})
            for (int slot = 36; slot < 46; ++slot) add(SetPlayerSlot{player, static_cast<std::uint8_t>(slot), some_item()});
        tick();
        for (int n = 20 + below(70); n > 0; --n) put(some_cell(), some_state(one_in(8) ? below(scene_count) : scene_));
        for (int n = 1 + below(3); n > 0; --n) build();
        tick();
    }
    Direction side() { return static_cast<Direction>(2 + below(4)); }

    // Arrangements that single random blocks hardly ever form.
    void build() {
        const BlockPos at{below(8) - 4, floor_y + 1 + below(2), below(8) - 4};
        switch (one_in(5) ? 1 + below(scene_count - 1) : scene_) {
        case pistons: {
            const auto facing = static_cast<Direction>(below(6));
            static constexpr std::array<std::string_view, 6> names{"down", "up", "north", "south", "west", "east"};
            put(at, with(one_in(3) ? "piston" : "sticky_piston", {{"facing", std::string(names[static_cast<std::size_t>(facing)])}, {"extended", "false"}}));
            BlockPos p = neighbor(at, facing);
            const auto glue = one_in(3) ? "honey_block" : "slime_block";
            for (int n = 1 + below(7); n > 0; --n) {
                put(p, one_in(3) ? some_state(pistons) : with(glue));
                if (one_in(2)) put(neighbor(p, static_cast<Direction>(below(6))), some_state(one_in(4) ? below(scene_count) : pistons));
                p = neighbor(p, one_in(3) ? static_cast<Direction>(below(6)) : facing);
            }
            switches_.push_back(neighbor(at, static_cast<Direction>(below(6))));
            break;
        }
        case wires:
            for (int x = 0; x < 6; ++x) for (int z = 0; z < 6; ++z)
                if (below(4)) put({at.x + x, at.y + (one_in(5) ? 1 : 0), at.z + z}, one_in(2) ? with("redstone_wire") : some_state(wires));
            switches_.push_back({at.x + below(6), at.y, at.z + below(6)});
            break;
        case rails: {
            BlockPos p = at;
            auto d = side();
            static constexpr std::array<std::string_view, 6> shapes{"", "", "north_south", "north_south", "east_west", "east_west"};
            for (int n = 0; n < 12; ++n) {
                put({p.x, p.y - 1, p.z}, with("stone"));
                const auto name = any(std::array{"rail", "rail", "powered_rail", "powered_rail", "detector_rail", "activator_rail"});
                put(p, with(name, {{"shape", std::string(shapes[static_cast<std::size_t>(d)])}}));
                if (one_in(5)) d = side();
                p = neighbor(p, d);
                if (one_in(5)) ++p.y;
            }
            switches_.push_back({at.x, at.y - 1, at.z});
            for (int n = below(3); n > 0; --n) add(SummonEntity{"minecraft:minecart", {at.x + .5, at.y + .1, at.z + .5}, {part() - .5, 0, part() - .5}});
            break;
        }
        case hoppers: {
            BlockPos p{at.x, at.y + 4, at.z};
            static constexpr std::array<std::string_view, 5> ways{"down", "north", "south", "west", "east"};
            for (int n = 0; n < 5; ++n) {
                const int way = one_in(2) ? 0 : 1 + below(4);
                put(p, with("hopper", {{"facing", std::string(ways[static_cast<std::size_t>(way)])}}));
                p = neighbor(p, way ? static_cast<Direction>(way + 1) : Direction::down);
            }
            put(p, with(any(std::array{"chest", "furnace", "brewing_stand", "composter", "dropper", "crafter"})));
            switches_.push_back(p);
            break;
        }
        case fluids:
            for (int x = -1; x < 5; ++x) for (int z = -1; z < 5; ++z) {
                const bool rim = x < 0 || z < 0 || x == 4 || z == 4;
                if (rim ? below(12) != 0 : one_in(3)) put({at.x + x, at.y, at.z + z}, rim ? with("stone") : one_in(4) ? with("lava") : one_in(2) ? with("water") : some_state(fluids));
            }
            break;
        case fire:
            for (int n = 0; n < 20; ++n) put({at.x + below(4), at.y + below(4), at.z + below(4)}, one_in(6) ? with("fire") : some_state(fire));
            break;
        case falling:
            for (int n = 0; n < 6; ++n) {
                const BlockPos foot{at.x + below(6), at.y + 2, at.z + below(6)};
                put(foot, some_state(falling));
                for (int y = 1; y < 2 + below(4); ++y) put({foot.x, foot.y + y, foot.z}, with(any(std::array{"sand", "gravel", "anvil", "red_sand", "pointed_dripstone", "scaffolding"})));
                switches_.push_back(foot);
            }
            break;
        case portals: {
            const bool across = one_in(2);
            const int wide = 2 + below(3), tall = 3 + below(2);
            for (int i = -1; i <= wide; ++i) for (int y = -1; y <= tall; ++y)
                if (i < 0 || i == wide || y < 0 || y == tall) put({at.x + (across ? i : 0), at.y + y, at.z + (across ? 0 : i)}, with("obsidian"));
            add(SetBlock{at, with("fire").raw(), std::nullopt});
            if (one_in(2)) put({at.x, at.y, at.z + 3}, with("end_portal"));
            break;
        }
        case growth:
            for (int x = 0; x < 6; ++x) for (int z = 0; z < 6; ++z) {
                const auto soil = any(std::array{"farmland", "farmland", "grass_block", "dirt", "sand", "water", "soul_sand", "end_stone", "moss_block"});
                put({at.x + x, floor_y, at.z + z}, with(soil));
                if (one_in(2)) put({at.x + x, floor_y + 1, at.z + z}, some_state(growth));
            }
            break;
        case creatures:
            for (int n = 0; n < 5; ++n) spawn();
            break;
        case travel: journey(at); break;
        default: break;
        }
    }
    // Beds and anchors with players at them, carts that meet, and boats among animals.
    void journey(BlockPos at) {
        static constexpr std::array<std::string_view, 6> names{"down", "up", "north", "south", "west", "east"};
        const Vec3 middle{at.x + .5, at.y + .1, at.z + .5};
        switch (below(3)) {
        case 0: {
            const auto way = side();
            const std::string facing(names[static_cast<std::size_t>(way)]);
            const auto head = neighbor(at, way);
            put(at, with("white_bed", {{"facing", facing}, {"part", "foot"}, {"occupied", "false"}}));
            put(head, with("white_bed", {{"facing", facing}, {"part", "head"}, {"occupied", one_in(8) ? "true" : "false"}}));
            if (one_in(2)) put(neighbor(one_in(2) ? at : head, Direction::up), some_state(one_in(2) ? soup : travel));
            if (one_in(2)) put(neighbor(at, side()), with("respawn_anchor", {{"charges", std::string(1, static_cast<char>('0' + below(5)))}}));
            if (below(3)) add(SetDayTime{13000 + below(9000)});
            if (one_in(3)) spawn(middle);
            rest(at);
            if (players_ && one_in(2)) add(PlayerRespawn{who(), middle});
            break;
        }
        case 1: {
            const bool along = one_in(2);
            const int length = 4 + below(6);
            for (int n = 0; n < length; ++n) {
                const BlockPos p{at.x + (along ? n : 0), at.y, at.z + (along ? 0 : n)};
                put({p.x, p.y - 1, p.z}, with(one_in(5) ? "redstone_block" : "stone"));
                put(p, with(any(std::array{"rail", "rail", "powered_rail", "powered_rail", "detector_rail", "activator_rail"}), {{"shape", along ? "east_west" : "north_south"}}));
            }
            for (int n = 2 + below(3); n > 0; --n) {
                const double where = part() * (length - 1), speed = .8 * (part() - .5);
                add(SummonEntity{"minecraft:minecart", {middle.x + (along ? where : 0), middle.y, middle.z + (along ? 0 : where)}, {along ? speed : 0, 0, along ? 0 : speed}});
                if (one_in(2)) spawn({middle.x + (along ? where : 0), middle.y, middle.z + (along ? 0 : where)});
            }
            break;
        }
        default:
            for (int n = 1 + below(3); n > 0; --n) {
                const Vec3 p{middle.x + 2 * part(), middle.y, middle.z + 2 * part()};
                add(SummonEntity{any(std::array{"minecraft:oak_boat", "minecraft:bamboo_raft", "minecraft:spruce_boat", "minecraft:minecart"}), p, some_push()});
                for (int k = below(4); k > 0; --k) spawn({p.x + part() - .5, p.y, p.z + part() - .5});
            }
            if (one_in(3)) for (int x = -1; x < 4; ++x) for (int z = -1; z < 4; ++z) put({at.x + x, at.y - 1, at.z + z}, with(one_in(4) ? "blue_ice" : "water"));
        }
    }
    void rest(BlockPos bed) {
        const auto user = who();
        add(PlayerPresence{user, {bed.x + part() * 3 - 1, bed.y + .0, bed.z + part() * 3 - 1}, false, true, 0});
        PlayerUse use;
        use.player = user, use.slot = 36, use.pos = bed, use.face = Direction::up, use.survival = survives(user), use.reach = 3, use.free = 3;
        if (one_in(2)) add(SetPlayerSlot{user, 36, one_in(3) ? ItemStack{*items::by_name("minecraft:glowstone"), 3} : ItemStack{}});
        add(use);
    }
    void machine_step() {
        if (switches_.empty()) return;
        const auto p = any(switches_);
        add(SetBlock{p, (one_in(2) ? with("redstone_block") : one_in(2) ? with("redstone_torch") : blocks::air()).raw(), std::nullopt});
    }

    // ---- what happens ----
    Vec3 some_point() {
        const auto p = some_cell();
        return {p.x + part(), p.y + part(), p.z + part()};
    }
    Vec3 some_push() { return one_in(2) ? Vec3{} : Vec3{part() - .5, part() - .5, part() - .5}; }
    void spawn() { spawn(some_point()); }
    void spawn(Vec3 at) {
        const auto species = any(std::array{AnimalSpecies::chicken, AnimalSpecies::cow, AnimalSpecies::sheep});
        SpawnAnimal animal;
        animal.species = species;
        animal.position = at;
        animal.age = one_in(3) ? -below(3000) : one_in(3) ? below(300) : 0;
        animal.in_love = one_in(3) ? below(600) : 0;
        if (species == AnimalSpecies::chicken) animal.egg_lay_time = below(400);
        add(animal);
    }
    const Entity* some_entity(Level& level) {
        std::vector<std::pair<Level, const Entity*>> all;
        for (const auto& l : now_.levels) for (const auto& e : l.entities) all.emplace_back(l.dimension, &e);
        if (all.empty()) return nullptr;
        const auto [where, e] = any(all);
        level = where;
        return e;
    }
    std::uint8_t hand() { return static_cast<std::uint8_t>(one_in(6) ? 45 : 36 + below(9)); }
    // Player rules look at the real hand and mode.
    std::uint8_t hand(PlayerKey user) {
        const auto* self = avatar(user);
        return !self || one_in(15) ? hand() : static_cast<std::uint8_t>(one_in(6) ? 45 : 36 + self->held);
    }
    bool survives(PlayerKey user) {
        const auto* self = avatar(user);
        return !self || one_in(30) ? one_in(2) : self->game_mode == 0;
    }
    const PlayerAvatar* avatar(PlayerKey player) const {
        for (const auto& p : now_.players) if (p.player == player && p.avatar) return &*p.avatar;
        return nullptr;
    }

    void act() {
        if (scene_ == travel && one_in(8)) return journey({below(8) - 4, floor_y + 1 + below(2), below(8) - 4});
        const int kind = below(100);
        if (kind < 12) put(some_cell(), one_in(3) ? blocks::air() : some_state(one_in(10) ? soup : scene_), some_level());
        else if (kind < 15) {
            const auto from = some_cell();
            const auto state = some_state(scene_);
            for (int x = 0; x < 1 + below(3); ++x) for (int y = 0; y < 1 + below(3); ++y) for (int z = 0; z < 1 + below(3); ++z) put({from.x + x, from.y + y, from.z + z}, state);
        } else if (kind < 26) add(UseBlock{some_control()});
        else if (kind < 45) use();
        else if (kind < 55) {
            const auto user = who();
            PlayerBreak mine{user, some_block(), survives(user), hand(user), one_in(4)};
            if (mine.slot == 45) mine.slot = 36;
            if (players_ && one_in(3)) mine.spared = false, mine.wear_stream = random_();
            add(mine);
        } else if (kind < 65) stock();
        else if (kind < 72) body();
        else if (kind < 82 && players_) player();
        else if (kind < 86) menu();
        else if (kind < 90) world();
        else if (kind < 94) entity();
        else {
            SpawnItem item{some_point(), some_push(), some_item(), static_cast<std::uint16_t>(below(40)), one_in(10) ? 5990 : 0};
            add(item, some_level());
        }
    }
    void use() {
        PlayerUse use;
        use.player = who();
        use.slot = hand(use.player);
        use.pos = one_in(4) ? some_control() : some_block();
        use.face = static_cast<Direction>(below(6));
        use.horizontal = side();
        use.look = one_in(3) ? static_cast<Direction>(below(2)) : use.horizontal;
        use.sneaking = one_in(4);
        use.survival = survives(use.player);
        use.reach = one_in(20) ? 0 : 3;
        use.free = one_in(6) ? static_cast<std::uint8_t>(below(3)) : 3;
        use.cursor_x = static_cast<float>(part()), use.cursor_y = static_cast<float>(part()), use.cursor_z = static_cast<float>(part());
        use.yaw = static_cast<float>(below(360) - 180);
        if (players_ && one_in(3)) use.wear_stream = random_();
        else use.spared = one_in(4);
        if (one_in(2)) add(SetPlayerSlot{use.player, use.slot, some_item()});
        add(use);
        if (one_in(3)) {
            PlayerUseItem item{use.player, use.slot, {use.pos.x + .5, use.pos.y + 2.5, use.pos.z + .5}, use.yaw, static_cast<float>(below(180) - 90), use.survival ? 4.5 : 5.0, use.survival, std::nullopt};
            if (one_in(2)) item.hit = circuit::contracts::BlockHit{use.pos, use.face, use.cursor_x, use.cursor_y, use.cursor_z};
            else if (players_) item.trace_view = true;
            add(item);
        }
    }
    void stock() {
        std::vector<std::pair<Level, BlockPos>> cells;
        for (const auto& l : now_.levels) for (const auto& [p, b] : l.block_entities) cells.emplace_back(l.dimension, p);
        if (cells.empty()) return;
        const auto [level, p] = any(cells);
        for (int n = 1 + below(3); n > 0; --n) add(InsertItem{p, static_cast<std::uint8_t>(below(one_in(2) ? 5 : 27)), some_item()}, level);
    }
    void body() {
        static constexpr std::array types{"minecraft:tnt", "minecraft:arrow", "minecraft:snowball", "minecraft:minecart", "minecraft:experience_orb", "minecraft:oak_boat", "minecraft:bamboo_raft", "minecraft:spruce_boat"};
        if (one_in(3)) return spawn();
        SummonEntity s{any(types), some_point(), some_push()};
        if (s.type == "minecraft:tnt") s.fuse = 1 + below(40);
        if (s.type == "minecraft:arrow") s.fire = one_in(3) ? 100 : 0, s.velocity = {2 * part() - 1, part() - .5, 2 * part() - 1};
        if (s.type == "minecraft:experience_orb") s.value = 1 + below(100), s.count = 1 + below(3), s.age = one_in(5) ? 5990 : 0;
        add(s, some_level());
    }
    // A player beside two animals, with what they want in the hand.
    void care(const Entity& e) {
        const auto user = who();
        const auto id = [](std::string_view name) { return items::by_name(name).value_or(1); };
        const auto name = entity_kind_name(e.kind);
        add(PlayerPresence{user, {e.position.x + part() * 2 - 1, e.position.y, e.position.z + part() * 2 - 1}, false, true, 0});
        const auto food = name == "minecraft:chicken" ? any(std::array{"minecraft:wheat_seeds", "minecraft:pumpkin_seeds", "minecraft:egg"}) : "minecraft:wheat";
        const auto tool = any(std::array{"minecraft:bucket", "minecraft:shears", "minecraft:lead", "minecraft:name_tag", "minecraft:white_dye"});
        const bool feed = below(4) != 0;
        add(SetPlayerSlot{user, 36, {id(feed ? food : tool), static_cast<std::uint8_t>(feed ? 9 : 1)}});
        int fed = 0;
        for (const auto& other : now_.overworld().entities) {
            if (other.kind != e.kind || (other.id != e.id && one_in(3))) continue;
            if (feed) add(PlayerFeedAnimal{user, other.id, 0});
            else add(PlayerUseAnimal{user, other.id, 0, one_in(2)});
            if (++fed == 4) break;
        }
    }
    void entity() {
        Level level{};
        const auto* e = some_entity(level);
        if (!e) return;
        if (players_ && level == Level::overworld && animal_species(e->kind) && below(3)) return care(*e);
        switch (below(6)) {
        case 0: add(RemoveEntity{e->id}, level); break;
        case 1: add(PickUp{who(), e->id, static_cast<std::uint8_t>(36 + below(9)), one_in(4)}, level); break;
        case 2:
            if (players_) add(PlayerUseAnimal{who(), e->id, static_cast<std::uint8_t>(below(2)), one_in(2)}, level);
            break;
        case 3:
            if (players_) add(PlayerFeedAnimal{who(), e->id, static_cast<std::uint8_t>(below(2))}, level);
            break;
        default: {
            const auto p = circuit::contracts::block_of(e->position);
            put(one_in(2) ? p : BlockPos{p.x, p.y - 1, p.z}, some_state(scene_), level);
        }
        }
    }
    void player() {
        const auto user = who();
        const auto* self = avatar(user);
        const auto level = self ? self->dimension : Level::overworld;
        const auto at = self ? self->position : Vec3{.5, floor_y + 1., .5};
        switch (below(14)) {
        case 0: add(PlayerPresence{user, some_point(), one_in(12), below(12) != 0, static_cast<std::uint8_t>(below(9))}, some_level()); break;
        case 1: add(PlayerMode{user, static_cast<std::uint8_t>(any(std::array{0, 0, 0, 0, 1, 1, 3}))}, level); break;
        case 2: add(PlayerHurt{user, static_cast<float>(1 + below(8)), static_cast<std::uint8_t>(below(12))}, level); break;
        case 3: add(PlayerEffect{user, static_cast<std::uint8_t>(below(40)), below(4), one_in(4) ? 0 : 20 + below(400)}, level); break;
        case 4:
            if (self && !self->living.dead) add(PlayerHurt{user, 100, static_cast<std::uint8_t>(below(12))}, level);
            add(PlayerRespawn{user, {.5, floor_y + 1., .5}}, level);
            break;
        case 5: case 6: case 7: add(PlayerAttack{user, user == first ? second : first, below(30), static_cast<std::uint8_t>(one_in(5) ? 45 : 255), one_in(3)}, level); break;
        case 8: add(PlayerSneak{user, one_in(2)}, level); break;
        case 9: add(PlayerResume{user, static_cast<std::uint8_t>(below(9))}, level); break;
        case 10:
            if (user == second) add(PlayerPresence{user, {at.x, at.y, at.z}, false, true, 0}, level);
            else add(PlayerPresence{first, {avatar(second) ? avatar(second)->position.x + 1 : 2.5, at.y, at.z}, false, true, 0}, level);
            break;
        default:
            add(PlayerMove{user, {at.x + (part() - .5) * .6, at.y + (one_in(3) ? .4 : 0), at.z + (part() - .5) * .6}, static_cast<float>(below(360) - 180), static_cast<float>(below(180) - 90), below(3) != 0, one_in(3)}, level);
        }
    }
    void menu() {
        const auto user = who();
        const Vec3 drop = some_point();
        std::vector<BlockPos> cells;
        for (const auto& [p, b] : now_.overworld().block_entities) cells.push_back(p);
        std::optional<BlockPos> at;
        if (!cells.empty() && below(3)) at = any(cells);
        switch (below(16)) {
        case 0: add(DropItem{user, hand(user), one_in(2), drop, some_push()}); break;
        case 1: add(SwapHands{user, static_cast<std::uint8_t>(36 + below(9))}); break;
        case 2: add(CloseContainer{user, drop, {}, one_in(6), at}); break;
        case 3: add(PlayerDeath{user, drop}); break;
        case 4: add(WearArmor{user, 1 + below(30), one_in(3)}); break;
        case 5: add(WearHeld{user, hand(), some_item().item, 1 + below(20)}); break;
        case 6: add(ChangeExperience{user, below(200) - 20, one_in(3), one_in(3)}); break;
        case 7: add(LoseExperience{user, drop, one_in(2)}); break;
        case 8: add(SetSlotEnabled{user, at, static_cast<std::uint8_t>(below(9)), one_in(2)}); break;
        case 9: add(ContainerButton{user, at, below(4), one_in(2)}); break;
        case 10: {
            ConsumeItem eat;
            eat.player = user, eat.slot = hand(user), eat.eye = drop, eat.creative = one_in(3), eat.with_components = players_ && one_in(2);
            for (const auto& p : now_.players) if (p.player == user) eat.stack = p.slots[eat.slot];
            if (!eat.stack.empty()) add(eat);
            break;
        }
        case 11: add(EditBook{user, hand(user), {"one", "two"}, one_in(2) ? std::optional<std::string>("book") : std::nullopt, "me"}); break;
        default: {
            ContainerClick click{user, at, static_cast<std::int16_t>(one_in(12) ? -999 : below(60)), static_cast<std::uint8_t>(below(2)), static_cast<std::uint8_t>(any(std::array{0, 0, 1, 1, 2, 3, 4, 6})), one_in(4), drop, {}};
            // Without packs the released program throws a preview for ever.
            if (!with_data_ && click.mode == 4) click.button = 0;
            add(click);
        }
        }
    }
    void world() {
        switch (below(9)) {
        case 0: add(SetDayTime{below(48000)}); break;
        case 1: add(SetWeather{static_cast<WeatherKind>(below(3)), below(600)}); break;
        case 2: add(SetDifficulty{static_cast<std::uint8_t>(below(4))}); break;
        case 3: add(LevelsStarted{}); break;
        case 4: add(AddTicket{10 + static_cast<std::uint32_t>(below(4)), {below(5) - 3, below(5) - 3}, static_cast<std::uint8_t>(below(2)), static_cast<TicketType>(below(ticket_type_count)), static_cast<std::uint8_t>(28 + below(6)), static_cast<std::uint32_t>(below(40))}, some_level()); break;
        case 5: add(RemoveTicket{10 + static_cast<std::uint32_t>(below(4))}); break;
        case 6:
            // Everything unloads for some ticks.
            if (one_in(2)) add(RemoveTicket{1});
            else add(ticket(1, {-1, -1}, 2));
            break;
        default: {
            const auto& rule = any(bundle_->schema.game_rules);
            if (rule.name == "spawnChunkRadius") break;
            add(SetGameRule{std::string(rule.name), rule.name == "randomTickSpeed" ? below(200) : one_in(3) ? rule.default_value : below(2)});
        }
        }
    }

    const Options& options_;
    int number_;
    std::ostream& out_;
    std::mt19937 random_;
    const VersionBundle* bundle_{};
    bool players_{}, with_data_{};
    int scene_{};
    circuit::runtime::EngineOptions engine_options_;
    std::unique_ptr<circuit::runtime::Engine> engine_;
    WorldDump now_;
    std::vector<Command> input_;
    std::uint64_t admission_{};
    std::vector<BlockPos> touched_, switches_;
    std::map<std::string, std::uint64_t> seen_;
    std::map<std::uint32_t, std::uint64_t> raws_;
    std::map<std::uint32_t, std::string> names_;
};
} // namespace circuit::test::older
