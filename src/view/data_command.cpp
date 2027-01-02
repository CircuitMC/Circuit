// SPDX-License-Identifier: AGPL-3.0-only
#include "../server/implicit_block_data.hpp"
#include "../server/editor_data.hpp"
#include "data_command.hpp"
#include "../server/anvil_locator.hpp"
#include "../server/anvil_tags.hpp"
#include "../server/anvil_player_effects.hpp"
#include "../server/anvil_equipped.hpp"
#include "../server/command_data.hpp"
#include "../server/hive_data.hpp"
#include "../server/heart_data.hpp"
#include "pot_data.hpp"
#include "campfire_data.hpp"
#include "trial_data.hpp"
#include "../server/sign_data.hpp"
#include "../server/banner_io.hpp"
#include "../server/sensor_data.hpp"
#include "../server/wire.hpp"
#include "entity_data.hpp"
#include "../server/entity_target.hpp"
#include "../server/anvil_animals.hpp"
#include "../server/world_codec.hpp"
#include <circuit/runtime/engine.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <algorithm>
#include <utility>
#include "village_label.hpp"
#include "../server/container_command.hpp"
#include "../server/item_argument.hpp"
#include "../server/item_name.hpp"
#include "../server/item_predicate.hpp"
#include "../server/storage_order.hpp"
#include <circuit/gameplay/items.hpp>
#include <charconv>
#include <cmath>
#include <format>

namespace circuit::view {
namespace {
using namespace command_feedback;
using namespace contracts;

Tag wrap(Tag value) {
    auto t = Tag::compound();
    t.set("", std::move(value));
    return t;
}

Tag reply(std::string key, Tag values) {
    auto t = Tag::compound();
    if (!values.items().empty()) t.set("with", std::move(values));
    t.set("translate", Tag::string(std::move(key)));
    return t;
}

Tag label(std::string_view color, std::string text) {
    auto t = Tag::compound();
    t.set("color", Tag::string(std::string(color)));
    t.set("text", Tag::string(std::move(text)));
    return t;
}

Tag parts(Tag extra, std::string prefix = {}) {
    auto t = Tag::compound();
    t.set("extra", std::move(extra));
    t.set("text", Tag::string(std::move(prefix)));
    return t;
}

struct SavedItems {
    const server::Wire& wire;
    const protocol::ContentTables& tables;
    std::size_t budget{32767};

    std::optional<Tag> entry(const ItemStack& item, std::optional<std::int8_t> slot = {}) {
        if (item.components.value_bytes() > budget) return {};
        budget -= item.components.value_bytes();
        auto patch = server::item_components(item, tables, wire.components(), wire.component_context(),
                                             server::ItemComponentUse::inspection);
        if (!patch) return {};
        const bool custom = !patch->keys().empty();
        // Both releases build the outer component map in a fresh compound.
        // A legacy copy's smaller table would put cooldown before instrument.
        if (custom) *patch = server::storage_order(*patch, false, false);
        auto t = Tag::compound();
        // A 769 slotted entry uses a different field order from the bare
        // selected item. In 772 both put the component patch first.
        const bool first = wire.protocol() == 772 || !slot;
        if (first && custom) t.set("components", std::move(*patch));
        t.set("count", Tag::int_(item.count));
        if (slot) t.set("Slot", Tag::byte(*slot));
        if (!first && custom) t.set("components", std::move(*patch));
        t.set("id", Tag::string(std::string(gameplay::items::info(item.item)->name)));
        return t;
    }

