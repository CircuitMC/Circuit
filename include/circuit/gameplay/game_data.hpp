// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/apiary.hpp>
#include <circuit/contracts/hanging.hpp>
#include <circuit/contracts/instrument.hpp>
#include <circuit/contracts/trial.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/enchantments.hpp>
#include <circuit/gameplay/food.hpp>
#include <circuit/gameplay/loot.hpp>
#include <circuit/gameplay/recipes.hpp>
#include <circuit/gameplay/spawn_eggs.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <circuit/gameplay/growth.hpp>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// Game data that data packs define, in the form the rules use. An engine
// without it uses the public registry data (block_registry.hpp). It is fixed
// for the life of an engine, so a log replays under the data it was written
// with (the fingerprint names it).
namespace circuit::gameplay {
enum class Harm : std::uint8_t; // living.hpp

enum class EntityKind : std::uint8_t;
struct Entity;
struct FishPayload;
class RewardTable;
class ItemModifier;
class RewardPredicate;

struct BlockTool {
    registry::Tool tool{};
    std::uint8_t tier{}; // lowest tool tier that harvests the block; 0: any
};

struct GameData {
    std::string fingerprint{"none"};
    // Compare complete, version-normalized stacks. A white banner, a
    // leader flag or a matching display name is insufficient on its own.
    contracts::ItemStack captain_banner{};
    [[nodiscard]] bool captain(const contracts::ItemStack& head) const noexcept {
        return !captain_banner.empty() && head == captain_banner;
    }