    std::optional<Tag> player(const gameplay::PlayerInventory& inv, std::uint8_t held, std::string_view field) {
        if (held >= 9) return {};
        auto root = Tag::compound();
        if (field == "ShoulderEntityLeft" || field == "ShoulderEntityRight") {
            const auto* bird = inv.on_shoulder(field == "ShoulderEntityRight");
            if (!bird) return root;
            const auto bundle = contracts::BundleRegistry::select_for_replay(
                wire.protocol() == 769 ? "java-1.21.4" : "java-1.21.8", portal_rules);
            if (!bundle) return {};
            auto tag = server::anvil::equipped::shoulder(*bird, **bundle,
                [&](const ItemStack& item) { return entry(item); });
            if (!tag) return {};
            root.set(std::string(field), server::storage_order(*tag, false));
        } else if (field == "SelectedItemSlot") {
            root.set("SelectedItemSlot", Tag::int_(held));
        } else if (field == "SelectedItem") {
            const auto& stack = inv.slots[hotbar_first + held];
            if (!stack.empty()) {
                auto item = entry(stack);
                if (!item) return {};
                root.set("SelectedItem", std::move(*item));
            }
        } else if (field == "Inventory" || field == "EnderItems") {
            auto list = Tag::list(TagType::compound);
            const auto append = [&](int number, std::int8_t slot) {
                const auto* stack = server::ItemSlot{number}.read(inv, held);
                if (!stack) return false;
                if (stack->empty()) return true;
                auto item = entry(*stack, slot);
                if (!item) return false;
                list.push(std::move(*item));
                return true;
            };
            if (field == "EnderItems") {
                for (int i = 0; i < ender_slots; ++i)
                    if (!append(200 + i, i)) return {};
            } else {
                for (int i = 0; i < hotbar_first; ++i)
                    if (!append(i, i)) return {};
                if (wire.protocol() == 769) {
                    for (int i = 100; i <= 103; ++i)
                        if (!append(i, i)) return {};
                    if (!append(99, -106)) return {};
                }
            }
            root.set(std::string(field), std::move(list));
        } else if (field == "equipment") {
            // The new save shape omits an empty equipment compound. A
            // single missing slot inside a nonempty compound has a
            // different failing path. Use the observed field order.
            if (wire.protocol() == 772) {
                struct Part { std::string_view name; int number; };
                constexpr Part parts[] = {{"head", 103}, {"feet", 100}, {"chest", 102},
                                          {"saddle", 106}, {"legs", 101}, {"body", 105}, {"offhand", 99}};
                auto equipment = Tag::compound();
                for (const auto& part : parts) {
                    const auto* stack = server::ItemSlot{part.number, part.number >= 105}.read(inv, held);
                    if (!stack) return {};
                    if (stack->empty()) continue;
                    auto item = entry(*stack);
                    if (!item) return {};
                    equipment.set(std::string(part.name), std::move(*item));
                }
                if (!equipment.keys().empty()) root.set("equipment", std::move(equipment));
            }
        } else return {};
        return root;
    }
};

Tag coordinates(BlockPos p) {
    return Tag::int_array({p.x, p.y, p.z});
}

Tag spawn_data(const gameplay::PlayerAvatar& avatar, bool modern) {
    auto root = Tag::compound();
    if (!avatar.respawn) return root;
    const auto& point = *avatar.respawn;
    const auto world = std::string(dimension_name(point.dimension));
    if (modern) {
        // The compact record omits defaults, even for a forced point.
        auto saved = Tag::compound();
        saved.set("pos", coordinates(point.position));
        if (point.forced) saved.set("forced", Tag::boolean(true));
        if (point.angle != 0) saved.set("angle", Tag::float_(point.angle));
        if (point.dimension != DimensionId::overworld) saved.set("dimension", Tag::string(world));
        root.set("respawn", std::move(saved));
    } else {
        root.set("SpawnX", Tag::int_(point.position.x));
        root.set("SpawnY", Tag::int_(point.position.y));
        root.set("SpawnZ", Tag::int_(point.position.z));
        root.set("SpawnAngle", Tag::float_(point.angle));
        root.set("SpawnForced", Tag::boolean(point.forced));
        root.set("SpawnDimension", Tag::string(world));
    }
    return root;
}

// Project only the requested root from the last published avatar. A whole
// player save contains additional state that is not available to this view.
std::optional<Tag> player_field(const gameplay::PlayerInventory& player, std::string_view key, bool modern,
                                bool one_effect = false) {
    if (!player.avatar) return {};
    const auto& avatar = *player.avatar;
    const auto& living = avatar.living;
    Tag value;
    if (key == "locator_bar_icon" || key == "attributes") {
        auto record = Tag::compound();
        if (key == "attributes") {
            const auto bundle = BundleRegistry::select_for_replay(modern ? "java-1.21.8" : "java-1.21.4", portal_rules);
            if (!bundle || avatar.held > 8) return {};
            server::anvil::players::write_effects(player, record, **bundle);
        }
        if (modern) server::anvil::locator::write(record, avatar.locator.read());
        auto selected = Tag::compound();
        if (const auto* field = record.find(key)) selected.set(std::string(key), *field);
        return selected;
    }
    if (key == "Tags") {
        auto record = Tag::compound();
        server::anvil::write_entity_tags(record, avatar.labels);
        return record;
    }
    if (key == "XpLevel") value = Tag::int_(player.xp_level);
    else if (key == "XpTotal") value = Tag::int_(player.xp_total);
    else if (key == "XpSeed") value = Tag::int_(player.xp_seed);
    else if (key == "XpP") value = Tag::float_(player.xp_progress);
    else if (key == "UUID") {
        const auto [hi, lo] = player.player;
        if (!hi && !lo) return {};
        value = Tag::int_array({static_cast<std::int32_t>(hi >> 32), static_cast<std::int32_t>(hi),
                                static_cast<std::int32_t>(lo >> 32), static_cast<std::int32_t>(lo)});
    } else if (key == "TicksFrozen") {
        if (living.frozen_ticks <= 0) return Tag::compound();
        value = Tag::int_(living.frozen_ticks);
    } else if (key == "active_effects") {
        if (living.effects.empty()) return Tag::compound();
        // The live state retains effect id order. It cannot recover the
        // release's iteration order when multiple effects are present. A
        // path that names one of them does not depend on the order.
        if (living.effects.size() != 1 && !one_effect) return {};
        value = Tag::list(TagType::compound);
        for (const auto& one : living.effects) {
            auto effect = server::anvil::livestock::effect_record(one);
            if (!effect) return {};
            value.push(server::storage_order(*effect, false));
        }
    } else if (key == "Health") value = Tag::float_(living.health);
    else if (key == "AbsorptionAmount") value = Tag::float_(living.absorption);
    else if (key == "Air" || key == "Fire") {
        const auto ticks = key == "Air" ? living.air : living.fire_ticks;
        if (!std::in_range<std::int16_t>(ticks)) return {};
        value = Tag::short_(static_cast<std::int16_t>(ticks));
    } else if (key == "foodLevel") value = Tag::int_(avatar.food);
    else if (key == "foodSaturationLevel") value = Tag::float_(avatar.saturation);
    else if (key == "foodExhaustionLevel") value = Tag::float_(avatar.exhaustion);
    else if (key == "foodTickTimer") value = Tag::int_(avatar.food_timer);
    else if (key == "sleeping_pos" || key == "SleepingX" || key == "SleepingY" || key == "SleepingZ") {
        // One position since 1.21.5, three numbers before.
        if (!avatar.sleeping_at || modern != (key == "sleeping_pos")) return Tag::compound();
        const auto at = *avatar.sleeping_at;
        value = modern ? coordinates(at) : Tag::int_(key == "SleepingX" ? at.x : key == "SleepingY" ? at.y : at.z);
    } else if (key == "SleepTimer") value = Tag::short_(avatar.sleep_timer);
    else if (key == "playerGameType") value = Tag::int_(avatar.game_mode);
    else if (key == "Dimension") value = Tag::string(std::string(dimension_name(avatar.dimension)));
    else if (key == "OnGround") value = Tag::byte(avatar.on_ground);
    else if (key == "FallFlying") value = Tag::boolean(avatar.glide.has_value());
    else if (key == "Motion" && avatar.glide) {
        // Movement packet deltas are not the velocity from a player save.
        // Only an active glide retains the full vector in these snapshots.
        const auto& motion = avatar.glide->motion;
        value = Tag::list(TagType::double_);
        for (const auto n : {motion.x, motion.y, motion.z}) value.push(Tag::double_(n));
    } else if (key == "PortalCooldown") value = Tag::int_(avatar.portal.cooldown);
    else if (key == "seenCredits") value = Tag::byte(avatar.seen_credits);
    else if (key == "respawn" || key == "SpawnX" || key == "SpawnY" || key == "SpawnZ" ||
             key == "SpawnAngle" || key == "SpawnForced" || key == "SpawnDimension")
        return spawn_data(avatar, modern);
    else if (key == "LastDeathLocation") {
        if (!avatar.last_death) return Tag::compound();
        value = Tag::compound();
        value.set("pos", coordinates(avatar.last_death->position));
        value.set("dimension", Tag::string(std::string(dimension_name(avatar.last_death->dimension))));
    } else if (key == "FallDistance" || key == "fall_distance") {
        if (modern != (key == "fall_distance")) return Tag::compound();
        value = modern ? Tag::double_(avatar.fall_distance) : Tag::float_(static_cast<float>(avatar.fall_distance));
    } else if (key == "Pos") {
        value = Tag::list(TagType::double_);
        for (auto n : {avatar.position.x, avatar.position.y, avatar.position.z}) value.push(Tag::double_(n));
    } else if (key == "Rotation") {
        value = Tag::list(TagType::float_);
        value.push(Tag::float_(avatar.yaw));
        value.push(Tag::float_(avatar.pitch));
    } else return {};
    auto root = Tag::compound();
    root.set(std::string(key), std::move(value));
    return root;
}

// Project the saved list, not the combined chest menu. Empty slots are
// absent and the Slot field still identifies the physical position.
std::optional<Tag> inventory(const gameplay::BlockEntity& box, BlockPos pos, const server::Wire& wire,
                             const protocol::ContentTables& tables) {
    const bool modern = wire.protocol() == 772;
    if (!box.saved.empty())
        if (auto flag = server::banners::data(box.saved, wire.protocol(), pos)) return flag;
    if (box.trial) return saved_trial_data(box, pos, wire);
    if (box.gateway) return server::gateway_data(*box.gateway, wire.protocol(), pos);
    if (box.program) return server::command_block_data(*box.program, wire.protocol(), pos);
    if (box.editor) return server::editor_data(box.editor, wire.protocol(), pos);
    const auto with_components = [&](Tag& root, std::uint16_t item) {
        if (!modern && box.components.empty()) return true;
        auto extra = server::item_components({item, 1, 0, box.components}, tables, wire.components(),
                                             wire.component_context(), server::ItemComponentUse::inspection);
        if (!extra) return false;
        root.set("components", server::storage_order(*extra, false, false));
        return true;
    };
    const auto record = [&](std::optional<Tag> root, std::uint16_t item) -> std::optional<Tag> {
        if (root && !box.components.empty() && !with_components(*root, item)) return {};
        return root;
    };
    if (box.sensor) return record(server::sensor_data(*box.sensor, wire.protocol(), pos),
        box.sensor->calibrated ? gameplay::items::calibrated_sculk_sensor : gameplay::items::sculk_sensor);
    if (box.sign) return record(server::sign_data(*box.sign, wire.protocol(), pos),
        box.sign->hanging ? gameplay::items::oak_hanging_sign : gameplay::items::oak_sign);
    if (box.conduit) return record(server::conduit_data(*box.conduit, wire.protocol(), pos), gameplay::items::conduit);
    if (box.kind == gameplay::BlockType::comparator) {
        auto root = Tag::compound();
        root.set("id", Tag::string("minecraft:comparator"));
        root.set("x", Tag::int_(pos.x));
        root.set("y", Tag::int_(pos.y));
        root.set("z", Tag::int_(pos.z));
        root.set("OutputSignal", Tag::int_(box.signal));
        if (!with_components(root, gameplay::items::comparator)) return {};
        return root;
    }
    if (box.campfire) return campfire_data(box.slots, wire, &box, pos);
    if (box.hive) {
        auto root = server::hive_tag(*box.hive, wire.protocol());
        root.set("x", Tag::int_(pos.x));
        root.set("y", Tag::int_(pos.y));
        root.set("z", Tag::int_(pos.z));
        return record(std::move(root), gameplay::items::beehive);
    }
    if (box.heart) {
        auto root = server::heart_tag(*box.heart, wire.protocol());
        root.set("x", Tag::int_(pos.x));
        root.set("y", Tag::int_(pos.y));
        root.set("z", Tag::int_(pos.z));
        return root;
    }
    if (box.treasure) return record(excavation_data(box.treasure, wire, pos), gameplay::items::suspicious_sand);
    if (box.pot_sherds) return pot_data(box, wire, pos);
    if (box.jukebox_ticks) {
        if (!box.valid_jukebox()) return {};
        auto root = Tag::compound();
        if (box.playing()) root.set("ticks_since_song_started", Tag::long_(*box.jukebox_ticks));
        if (!with_components(root, gameplay::items::jukebox)) return {};
        root.set("x", Tag::int_(pos.x));
        root.set("y", Tag::int_(pos.y));
        root.set("z", Tag::int_(pos.z));
        root.set("id", Tag::string("minecraft:jukebox"));
        if (const auto& disc = box.slots.front(); !disc.empty()) {
            auto item = SavedItems{wire, tables}.entry(disc);
            if (!item) return {};
            root.set("RecordItem", std::move(*item));
        }
        return root;
    }
    std::string_view id;
    switch (box.kind) {
    case gameplay::BlockType::chest: id = "minecraft:chest"; break;
    case gameplay::BlockType::chiseled_bookshelf: id = "minecraft:chiseled_bookshelf"; break;
    case gameplay::BlockType::brewing_stand: id = "minecraft:brewing_stand"; break;
    case gameplay::BlockType::furnace: id = "minecraft:furnace"; break;
    case gameplay::BlockType::crafter: id = "minecraft:crafter"; break;
    case gameplay::BlockType::barrel: id = "minecraft:barrel"; break;
    case gameplay::BlockType::dispenser: id = "minecraft:dispenser"; break;
    case gameplay::BlockType::hopper: id = "minecraft:hopper"; break;
    case gameplay::BlockType::shulker_box: id = "minecraft:shulker_box"; break;
    default: return {};
    }
    if (!box.saved.empty() || !box.components.empty() || box.slots.size() != gameplay::container_size(box.kind)) return {};
    if (box.loot) {
        if (!box.valid_loot()) return {};
        auto root = Tag::compound();
        root.set("LootTable", Tag::string(std::string(box.loot.id())));
        if (modern) root.set("components", Tag::compound());
        root.set("x", Tag::int_(pos.x));
        root.set("y", Tag::int_(pos.y));
        root.set("z", Tag::int_(pos.z));
        root.set("id", Tag::string(std::string(id)));
        if (box.kind == gameplay::BlockType::hopper) root.set("TransferCooldown", Tag::int_(box.cooldown));
        if (box.loot.seed) root.set("LootTableSeed", Tag::long_(box.loot.seed));
        return root;
    }
    auto list = Tag::list(TagType::compound);
    SavedItems saved{wire, tables};
    for (std::size_t i = 0; i < box.slots.size(); ++i) {
        if (box.slots[i].empty()) continue;
        auto item = saved.entry(box.slots[i], static_cast<std::int8_t>(i));
        if (!item) return {};
        list.push(std::move(*item));
    }
    auto root = Tag::compound();
    if (box.kind == gameplay::BlockType::chiseled_bookshelf)
        root.set("last_interacted_slot", Tag::int_(box.signal - 1));
    if (modern) root.set("components", Tag::compound());
    root.set("x", Tag::int_(pos.x));
    root.set("y", Tag::int_(pos.y));
    // An empty shulker box has no list, unlike the other containers.
    if (box.kind != gameplay::BlockType::shulker_box || !list.items().empty()) root.set("Items", std::move(list));
    if (box.kind == gameplay::BlockType::brewing_stand) {
        root.set("BrewTime", Tag::short_(static_cast<std::int16_t>(box.cook_time)));
        root.set("Fuel", Tag::byte(static_cast<std::int8_t>(box.lit_time)));
    } else if (box.kind == gameplay::BlockType::furnace) {
        auto recipes = Tag::compound();
        for (const auto& [id, count] : box.recipes_used) recipes.set(id, Tag::int_(count));
        root.set("RecipesUsed", std::move(recipes));
        root.set("cooking_time_spent", Tag::short_(static_cast<std::int16_t>(box.cook_time)));
        root.set("cooking_total_time", Tag::short_(static_cast<std::int16_t>(box.cook_total)));
        root.set("lit_time_remaining", Tag::short_(static_cast<std::int16_t>(box.lit_time)));
        root.set("lit_total_time", Tag::short_(static_cast<std::int16_t>(box.lit_total)));
    } else if (box.kind == gameplay::BlockType::crafter) {
        std::vector<std::int32_t> disabled;
        for (int i = 0; i < 9; ++i)
            if (box.disabled >> i & 1) disabled.push_back(i);
        root.set("disabled_slots", Tag::int_array(std::move(disabled)));
        root.set("crafting_ticks_remaining", Tag::int_(box.crafting_ticks));
        root.set("triggered", Tag::int_(0));
    }
    root.set("z", Tag::int_(pos.z));
    root.set("id", Tag::string(std::string(id)));
    if (box.kind == gameplay::BlockType::hopper) root.set("TransferCooldown", Tag::int_(box.cooldown));
    return root;
}

bool simple(std::string_view name) {
    return !name.empty() && name.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-+")
                               == std::string_view::npos;
}

// Keys shown without quotation marks may also contain dots.
constexpr std::string_view bare_key = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-+.";

// Match a field path and list or position selectors. Missing
// fields prune that branch before checking whether the result is unique.
struct Selection {
    std::vector<const Tag*> matches;
    std::vector<Tag> position;
    std::string_view missing{};
    bool select(const Tag& root, std::string_view path, bool player, bool stacks, bool modern, bool actor) {
        matches.push_back(&root);
        const auto original = path;
        const auto checkpoint = [&] {
            if (matches.empty() && missing.empty())
                missing = original.substr(0, original.size() - path.size());
        };
        for (unsigned depth = 0; !path.empty(); ++depth) {
            if (depth >= (stacks ? 72u : 8u)) return false;
            std::string_view key;
            if (path.front() == '"') {
                const auto end = path.find('"', 1);
                if (end == path.npos || end == 1) return false;
                key = path.substr(1, end - 1);
                if (key.contains('\\')) return false;
                path.remove_prefix(end + 1);
            } else {
                key = path.substr(0, path.find_first_of(".["));
                // Such as minecraft:damage.
                if (key.empty() || key.find_first_of(" \"'{}]") != key.npos) return false;
                path.remove_prefix(key.size());
            }
            for (auto& value : matches) value = value->type() == TagType::compound ? value->find(key) : nullptr;
            std::erase(matches, nullptr);
            checkpoint();
            if (path.starts_with('[')) {
                const bool slots = !actor && !depth && (player ? key == "Inventory" || key == "EnderItems" : key == "Items");
                const bool attributes = !depth && (actor || player) && key == "attributes";
                const bool effect = !actor && player && !depth && key == "active_effects";
                const bool vector = !actor && player && (key == "Pos" || key == "Motion" || key == "Rotation" || effect);
                const bool location = actor ? matches.empty() || (matches.size() == 1 && matches.front()->type() == TagType::int_array) :
                    (effect && matches.empty()) || (player && ((!depth && key == "UUID") ||
                    (depth == 1 && key == "pos" &&
                     (original.starts_with("respawn.") || original.starts_with("LastDeathLocation.")))));
                const bool child = ((stacks && (depth || actor)) || attributes ||
                                    (player && original.starts_with("attributes["))) &&
                                   matches.size() == 1 && matches.front()->type() == TagType::list;
                if (!location && !child && (depth || (!slots && !vector) || matches.size() != 1)) return false;
                const auto end = path.find(']');
                if (end == path.npos) return false;
                auto index = path.substr(1, end - 1);
                // Keep the extracted integer tags alive through formatting.
                // A missing parent keeps its own shorter error path.
                if (location && !matches.empty()) {
                    if (matches.size() != 1 || matches.front()->type() != TagType::int_array) return false;
                    position.clear();
                    for (auto n : matches.front()->array()) position.push_back(Tag::int_(static_cast<std::int32_t>(n)));
                }
                if (location && matches.empty()) position.clear();
                const auto& list = location ? position : matches.front()->items();
                matches.clear();
                const auto element = [&](const Tag& item) {
                    return modern && child ? &server::storage_element(item) : &item;
                };
                if (index.empty()) {
                    for (const Tag& item : list) matches.push_back(element(item));
                } else if ((attributes || (original.starts_with("attributes[") && key == "modifiers") ||
                            key == "active_effects") && index.starts_with('{')) {
                    const auto match = server::storage_literal(index, modern);
                    const auto* id = match ? match->find("id") : nullptr;
                    if (!id || id->type() != TagType::string || match->keys().size() != 1) return false;
                    for (const auto& item : list)
                        if (const auto* name = item.find("id"); name && *name == *id) matches.push_back(&item);
                } else {
                    const bool byte_slot = index.ends_with("b}");
                    const bool slot = index.starts_with("{Slot:") && (byte_slot || (player && index.ends_with('}')));
                    if (slot) {
                        index.remove_prefix(6);
                        index.remove_suffix(byte_slot ? 2 : 1);
                    }
                    int n{};
                    const auto [last, ec] = std::from_chars(index.data(), index.data() + index.size(), n);
                    if (ec != std::errc{} || last != index.data() + index.size()) return false;
                    if (slot) {
                        // An untyped integer does not match an NBT byte.
                        if (byte_slot && (n < -128 || n > 127)) return false;
                        for (const Tag& item : list)
                            if (slots && byte_slot && item.find("Slot")->integer() == n) matches.push_back(&item);
                    } else {
                        if (n < 0) n += static_cast<int>(list.size());
                        if (n >= 0 && std::cmp_less(n, list.size())) matches.push_back(element(list[n]));
                    }
                }
                path.remove_prefix(end + 1);
                checkpoint();
            }
            if (path.empty()) break;
            if (!path.starts_with('.') || path.size() == 1) return false;
            path.remove_prefix(1);
        }
        return true;
    }
};

// Bound both the returned text and its structured decoration. A value
// outside this SNBT subset is refused rather than silently shortened.
struct Display {
    bool avatar{};
    bool storage{};
    bool stacks{};
    bool modern{};
    Tag extra = Tag::list(TagType::compound);
    std::size_t budget = 16384;
    void literal(std::string text) { extra.push(wrap(Tag::string(std::move(text)))); }
    bool text(std::string_view s) {
        if (s.size() > budget || s.find_first_of("\\\"'") != s.npos ||
            std::ranges::any_of(s, [](unsigned char c) { return c < 32 || c == 127; })) return false;
        budget -= s.size();
        return true;
    }
    // The quotation mark and the text between two of them.
    std::optional<std::pair<char, std::string>> escape(std::string_view value) {
        if (value.size() > budget) return {};
        const auto quote = value.find_first_of("'\"");
        const char delimiter = quote != value.npos && value[quote] == '"' ? '\'' : '"';
        std::string escaped;
        for (const unsigned char c : value) {
            // The grammar of 1.21.8 has escapes for these.
            constexpr std::string_view controls = "\b\f\n\r\t", names = "bfnrt";
            if (const auto at = controls.find(static_cast<char>(c)); modern && at != controls.npos) {
                (escaped += '\\') += names[at];
                continue;
            }
            if (c < 32 || c == 127) return {};
            if (c == delimiter || c == '\\') escaped.push_back('\\');
            escaped.push_back(static_cast<char>(c));
        }
        if (escaped.size() > budget) return {};
        budget -= escaped.size();
        return std::pair{delimiter, std::move(escaped)};
    }
    // Render the shortest round-trip value in its original precision.
    // The SNBT exponent threshold and spelling differ from general format.
    template<class T>
    bool floating(T value, const char* suffix) {
        if (!std::isfinite(value)) return false;
        const auto magnitude = std::abs(value);
        const bool scientific = magnitude != 0 && (magnitude < T(0.001) || magnitude >= T(1e7));
        char buffer[64];
        const auto format = scientific ? std::chars_format::scientific : std::chars_format::fixed;
        const auto [end, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value, format);
        if (ec != std::errc{}) return false;
        const auto split = std::find(buffer, end, 'e');
        std::string text(buffer, split);
        if (!text.contains('.')) text += ".0";
        if (split != end) {
            auto first = split + 1;
            if (first != end && *first == '+') ++first;
            int exponent{};
            const auto [next, error] = std::from_chars(first, end, exponent);
            if (error != std::errc{} || next != end) return false;
            text += "E" + std::to_string(exponent);
        }
        extra.push(label("gold", std::move(text)));
        extra.push(label("red", suffix));
        return true;
    }
    bool append(const Tag& t, unsigned depth = 0) {
        // An indexed child adds a list, a row, an item and a component
        // compound. Allow all 16 layers plus the surrounding inventory.
        if (depth > (stacks ? 72u : 8u) || extra.items().size() >= 2048) return false;
        switch (t.type()) {
        case TagType::int_:
        case TagType::byte_:
        case TagType::short_:
        case TagType::long_:
            extra.push(label("gold", std::to_string(t.integer())));
            if (t.type() != TagType::int_)
                extra.push(label("red", t.type() == TagType::byte_ ? "b" : t.type() == TagType::short_ ? "s" : "L"));
            return true;
        case TagType::float_:
            // An item can store a saturation Float rounded from a very
            // large Double. Numeric queries still reject nonfinite results.
        case TagType::double_: {
            const bool narrow = t.type() == TagType::float_;
            if ((stacks || storage) && std::isinf(t.real())) {
                extra.push(label("gold", t.real() < 0 ? "-Infinity" : "Infinity"));
                extra.push(label("red", narrow ? "f" : "d"));
                return true;
            }
            if (!stacks && !avatar && !storage) return false;
            return narrow ? floating(static_cast<float>(t.real()), "f") : floating(t.real(), "d");
        }
        case TagType::byte_array:
        case TagType::long_array:
        case TagType::int_array: {
            const auto type = t.type();
            if (!stacks && !storage && (!avatar || type != TagType::int_array ||
                (t.array().size() != 3 && t.array().size() != 4))) return false;
            if (t.array().size() > 512) return false;
            literal("[");
            const auto kind = type == TagType::int_array ? "I" : type == TagType::byte_array ? "B" : "L";
            extra.push(label("red", kind));
            literal(";");
            for (std::size_t i = 0; i < t.array().size(); ++i) {
                if (i) literal(",");
                literal(" ");
                extra.push(label("gold", std::to_string(t.array()[i])));
                if (type != TagType::int_array) extra.push(label("red", kind));
            }
            literal("]");
            return true;
        }
        case TagType::string:
            if (stacks || storage) {
                auto written = escape(t.text());
                if (!written) return false;
                literal(std::string(1, written->first));
                extra.push(label("green", std::move(written->second)));
                literal(std::string(1, written->first));
                return true;
            }
            if (!text(t.text())) return false;
            literal("\"");
            extra.push(label("green", t.text()));
            literal("\"");
            return true;
        case TagType::compound:
        case TagType::list:
            break;
        default: return false;
        }
        const bool list = t.type() == TagType::list;
        if (t.items().empty()) {
            literal(list ? "[]" : "{}");
            return true;
        }
        literal(list ? "[" : "{");
        for (std::size_t i = 0; i < t.items().size(); ++i) {
            if (i) literal(", ");
            if (!list) {
                const auto& key = t.keys()[i];
                const auto written = escape(key);
                if (!written) return false;
                auto name = label("aqua", written->second);
                if (!simple(key) && (key.empty() || key.find_first_not_of(bare_key) != key.npos)) {
                    const std::string mark(1, written->first);
                    auto quoted = Tag::list(TagType::compound);
                    quoted.push(std::move(name));
                    quoted.push(wrap(Tag::string(mark)));
                    name = parts(std::move(quoted), mark);
                }
                extra.push(std::move(name));
                literal(": ");
            }
            const auto& item = t.items()[i];
            const bool mixed = list && (storage || (stacks && modern));
            if (!append(mixed ? server::storage_element(item) : item, depth + 1)) return false;
        }
        literal(list ? "]" : "}");
        return true;
    }

    std::optional<Tag> render(const Tag& t) {
        if ((t.type() == TagType::list || t.type() == TagType::compound) && t.items().empty())
            return parts(strings({t.type() == TagType::list ? "[]" : "{}"}));
        if (!append(t) || extra.items().size() > 2048) return {};
        // A list of empty equipment slots contains punctuation only.
        // A homogeneous list of strings carries no compound wrappers.
        if (std::ranges::all_of(extra.items(), [](const Tag& child) {
                return child.keys().size() == 1 && child.keys().front().empty() &&
                       child.items().front().type() == TagType::string;
            })) {
            auto plain = Tag::list(TagType::string);
            for (const auto& child : extra.items()) plain.push(child.items().front());
            return parts(std::move(plain));
        }
        return parts(std::move(extra));
    }
};

Tag error(std::string key, Tag values = {}) {
    auto extra = Tag::list(TagType::compound);
    extra.push(reply(std::move(key), std::move(values)));
    auto line = Tag::compound();
    line.set("color", Tag::string("red"));
    line.set("extra", std::move(extra));
    line.set("text", Tag::string(""));
    return line;
}

Tag unsupported(bool player) {
    return protocol::nbt::colored_text(player ? "Unsupported player data query." : "Unsupported block data query.", "red");
}

enum class Record { block, inventory, avatar, storage, entity };

Tag unsupported_entity() {
    return protocol::nbt::colored_text("Unsupported entity data query.", "red");
}

Tag describe(const Tag& value, std::string_view path, std::optional<std::string_view> multiplier,
             Tag subject, Record record, bool modern = false, std::optional<int> stored = {}) {
    const bool storage = record == Record::storage;
    const bool player = record != Record::block;
    const auto unavailable = [&] {
        if (record == Record::entity) return unsupported_entity();
        return storage ? protocol::nbt::colored_text("Unsupported storage query.", "red") : unsupported(player);
    };
    auto values = Tag::list(TagType::compound);
    if (multiplier) values.push(wrap(Tag::string(std::string(path))));
    if (player) values.push(std::move(subject));
    else for (const auto& n : subject.items()) values.push(n);
    if (multiplier) {
        const auto number = *multiplier;
        double scale{};
        const auto [last, ec] = std::from_chars(number.data(), number.data() + number.size(), scale, std::chars_format::fixed);
        if (ec != std::errc{} || last != number.data() + number.size() || !std::isfinite(scale))
            return unavailable();
        const bool real = value.type() == TagType::float_ || value.type() == TagType::double_;
        const auto max_tag = storage || stored || record == Record::entity ? TagType::long_ : TagType::int_;
        if (!real && (value.type() < TagType::byte_ || value.type() > max_tag)) {
            if (player && value.type() != TagType::long_) return error("commands.data.get.invalid", strings({path}));
            return unavailable();
        }
        const auto result = stored ? double(*stored) : std::floor(scale * (real ? value.real() : value.integer()));
        if (!std::isfinite(result) || result < INT32_MIN || result > INT32_MAX || (!stored && std::abs(scale) > INT32_MAX))
            return unavailable();
        values.push(wrap(Tag::string(std::format("{:.2f}", scale))));
        values.push(wrap(Tag::int_(static_cast<std::int32_t>(result))));
        if (storage) return reply("commands.data.storage.get", std::move(values));
        return reply(player ? "commands.data.entity.get" : "commands.data.block.get", std::move(values));
    }
    auto rendered = Display{.avatar = storage || record == Record::avatar, .storage = storage,
                            .stacks = record == Record::inventory || record == Record::block || record == Record::entity,
                            .modern = modern}.render(value);
    if (!rendered) return unavailable();
    values.push(std::move(*rendered));
    if (storage) return reply("commands.data.storage.query", std::move(values));
    return reply(player ? "commands.data.entity.query" : "commands.data.block.query", std::move(values));
}

Tag query(const Tag& root, std::string_view path, std::optional<std::string_view> multiplier,
          Tag subject, Record record, bool modern) {
    const bool player = record != Record::block;
    Selection selected;
    const bool actor = record == Record::entity;
    if (!selected.select(root, path, player, record == Record::inventory || record == Record::block || actor, modern, actor))
        return actor ? unsupported_entity() : unsupported(player);
    if (!selected.missing.empty()) return error("arguments.nbtpath.nothing_found", strings({selected.missing}));
    if (selected.matches.size() != 1) return error("commands.data.get.multiple");
    return describe(*selected.matches.front(), path, multiplier, std::move(subject), record, modern);
}
} // namespace

Tag storage_data_query(const Tag& value, std::string_view id, std::string_view path,
                       std::optional<std::string_view> multiplier, bool modern) {
    return describe(value, path, multiplier, wrap(Tag::string(std::string(id))), Record::storage, modern);
}

std::optional<std::string> storage_text(const Tag& tag) {
    // Diagnostics use compact, key-sorted SNBT. Numeric sources retain
    // their type suffix even when converted to an ordinary string.
    Display text{.avatar = true, .storage = true, .stacks = true};
    if (!text.append(protocol::nbt::canonical(tag))) return {};
    std::string result;
    for (const auto& part : text.extra.items()) {
        if (const auto* literal = part.find("")) {
            auto token = std::string_view(literal->text());
            if (token.ends_with(' ')) token.remove_suffix(1);
            result += token;
        } else if (const auto* field = part.find("text"); field && !part.find("extra")) result += field->text();
        else return {};
    }
    return result;
}

std::optional<Tag> player_data_source(const gameplay::PlayerInventory& player, std::uint8_t held, bool settled,
    std::string_view key, const protocol::ContentTables& tables, const server::Wire& wire) {
    auto root = SavedItems{wire, tables}.player(player, held, key);
    if (!root && settled) root = player_field(player, key, wire.protocol() == 772);
    return root;
}

std::optional<Tag> block_data_source(const gameplay::BlockEntity& box, gameplay::BlockState state, contracts::BlockPos pos,
    const protocol::ContentTables& tables, const server::Wire& wire) {
    if (auto root = inventory(box, pos, wire, tables)) return root;
    // The rest shows what the save would hold.
    const bool modern = wire.protocol() == 772;
    const auto bundle = contracts::BundleRegistry::select_for_replay(modern ? "java-1.21.8" : "java-1.21.4", portal_rules);
    if (!bundle) return {};
    auto saved = server::anvil::write_block_data(**bundle, wire.component_context(), state, box);
    if (!saved) return {};
    // Placement consumes the block state component. Only the remaining
    // components appear on the block in the recorded data queries.
    if (const auto* parts = saved->find("components"); parts && parts->find("minecraft:block_state")) {
        auto root = Tag::compound();
        for (const auto& key : saved->keys())
            if (key != "components") root.set(key, *saved->find(key));
        auto kept = Tag::compound();
        for (const auto& key : parts->keys())
            if (key != "minecraft:block_state") kept.set(key, *parts->find(key));
        if (!kept.keys().empty()) root.set("components", std::move(kept));
        *saved = std::move(root);
    }
    // A plain book can only be put here by command. It has no pages.
    if (state.is(gameplay::BlockType::lectern) && !box.slots.empty() && box.slots.front().item == gameplay::items::book)
        saved->set("Page", Tag::int_(-1));
    saved->set("x", Tag::int_(pos.x));
    saved->set("y", Tag::int_(pos.y));
    saved->set("z", Tag::int_(pos.z));
    if (modern && !saved->find("components")) saved->set("components", Tag::compound());
    return server::storage_order(*saved, false);
}

std::optional<Tag> entity_data_source(const gameplay::Entity& entity, std::string_view key,
    const contracts::VersionBundle& bundle, const protocol::ContentTables& tables,
    const server::Wire& wire, const server::BlockPalette& palette) {
    if (tables.protocol() != bundle.protocol || wire.protocol() != bundle.protocol) return {};
    if (key == "CustomName" && (gameplay::animal_species(entity.kind) ||
        entity.kind == gameplay::EntityKind::endermite || entity.undead_family() || entity.village_family() || entity.fish_family())) {
        if (!bundle.rules || bundle.rules->id != portal_rules || (bundle.protocol != 769 && bundle.protocol != 772) ||
            entity.returns || entity.uuid == circuit::entity::Uuid{} || !entity.matches_kind() ||
            !entity.supports_animal_name(bundle) || !entity.supports_fish(bundle) ||
            (entity.fish_family() && !entity.fish().valid(gameplay::fish_species(entity.kind)))) return {};
        auto out = Tag::compound();
        if (!entity.animal_name().empty()) {
            const auto& text = entity.animal_name().added().front();
            auto saved = wire.components().to_save(text.type, text.value, wire.component_context());
            if (!saved) return {};
            out.set("CustomName", std::move(*saved));
        }
        return out;
    }
    SavedItems items{wire, tables};
    return entity_fields(entity, key, bundle, {
        [&](const ItemStack& item) { return items.entry(item); },
        [&](gameplay::BlockState block) -> std::optional<Tag> {
            const auto state = tables.state(palette.wire(block));
            if (!state) return {};
            auto out = Tag::compound();
            out.set("Name", Tag::string(std::string(state->block)));
            if (!state->properties.empty()) {
                auto properties = Tag::compound();
                for (const auto& [key, value] : state->properties) properties.set(key, Tag::string(value));
                out.set("Properties", std::move(properties));
            }
            return server::storage_order(out, false);
        },
        wire.component_context().painting_name
    });
}

std::optional<Tag> data_entity_name(const gameplay::Entity& entity, const protocol::ContentTables& tables) {
    const bool modern = tables.protocol() == 772;
    const auto type = server::command_entity_type(entity, tables.protocol());
    if (!type.starts_with("minecraft:")) return {};
    if (!entity.animal_name().empty()) {
        protocol::Reader reader(entity.animal_name().added().front().value);
        auto label = protocol::nbt::read_network(reader, {.reject_duplicate_keys = true});
        if (!label || reader.remaining() || (label->type() != TagType::compound && label->type() != TagType::string) ||
            label->find("hoverEvent") || label->find("hover_event") || label->find("insertion")) return {};
        auto decorated = entity_label({entity.uuid.high, entity.uuid.low}, type.substr(10), modern, *label);
        return server::storage_order(decorated, false, false);
    }
    if (entity.village_family()) return command_feedback::village_label(entity, modern);
    if (entity.kind == gameplay::EntityKind::item) {
        const auto* info = gameplay::items::info(entity.item().stack.item);
        if (!info || !info->name.starts_with("minecraft:")) return {};
        return server::storage_order(entity_label({entity.uuid.high, entity.uuid.low}, "item", modern,
                                                  server::dropped_name(entity.item().stack, tables)), false, false);
    }
    if (entity.kind == gameplay::EntityKind::falling_block) {
        const auto block = gameplay::registry_equivalent(entity.falling().carried);
        const auto type = block ? gameplay::registry::block_of(*block) : std::nullopt;
        if (!type) return {};
        auto with = Tag::list(TagType::compound);
        with.push(command_feedback::translated("block.minecraft." + std::string(gameplay::registry::game_name(*type))));
        return entity_label({entity.uuid.high, entity.uuid.low}, "falling_block", modern,
                            command_feedback::translated("entity.minecraft.falling_block_type", std::move(with)));
    }
    return entity_name({entity.uuid.high, entity.uuid.low}, type.substr(10), modern, {});
}

std::optional<Tag> data_get_reply(const server::DataAnswer& answer, const runtime::Engine& engine,
                                  const protocol::ContentTables& tables, Tag shown) {
    Record kind;
    Tag subject;
    if (const auto* id = std::get_if<std::string>(&answer.subject)) {
        kind = Record::storage;
        subject = wrap(Tag::string(*id));
    } else if (const auto* at = std::get_if<BlockPos>(&answer.subject)) {
        kind = Record::block;
        subject = Tag::list(TagType::compound);
        for (auto n : {at->x, at->y, at->z}) subject.push(wrap(Tag::int_(n)));
    } else if (const auto* ref = std::get_if<server::EntityTarget>(&answer.subject)) {
        const auto actor = engine.entity(ref->dimension, ref->id);
        if (!actor || actor->uuid != ref->uuid) return {};
        auto name = shown.type() == TagType::end ? data_entity_name(*actor, tables) : std::optional{std::move(shown)};
        if (!name) return {};
        subject = std::move(*name);
        kind = Record::entity;
    } else {
        if (shown.type() == TagType::end) return {};
        subject = std::move(shown);
        constexpr std::string_view inventory[]{"SelectedItemSlot", "SelectedItem", "Inventory", "EnderItems", "equipment"};
        kind = std::ranges::find(inventory, answer.field) != std::end(inventory) ? Record::inventory : Record::avatar;
    }
    auto label = describe(answer.value, answer.path, answer.scale, std::move(subject), kind,
                          tables.protocol() == 772, answer.result);
    if (!label.find("translate")) return {};
    return label;
}

Tag entity_data_query(std::span<const std::string_view> args, const gameplay::Entity& entity,
    const contracts::VersionBundle& bundle, const protocol::ContentTables& tables,
    const server::Wire& wire, const server::BlockPalette& palette) {
    if (args.size() > 2 || (!args.empty() && args[0].empty()) || tables.protocol() != bundle.protocol ||
        wire.protocol() != bundle.protocol) return unsupported_entity();
    const auto path = args.empty() ? std::string_view{} : args.front();
    const auto scale = args.size() == 2 ? std::optional{args[1]} : std::nullopt;
    const bool modern = bundle.protocol == 772;
    auto key = path.substr(0, path.find_first_of(".["));
    if (key.starts_with('"') && key.ends_with('"') && key.size() >= 2) key = key.substr(1, key.size() - 2);
    const auto root = entity_data_source(entity, key, bundle, tables, wire, palette);
    if (!root) return unsupported_entity();
    auto name = data_entity_name(entity, tables);
    if (!name) return unsupported_entity();
    return query(*root, path, scale, std::move(*name), Record::entity, modern);
}

protocol::nbt::Tag player_data_query(std::span<const std::string_view> args, const gameplay::PlayerInventory& player,
    std::uint8_t held, bool settled, Tag name, const protocol::ContentTables& tables, const server::Wire& wire) {
    if (args.empty() || args.size() > 2 || args[0].empty()) return unsupported(true);
    const auto path = args[0];
    const auto key = path.substr(0, path.find_first_of(".["));
    auto root = SavedItems{wire, tables}.player(player, held, key);
    const auto record = root ? Record::inventory : Record::avatar;
    if (!root && settled) root = player_field(player, key, wire.protocol() == 772, path.starts_with("active_effects[{id:"));
    if (!root) return unsupported(true);
    return query(*root, path, args.size() == 2 ? std::optional{args[1]} : std::nullopt, std::move(name), record, wire.protocol() == 772);
}

protocol::nbt::Tag block_data_query(std::span<const std::string_view> args, const server::CommandSource& source,
    const CommandQueue& queue, const protocol::ContentTables& tables, const server::Wire& wire) {
    if (args.size() < 6 || args.size() > 8 || args[1] != "get" || args[2] != "block") return unsupported(false);
    if (!server::settled_blocks(source, queue))
        return protocol::nbt::colored_text("Block changes may be pending. Retry after a complete tick.", "red");
    const auto& engine = source.engine;
    const auto pos = server::container_position(args.subspan(3, 3), source, queue);
    if (!pos) return unsupported(false);
    const auto state = engine.block(source.level, *pos);
    if (!state && state.error() == ErrorCode::unloaded_chunk) return error("argument.pos.unloaded");
    if (!state) return unsupported(false);
    const auto box = engine.block_entity(source.level, *pos);
    if (!box) return unsupported(false);
    if (*box && (*box)->kind != state->type()) return unsupported(false);
    auto root = *box ? block_data_source(**box, *state, *pos, tables, wire)
                     : server::implicit_block_data(*state, *pos, wire.protocol() == 772);
    if (!*box && !root) return error("commands.data.block.invalid");
    if (root) server::apply_container_variant(*root, *state);
    if (!root) return unsupported(false);
    const auto path = args.size() > 6 ? args[6] : std::string_view{};
    auto fields = Tag::list(TagType::compound);
    for (auto n : {pos->x, pos->y, pos->z}) fields.push(wrap(Tag::int_(n)));
    return query(*root, path, args.size() == 8 ? std::optional{args[7]} : std::nullopt, std::move(fields), Record::block, wire.protocol() == 772);
}

} // namespace circuit::view