    // Per internal registry block: the tool that mines it faster and the
    // tier its drops need, from the mineable and needs-tool block tags.
    std::unordered_map<std::uint32_t, BlockTool> block_tools;
    // Per internal registry block without rules of its own, and wheat: its
    // loot table, when the rules compile it (loot.hpp).
    std::unordered_map<std::uint32_t, loot::Table> block_loot;
    struct BonusPool {
        struct Entry {
            std::uint16_t item{};
            std::int32_t weight{1}, min_count{1}, max_count{1};
        };
        std::int32_t rolls{};
        std::vector<Entry> entries;
    };
    // Empty when no compatible chests/spawn_bonus_chest table was selected.
    std::vector<BonusPool> bonus_chest;
    std::map<std::string, std::shared_ptr<const RewardTable>, std::less<>> reward_tables;
    // The tables of mobs ("minecraft:entities/zombie") a pack replaced. The
    // rules write out what the others hold.
    std::set<std::string, std::less<>> replaced_mob_tables{};
    // The packs' item_modifier files; an id whose functions Circuit cannot
    // run is absent.
    std::map<std::string, std::shared_ptr<const ItemModifier>, std::less<>> item_modifiers{};
    // The packs' predicate files, for commands and selectors.
    std::map<std::string, std::shared_ptr<const RewardPredicate>, std::less<>> predicates{};
    // Named trial profiles are resolved against the selected pack stack.
    // Inline profiles in block records take no registry slot.
    std::map<std::string, contracts::trial::Config, std::less<>> trial_profiles;
    // The crafting recipes the rules match, in recipe id order. Saved worlds
    // and logs hold positions in this list, so the recipes with components in
    // their result, which older builds left out, follow the others.
    std::vector<recipes::Recipe> crafting;
    std::size_t late_crafting{}; // how many follow, in id order of their own
    // The special crafting recipes of the data packs the rules make, in recipe
    // id order, the items armor dye takes (the item tag dyeable, ascending)
    // and those a decorated pot takes (decorated_pot_ingredients, ascending).
    std::vector<recipes::Special> special;
    std::vector<std::uint16_t> dyeable;
    std::vector<std::uint16_t> pot_ingredients;
    std::vector<std::uint16_t> pot_breakers;
    std::vector<std::uint32_t> keeps_pot;
    std::vector<std::uint32_t> keeps_infested;
    // Decode the four block faces and return the residual components.
    // The caller extracts container contents separately before placement.
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&,
                                                         std::array<std::uint16_t, 4>&)> place_pot;
    // The cooking recipes, in recipe id order.
    std::vector<recipes::Cooking> cooking;
    // The stonecutting recipes, ordered by id path and then namespace, as
    // both official servers list them to clients and number their buttons.
    std::vector<recipes::Stonecutting> stonecutting;
    // The smithing recipes, in recipe id order, and the items they take as
    // templates, bases and additions (ascending; what the smithing table's
    // slots accept, and the property sets clients receive).
    std::vector<recipes::Smithing> smithing;
    std::vector<std::uint16_t> smithing_template, smithing_base, smithing_addition;
    // Trim materials by the item that gives them, and (for packs before
    // 1.21.5) trim patterns by their template item: ids of the trim
    // registries ("minecraft:iron").
    std::unordered_map<std::uint16_t, std::string> trim_materials, trim_patterns;
    // A stack's components with a trim of this material and pattern (ids of
    // the trim registries); nullopt when the registries lack them. Set by
    // the server, which knows the components' encoding.
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::string_view material, std::string_view pattern)> trimmed;
    // The trim material that a stack's own components name: nullopt without
    // such a component, empty when it was removed or has no registry id.
    std::function<std::optional<std::string>(const contracts::ComponentPatch&)> trim_material;
    // The level of an enchantment (an id of the synchronized registry) on a
    // stack; 0 when absent. Set by the server, which reads the components.
    std::function<long(const contracts::ItemStack&, std::uint32_t enchantment)> enchantment_level;
    // The components of a stack enchanted with these enchantments (namespaced
    // ids and levels), for the tools fixtures hand to players; nullopt when
    // the registry lacks one. Set by the server.
    std::function<std::optional<contracts::ComponentPatch>(const std::vector<std::pair<std::string, std::int32_t>>& levels)> enchanted;
    // The enchantments that keep ice a player breaks from melting (the
    // enchantment tag prevents_ice_melting), as ids of the synchronized registry.
    std::vector<std::uint32_t> keeps_ice;
    std::vector<std::uint32_t> keeps_bees;
    std::optional<std::uint32_t> silk_touch;
    // A loom's patterns, in the order its buttons number them: those of the
    // banner pattern tag no_item_required, or a pattern item's (by the
    // item, from the tag pattern_item/<its name less _banner_pattern>).
    std::vector<std::string> loom_patterns;
    std::unordered_map<std::uint16_t, std::vector<std::string>> pattern_item_patterns;
    // A banner's components with a layer of a pattern (an id of the banner
    // pattern registry) in a dye color added on top; set by the server.
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::string_view pattern, std::uint32_t color)>
        with_banner_layer;
    // The curses (the enchantment tag curse), ascending ids of the synchronized registry.
    std::vector<std::uint32_t> curses;
    // 1.21.4: a book a grindstone makes of an enchanted book keeps an empty
    // stored_enchantments component (1.21.8 leaves it out).
    bool keeps_empty_book_enchantments{};
    // The modifiers of a stack's attribute_modifiers component that a player
    // can have: nullopt when it keeps the item's own. Set by the server.
    std::function<std::optional<std::vector<attributes::ItemModifier>>(const contracts::ComponentPatch&)> attributes_of;
    // A stack's enchantments, or stored enchantments (`stored`), as (id,
    // level) pairs; and its components with them replaced (left out when
    // none, unless `keep_empty`) and its repair cost set. Set by the server,
    // which knows the components' encoding.
    std::function<std::vector<std::pair<std::uint32_t, std::int32_t>>(const contracts::ComponentPatch&, bool stored)> enchantments_of;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, bool stored,
                                                            const std::vector<std::pair<std::uint32_t, std::int32_t>>& levels, bool keep_empty,
                                                            std::int32_t repair_cost)>
        with_enchantments;
    // Effects in consumption order for suspicious stew, potions and
    // ominous bottles. The codec belongs to the loaded protocol version.
    using ItemEffects = std::vector<std::pair<std::uint8_t, effects::Level>>;
    std::function<ItemEffects(const contracts::ItemStack&)> item_effects_of;
    // Null when the item has no consumable or its active data cannot be
    // applied faithfully. The returned use owns the sound and remainder.
    std::function<std::optional<food::Use>(const contracts::ItemStack&)> consumption_of;
    // Null when absent, removed or unsupported. Even an empty action list
    // prevents death and uses one item. Actions own their effect and sound data.
    using DeathProtection = std::vector<food::Action>;
    std::function<std::optional<DeathProtection>(const contracts::ItemStack&)> death_protection_of;
    // A stack's potion (an id of the built-in potion registry, potions.hpp)
    // and its components with the potion set (their other potion contents
    // kept); set by the server, which knows the components' encoding.
    std::function<std::optional<std::string_view>(const contracts::ComponentPatch&)> potion_of;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::string_view potion)> with_potion;
    // What fuels brewing stands: the items of the item tag brewing_fuel, ascending.
    std::vector<std::uint16_t> brewing_fuel;
    // Enchantments that set the experience a broken block gives (their
    // minecraft:block_experience effect of type minecraft:set: Silk Touch's
    // 0), as ids of the synchronized registry and the value.
    std::vector<std::pair<std::uint32_t, float>> block_experience_set;
    // Each enchantment's minimum cost (its min_cost: base and per level
    // above the first), by id of the synchronized registry: what a
    // grindstone's experience counts.
    std::unordered_map<std::uint32_t, std::pair<std::int32_t, std::int32_t>> enchantment_min_cost;
    // What an anvil asks of an enchantment (by id): its anvil cost, its
    // highest level, the items it can go on (ascending) and the enchantments
    // it excludes (its exclusive_set, ascending).
    struct EnchantmentRules {
        std::int32_t anvil_cost{1};
        std::int32_t max_level{1};
        std::vector<std::uint16_t> supported;
        std::vector<std::uint32_t> exclusive;
    };
    std::unordered_map<std::uint32_t, EnchantmentRules> enchantment_rules;
    // Resolve named enchantments against the selected release's registry.
    std::optional<std::uint32_t> bane_of_arthropods{};
    std::optional<std::uint32_t> looting{};
    std::vector<std::uint32_t> smelts_loot;
    struct BowEnchantments {
        std::optional<std::uint32_t> infinity, flame, power, punch;
    } bow{};
    struct CrossbowEnchantments {
        std::optional<std::uint32_t> quick_charge, multishot, piercing;
    } crossbow{};
    struct TridentEnchantments {
        std::optional<std::uint32_t> loyalty, riptide, impaling, channeling;
        std::optional<std::uint16_t> glint_override;
    } trident{};
    // What each enchantment does to equipped actors (by id): the slots it works in,
    // the attribute modifiers it gives there, the protection it adds and the
    // damage it keeps off.
    std::unordered_map<std::uint32_t, enchantments::Effects> enchantment_effects;
    bool enchantment_commands{}; // whether one of them runs commands
    // Whether one of a stack's enchantments (not stored ones) has the
    // valueless effect `flag` (the curses), wherever the stack is.
    [[nodiscard]] bool enchanted_with(const contracts::ComponentPatch& components, bool enchantments::Effects::*flag) const {
        if (!enchantments_of) return false;
        for (const auto& [id, level] : enchantments_of(components, false)) {
            const auto e = enchantment_effects.find(id);
            if (e != enchantment_effects.end() && e->second.*flag) return true;
        }
        return false;
    }
    // Damage types that packs add. Only commands deal them. They wound as
    // the game's own type `like` and keep their name, message and number.
    struct PackDamage {
        std::string id, message;  // the translation key of a death
        Harm like{};
        std::uint16_t number{};   // in the synchronized registry
        enum class Scaling : std::uint8_t { never, living, always } scaling{};
        bool pushes{true};
    };
    std::map<std::string, PackDamage, std::less<>> pack_damage;
    // What the painting item may hang, when packs change the variants or
    // their placeable tag. Without it the game's own choice applies.
    std::optional<std::vector<contracts::Hung>> placeable_paintings;
    // The damage types enchantments do not protect against (the damage type
    // tags bypasses_effects and bypasses_enchantments), sorted.
    std::vector<std::string> damage_bypassing_enchantments;
    // Distinguish an explicitly empty tag from an absent tag in a
    // minimal rules fixture. The latter uses the built-in damage class.
    std::optional<std::vector<std::string>> damage_bypassing_armor;
    std::optional<std::vector<std::string>> damage_bypassing_wolf_armor;
    std::optional<std::vector<std::string>> damage_bypassing_shields;
    std::vector<std::string> damage_bypassing_resistance;
    // The held, equipped or dropped stack's damage_resistant tag, resolved
    // against a fully qualified damage type in the active data packs.
    std::function<bool(const contracts::ItemStack&, std::string_view)> item_resists;
    // The items that repair an item at an anvil (minecraft.wiki "Anvil"), by
    // the item: the members of its material's item tag.
    std::unordered_map<std::uint16_t, std::vector<std::uint16_t>> repair_materials;
    // A stack's repair cost (0 when none) and its custom name's plain text
    // (nullopt without one), and its components with the custom name set to
    // plain text or removed; set by the server.
    std::function<std::int32_t(const contracts::ComponentPatch&)> repair_cost_of;
    std::function<std::optional<std::string>(const contracts::ComponentPatch&)> custom_name_of;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, const std::optional<std::string>&)> with_custom_name;
    // A present entity_data override must decode in full. Unsupported
    // fields or a mismatched item release have no usable projection.
    std::function<std::optional<EggData>(const contracts::ComponentPatch&)> egg_data_of;
    // Enchanting tables (minecraft.wiki "Enchanting mechanics"): the
    // enchantments of the enchantment tag in_enchanting_table in its order,
    // each with its id, weight, highest level, cost range (base and per
    // level above the first) and primary items (its supported items without
    // any; ascending); and the blocks that power a table and those that let
    // the power through (the block tags enchantment_power_provider and
    // enchantment_power_transmitter; internal registry blocks, ascending).
    struct TableEnchantment {
        std::uint32_t id{};
        std::int32_t weight{};
        std::int32_t max_level{1};
        std::pair<std::int32_t, std::int32_t> min_cost{};
        std::pair<std::int32_t, std::int32_t> max_cost{};
        std::vector<std::uint16_t> primary{};
    };
    std::vector<TableEnchantment> table_enchantments;
    // Trade entries follow the selected world's tags. Master books have
    // fixed levels; the other lists carry inclusive level ceilings.
    struct BookTrade {
        std::uint32_t id{};
        std::int32_t level{};
        bool double_price{};
    };
    struct TradeEnchantments {
        std::vector<TableEnchantment> equipment;
        std::vector<BookTrade> books;
        std::array<std::vector<BookTrade>, 7> common, special;
        std::map<std::string, std::pair<std::uint32_t, std::int32_t>> armor;
    } trades;
    // Resolved on_*_maps structure tags, plus the selected release's
    // encoder for an explorer map with one translated target.
    std::map<std::string, std::vector<std::string>, std::less<>> map_targets;
    std::set<std::string, std::less<>> water_on_maps;
    std::function<std::optional<contracts::ComponentPatch>(std::int32_t, std::int32_t, std::string_view,
                                                          contracts::BlockPos, std::string_view)> explorer_map;
    // The fishing table rolls a category, then one eligible item. The
    // server resolves names and validates all functions at pack load.
    struct FishingEntry {
        std::int32_t weight{1}, quality{};
        bool open_water{};
        std::vector<std::string> biomes{};
    };
    struct FishingItem : FishingEntry {
        contracts::ItemStack stack{};
        std::optional<std::pair<float, float>> damage_fraction{};
        std::int32_t enchant_levels{};
    };
    struct FishingPool : FishingEntry {
        std::vector<FishingItem> items{};
    };
    struct Fishing {
        std::vector<FishingPool> pools{};
        std::vector<TableEnchantment> enchantments{};
        std::optional<std::uint32_t> luck, lure;
    } fishing{};
    std::vector<std::uint32_t> power_providers;
    std::vector<std::uint32_t> power_transmitters;
    // The books a lectern takes (the item tag lectern_books, ascending), and
    // the pages of a book (its writable or written book content); set by the
    // server, which knows the components' encoding.
    std::vector<std::uint16_t> lectern_books;
    // The books a chiseled bookshelf takes (the item tag bookshelf_books,
    // ascending).
    std::vector<std::uint16_t> bookshelf_books;
    // A beacon's pyramid blocks (the block tag beacon_base_blocks: internal
    // registry blocks, ascending) and payments (the item tag
    // beacon_payment_items, ascending).
    std::vector<std::uint32_t> beacon_base_blocks;
    std::vector<std::uint16_t> beacon_payment_items;
    std::function<std::int32_t(const contracts::ItemStack&)> book_pages;
    // A writable book's components with pages "1" to "n" (fixtures' books).
    std::function<std::optional<contracts::ComponentPatch>(std::int32_t pages)> writable_book;
    // A book and quill's components with its pages set, and those of the
    // written book it becomes when signed (`title` by `author`); set by the
    // server. Without them books are not edited.
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::span<const std::string> pages)> with_book_pages;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::span<const std::string> pages,
                                                           std::string_view title, std::string_view author)>
        signed_book;
    // At placement, consume block_entity_data after the item container has
    // been decoded. Unsupported active data must leave the item untouched.
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&)> placed_container;
    // A container item's contents (its container component, slot by slot
    // up to its last stack), and components with the container set to
    // `stacks` (none: without it); set by the server. Without them a broken
    // shulker box drops its contents beside it.
    // An empty vector denotes an empty container. A failed projection
    // must stop placement before the item or any of its contents are lost.
    std::function<std::optional<std::vector<contracts::ItemStack>>(const contracts::ComponentPatch&)> container_of;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::span<const contracts::ItemStack>)> with_container;
    // An unopened shulker box can carry its table and seed instead of slots.
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::string_view, std::int64_t)>
        with_container_loot;
    // The table and seed (0: none) of such a stack, and its other components.
    struct SealedItem {
        std::string table;
        std::int64_t seed{};
        contracts::ComponentPatch rest;
    };
    std::function<std::optional<SealedItem>(const contracts::ComponentPatch&)> container_loot_of;
    // Ordered bundle contents. No empty slots are allowed. A removed
    // component or an unrepresentable child must leave the item untouched.
    std::function<std::optional<std::vector<contracts::ItemStack>>(const contracts::ComponentPatch&)> bundle_of;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::span<const contracts::ItemStack>)> with_bundle;
    // Loaded projectiles in firing order. An empty vector means unloaded.
    // A failed conversion must leave the crossbow and its ammunition intact.
    std::function<std::optional<std::vector<contracts::ItemStack>>(const contracts::ComponentPatch&)> charged_projectiles_of;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&,
                                                            std::span<const contracts::ItemStack>)> with_charged_projectiles;
    // Exact empty unit marker, including on a preloaded non-arrow item.
    std::function<bool(const contracts::ComponentPatch&)> intangible_projectile_of;
    // The rocket prototype has one flight unit. Removing its fireworks
    // component or setting an empty one gives it zero flight units.
    struct Fireworks {
        std::uint8_t flight{1};
        std::uint16_t explosions{}; // 0 through 256 inclusive
    };
    std::function<std::optional<Fireworks>(const contracts::ComponentPatch&)> fireworks_of;
    // Add the intangible projectile marker to one selected ammunition stack.
    // The caller decides which projectiles receive it.
    std::function<std::optional<contracts::ItemStack>(const contracts::ItemStack&)> with_intangible_projectile;
    // A component holding one integer (map_id, map_post_processing): its
    // value, and components with it set, or removed (nullopt); set by the
    // server. Without them empty maps and cartography tables do nothing.
    std::function<std::optional<std::int32_t>(const contracts::ComponentPatch&, std::string_view)> int_component;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::string_view, std::optional<std::int32_t>)>
        with_int_component;
    // The flower features of each biome that has any, by its id, in the order
    // of the biome's features; bone meal on grass makes one at a time.
    std::map<std::string, std::vector<std::shared_ptr<const Growth>>, std::less<>> flowers;
    // For special recipes: a banner's pattern layers (0 without), a stack's
    // dyed color (nullopt without), components with the dyed color set, and
    // components with one named component as another stack's (removed when
    // that has none); set by the server.
    std::function<std::int32_t(const contracts::ComponentPatch&)> banner_layers;
    // Read the saved banner name in this release's text format.
    std::function<contracts::Blob(const contracts::Blob&)> banner_label;
    std::function<std::optional<contracts::Blob>(const contracts::ComponentPatch&)> place_banner;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::Blob&)> collect_banner;
    std::function<std::optional<std::int32_t>(const contracts::ComponentPatch&)> dyed_color_of;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::int32_t)> with_dyed_color;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, const contracts::ComponentPatch& from, std::string_view)>
        with_component_from;
    // For firework recipes: a star's components (its explosion: shape 0
    // small ball, 1 large ball, 2 star, 3 creeper, 4 burst; colors as RGB), a
    // star's components with its fade colors set, and a rocket's flying
    // `flight` with the explosions of `stars`; set by the server.
    std::function<std::optional<contracts::ComponentPatch>(std::int32_t shape, std::span<const std::int32_t> colors, bool trail, bool twinkle)>
        firework_star;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::span<const std::int32_t> fades)> with_fade_colors;
    std::function<std::optional<contracts::ComponentPatch>(std::int32_t flight, std::span<const contracts::ComponentPatch> stars)> firework_rocket;
    // For book cloning: a written book's generation (nullopt without its
    // content) and components with it set; for decorated pots: a pot's
    // components with its four decorations, the back, left, right and front
    // ones, bricks included (the rules leave them out for four bricks, the
    // default); set by the server.
    std::function<std::optional<std::int32_t>(const contracts::ComponentPatch&)> book_generation;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&, std::int32_t)> with_book_generation;
    std::function<std::optional<contracts::ComponentPatch>(std::span<const std::uint16_t, 4>)> pot_decorations;
    // Carry the honey level and resident list through item components.
    // A remembered flower belongs only to the placed nest.
    std::function<std::optional<contracts::ComponentPatch>(const contracts::apiary::Hive&, int)> hive_components;
    std::function<std::optional<contracts::apiary::Record>(const contracts::ComponentPatch&)> hive_occupants;
    // A stack's name as a player sees it (in English): its custom name, else
    // its potion's or its item's name; set by the server from the language
    // file of the official jar. Without it the rules name items by their id.
    std::function<std::string(const contracts::ItemStack&)> display_name;
    // Resolved block tags from this pack stack, including empty tags.
    // Entries are ascending internal block IDs, independent of wire order.
    std::int32_t block_tag_protocol{};
    bool trade_rebalance{};
    bool redstone_experiments{};
    bool minecart_improvements{};

    // Capture uses the fish's original name patch. Release populates the
    // species, bucket traits and name only after validating the entire stack.
    // The final output masks the bits the caller samples at release.
    // Tropical pattern and both colors may be specified independently.
    std::function<std::optional<contracts::ItemStack>(const Entity&)> fill_amphibian_bucket;
    std::function<bool(const contracts::ItemStack&, Entity&)> load_amphibian_bucket;
    std::function<std::optional<contracts::ItemStack>(EntityKind, const FishPayload&,
                                                      const contracts::ComponentPatch&)> fill_fish_bucket;
    std::function<bool(const contracts::ItemStack&, EntityKind&, FishPayload&,
                       contracts::ComponentPatch&, std::uint32_t&)> load_fish_bucket;
    std::map<std::string, std::vector<std::uint32_t>, std::less<>> block_tags;
    // Item block_state properties for placement. An absent or removed
    // component yields no overrides. An invalid patch yields nullopt.
    using BlockProperties = std::vector<std::pair<std::string, std::string>>;
    std::function<std::optional<BlockProperties>(const contracts::ComponentPatch&)> block_state_of;
    // Effects in impact order, with durations already scaled for a
    // projectile. An absent color leaves the default arrow appearance.
    struct ArrowEffects {
        ItemEffects effects;
        std::optional<std::int32_t> color{};
        // A marked stack may be consumed and still disallow recovery.
        bool intangible{};
    };
    // Both variants fire a regular arrow with a single custom effect.
    // The server supplies the release-specific serialized item stacks.
    contracts::ItemStack stray_arrow{}, bogged_arrow{};
    // Their drops are tipped arrows with a preset potion.
    contracts::ItemStack stray_drop{}, bogged_drop{};
    // No value for invalid ammunition or unsupported components.
    std::function<std::optional<ArrowEffects>(const contracts::ItemStack&)> arrow_effects_of;
    // Fully qualified entity type tags whose resolved members include the player.
    std::set<std::string, std::less<>> player_type_tags;
    // Sorted entity registry ids for equippable.allowed_entities holder sets.
    std::map<std::string, std::vector<std::int32_t>, std::less<>> equipment_entity_tags;
    // Effects before distance attenuation. Water is distinct from a valid
    // empty potion. An invalid stack or payload has no projection.
    struct SplashEffects {
        ItemEffects effects;
        std::uint32_t color{};
        bool water{};
        bool instant{};
        // Only the dose and duration multiplier survive in a lingering cloud.
        contracts::ItemStack cloud_item{};
    };
    std::function<std::optional<SplashEffects>(const contracts::ItemStack&)> lingering_effects_of;
    std::function<std::optional<SplashEffects>(const contracts::ItemStack&)> splash_effects_of;
    // An active registry index, duration in whole ticks before the
    // jukebox's 20-tick end delay, and comparator output.
    struct JukeboxSong {
        std::int32_t index{}, duration{};
        std::uint8_t signal{};
        [[nodiscard]] bool valid() const noexcept { return index >= 0 && duration >= 0 && signal <= 15; }
        bool operator==(const JukeboxSong&) const = default;
    };
    std::function<std::optional<JukeboxSong>(const contracts::ItemStack&)> jukebox_song;
    // Resolve in the active instrument registry, including inline sounds.
    std::function<std::optional<contracts::Instrument>(const contracts::ItemStack&)> instrument_of;
    // Ordered instrument choices from the two active goat horn tags.
    std::array<std::vector<contracts::ComponentPatch>, 2> goat_horns;
    // Only a water base with no added effects can fill a cauldron or make mud.
    std::function<bool(const contracts::ComponentPatch&)> water_bottle;
    std::function<std::optional<contracts::ComponentPatch>(const contracts::ComponentPatch&)> washed_banner;
};

// A map's data by its id (null for an id no map has), for map extending:
// without a lookup a map amid paper makes nothing.
struct MapData;
using MapLookup = std::function<const MapData*(std::int32_t)>;

// What a crafting grid makes with the data packs: the result of the first
// matching recipe in id order (recipes::id_before), a special one
// (recipes::Special) or another; empty when nothing matches. A crafter's
// window shows it.
contracts::ItemStack crafted(const GameData& data, const recipes::Grid& grid, const MapLookup& maps = {}, bool late = true);

} // namespace circuit::gameplay
