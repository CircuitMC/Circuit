// SPDX-License-Identifier: AGPL-3.0-only
#include "pick.hpp"
#include "sessions.hpp"
#include "avatar.hpp"
#include "data_command.hpp"
#include "../server/entity_target.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <array>
#include <utility>

// The middle mouse button. The server answers it since 1.21.4: the item it
// finds for the target comes from the player's own inventory, or in creative
// from nowhere. Every rule here was observed on both official servers, the
// items by picking each block that has no item of its own name.
namespace circuit::view {
using namespace contracts;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace items = gameplay::items;
namespace {

double beyond(const Vec3& from, const gameplay::physics::Aabb& box) {
    const auto axis = [](double v, double lo, double hi) { return v - std::clamp(v, lo, hi); };
    const auto x = axis(from.x, box.min_x, box.max_x), y = axis(from.y, box.min_y, box.max_y),
               z = axis(from.z, box.min_z, box.max_z);
    return x * x + y * y + z * z;
}
} // namespace

std::string picked_item(std::string_view block, bool sticky) {
    static constexpr std::pair<std::string_view, std::string_view> other[]{
        {"wheat", "wheat_seeds"}, {"carrots", "carrot"}, {"potatoes", "potato"}, {"beetroots", "beetroot_seeds"},
        {"torchflower_crop", "torchflower_seeds"}, {"pitcher_crop", "pitcher_pod"}, {"cocoa", "cocoa_beans"},
        {"melon_stem", "melon_seeds"}, {"attached_melon_stem", "melon_seeds"},
        {"pumpkin_stem", "pumpkin_seeds"}, {"attached_pumpkin_stem", "pumpkin_seeds"},
        {"sweet_berry_bush", "sweet_berries"}, {"cave_vines", "glow_berries"}, {"cave_vines_plant", "glow_berries"},
        {"weeping_vines_plant", "weeping_vines"}, {"twisting_vines_plant", "twisting_vines"}, {"kelp_plant", "kelp"},
        {"tall_seagrass", "seagrass"}, {"bamboo_sapling", "bamboo"}, {"big_dripleaf_stem", "big_dripleaf"},
        {"redstone_wire", "redstone"}, {"tripwire", "string"}, {"powder_snow", "powder_snow_bucket"},
        {"water_cauldron", "cauldron"}, {"lava_cauldron", "cauldron"}, {"powder_snow_cauldron", "cauldron"},
        {"potted_azalea_bush", "azalea"}, {"potted_flowering_azalea_bush", "flowering_azalea"},
    };
    if (block == "piston_head") return sticky ? "sticky_piston" : "piston";
    for (const auto& [from, to] : other)
        if (block == from) return std::string(to);
    if (block.starts_with("potted_")) return std::string(block.substr(7));
    if (block == "candle_cake" || block.ends_with("_candle_cake")) return "cake";
    std::string name(block);
    if (const auto at = name.find("wall_"); at != name.npos && (at == 0 || name[at - 1] == '_')) name.erase(at, 5);
    return name;
}

ItemStack Sessions::block_pick(const Player& p, BlockPos at, bool data, const runtime::Engine& engine) {
    const auto block = engine.block(p.dimension, at);
    if (!block || block->is_air() || block->is_unloaded()) return {};
    const auto state = tables_.state(palette().wire(*block));
    if (!state || !state->block.starts_with("minecraft:")) return {};
    const auto property = [&](std::string_view name) -> std::string {
        for (const auto& [key, value] : state->properties) if (key == name) return std::string(value);
        return {};
    };
    const auto name = state->block.substr(10);
    // Water and lava have no item, although buckets of them exist.
    const auto item = items::by_name("minecraft:" + picked_item(name, property("type") == "sticky"));
    if (!item) return {};
    ItemStack result{*item, 1};

    const auto& codec = wire_.components();
    const bool modern = bundle_.protocol == 772;
    std::vector<ComponentPatch::Added> parts;
    const auto add = [&](std::string_view component, const Tag& value) {
        const auto type = codec.type_id(component);
        if (!type) return;
        auto bytes = codec.from_save(*type, value, wire_.component_context());
        if (bytes) parts.push_back({*type, std::move(*bytes)});
    };
    const auto take = [&](const std::optional<ComponentPatch>& patch) {
        if (!patch) return;
        for (const auto& part : patch->added())
            if (!std::ranges::contains(parts, part.type, &ComponentPatch::Added::type)) parts.push_back(part);
    };
    const auto keep_state = [&](std::string_view key, std::string_view usual) {
        const auto value = property(key);
        if (value.empty() || value == usual) return;
        auto tag = Tag::compound();
        tag.set(std::string(key), Tag::string(value));
        add("block_state", tag);
    };
    // These belong to the item with and without the request for data.
    if (name == "light") keep_state("level", "15");
    if (name == "test_block") keep_state("mode", "start");
    const auto found = engine.block_entity(p.dimension, at);
    const auto* be = found && *found ? &**found : nullptr;
    const auto* game = config_.data ? config_.data->game.get() : nullptr;
    if (be && game) {
        if (be->pot_sherds && *be->pot_sherds != gameplay::brick_sides && game->pot_decorations) take(game->pot_decorations(*be->pot_sherds));
        if (name.ends_with("_banner") && !be->saved.empty() && game->collect_banner) take(game->collect_banner(be->saved));
    }
    if (data && p.profile.game_mode == 1) {
        // The item's own state is honey level 0, which 1.21.4 writes anyway.
        if (name == "bee_nest" || name == "beehive") keep_state("honey_level", modern ? "0" : "");
        if (be) {
            const bool single = be->jukebox_ticks || name == "lectern" || be->treasure;
            if (!single && !be->loot && game && game->with_container) take(game->with_container(be->components, be->slots));
            else take(be->components);
            if (auto root = block_data_source(*be, *block, at, tables_, wire_); root && root->type() == TagType::compound) {
                auto rest = Tag::compound();
                static constexpr std::string_view moved[]{"x", "y", "z", "components", "CustomName", "bees", "patterns",
                                                          "sherds", "profile"};
                bool fields{};
                for (std::size_t i = 0; i < root->keys().size(); ++i) {
                    const auto& key = root->keys()[i];
                    if (std::ranges::contains(moved, key) || (!single && (key == "Items" || (be->pot_sherds && key == "item"))))
                        continue;
                    fields |= key != "id";
                    rest.set(key, root->items()[i]);
                }
                if (const auto* bees = root->find("bees"); bees && !bees->items().empty()) add("bees", *bees);
                if (fields) add("block_entity_data", rest);
            }
        }
    }
    if (parts.empty()) return result;
    std::ranges::sort(parts, {}, &ComponentPatch::Added::type);
    // What the codec cannot carry is left out, never sent unchecked.
    auto patch = codec.check(ComponentPatch::make(bundle_.protocol, std::move(parts), {}, {}), wire_.component_context());
    if (patch && patch->value_bytes() <= max_stack_components && reserve_payload(patch->value_bytes()))
        result.components = std::move(*patch);
    return result;
}

ItemStack Sessions::entity_pick(const Player& p, std::int32_t number, const runtime::Engine& engine) const {
    const Vec3 eye{p.position.x, p.position.y + gameplay::player::tall(p.sneaking ? 1.27 : 1.62, scale(p)), p.position.z};
    const double reach = p.profile.game_mode == 1 ? 8. : 6.;
    if (const auto fence = view_.knot(p.id, number)) {
        const Vec3 at{fence->x + .5, fence->y + .375, fence->z + .5};
        const gameplay::physics::Aabb box{at.x - .1875, at.y - .125, at.z - .1875, at.x + .1875, at.y + .375, at.z + .1875};
        return beyond(eye, box) < reach * reach ? ItemStack{items::lead, 1} : ItemStack{};
    }
    const auto target = view_.resolve(p.id, number);
    if (!target || target->first != p.dimension) return {};
    const auto body = cart_image(engine, *target);
    if (!body || beyond(eye, gameplay::entity_bounds(*body)) >= reach * reach) return {};
    using gameplay::EntityKind;
    std::string name(server::command_entity_type(*body, bundle_.protocol));
    switch (body->kind) {
    case EntityKind::item_frame: case EntityKind::glow_item_frame:
        if (auto shown = body->wall().object.item; !shown.empty()) {
            shown.count = 1;
            return shown;
        }
        break;
    case EntityKind::minecart:
        if (name == "minecraft:spawner_minecart") name = "minecraft:minecart";
        break;
    case EntityKind::boat: case EntityKind::armor_stand: case EntityKind::painting: case EntityKind::end_crystal: break;
    // Its spawn egg exists, but a click does not give it.
    case EntityKind::ender_dragon: return {};
    default: name += "_spawn_egg";
    }
    const auto item = items::by_name(name);
    return item ? ItemStack{*item, 1} : ItemStack{};
}

void Sessions::take_pick(Player& p, ItemStack wanted, const runtime::Engine& engine, net::Outbox& out) {
    const auto inventory = command_inventory(p, engine);
    if (!inventory || !commands_.can_admit(2)) return;
    const auto& slots = inventory->slots;
    const auto same = [&](const ItemStack& stack) {
        return !stack.empty() && stack.item == wanted.item && stack.damage == wanted.damage &&
               stack.components == wanted.components;
    };
    const auto enchanted = [&](const ItemStack& stack) {
        const auto type = wire_.components().type_id("enchantments");
        return std::ranges::any_of(stack.components.added(), [&](const auto& part) {
            return part.type == type && !part.value.empty() && part.value.front() != std::byte{};
        });
    };
    // Hotbar first, then the rows above it. The off hand does not count.
    std::optional<std::uint8_t> source;
    for (std::uint8_t i = 0; i < 9 && !source; ++i)
        if (same(slots[hotbar_first + i])) source = static_cast<std::uint8_t>(hotbar_first + i);
    for (std::uint8_t i = 9; i < hotbar_first && !source; ++i)
        if (same(slots[i])) source = i;

    auto held = p.held;
    PlayerPick swap;
    swap.player = p.key();
    if (source && *source >= hotbar_first) held = static_cast<std::uint8_t>(*source - hotbar_first);
    else if (source || p.profile.game_mode == 1) {
        const auto first = [&](auto&& fits) -> std::optional<std::uint8_t> {
            for (int i = 0; i < 9; ++i) {
                const auto at = static_cast<std::uint8_t>((p.held + i) % 9);
                if (fits(slots[hotbar_first + at])) return at;
            }
            return {};
        };
        if (const auto empty = first([](const ItemStack& stack) { return stack.empty(); })) held = *empty;
        else if (const auto plain = first([&](const ItemStack& stack) { return !enchanted(stack); })) held = *plain;
        const auto slot = static_cast<std::uint8_t>(hotbar_first + held);
        const auto& old = slots[slot];
        swap.hotbar = held;
        swap.old = old;
        if (source) {
            swap.source = *source;
            swap.stack = slots[*source];
        } else {
            swap.stack = std::move(wanted);
            // Without an empty slot the old stack is lost.
            for (std::uint8_t i = 9; !old.empty() && swap.spare == swap.none && i < hotbar_first; ++i)
                if (slots[i].empty()) swap.spare = i;
        }
    }
    if (held != p.held) {
        if (auto& avatar = clients_.at(p.id).avatar; avatar && avatar->use && avatar->use->slot != offhand_slot) {
            if (avatar->use->timed()) avatar->release_hand();
            else if (avatar->use->stack.item == items::bow) avatar->use.reset();
        }
        p.held = held;
        admit(PlayerResume{p.key(), held}, {p.id});
    }
    // The answer names the slot even when nothing was found.
    out.send(p.id, wire_.set_held_slot(held));
    if (swap.stack.empty()) return;
    const auto admission = commands_.next_admission();
    const auto hand = static_cast<std::uint8_t>(hotbar_first + swap.hotbar);
    const auto other = swap.source != swap.none ? swap.source : swap.spare;
    admit(swap, {p.id});
    if (!config_.tool_seed) return;
    auto& client = clients_.at(p.id);
    auto& projected = client.hands(admission).slots;
    projected[hand] = std::move(swap.stack);
    if (other != swap.none) projected[other] = std::move(swap.old);
    client.pending_wear.slots[hand - hotbar_first] = {};
}

void Sessions::pick(Player& p, const server::intent::Pick& target, const runtime::Engine& engine, net::Outbox& out) {
    // While ticks are frozen the readable inventory is that of the last closed
    // tick, and a stack dropped since then would come back.
    if (ticking_.frozen && !ticking_.steps) return;
    // Another change of this inventory may still be waiting in this turn.
    if (!command_inventory(p, engine)) return;
    auto item = target.block ? block_pick(p, {target.block->x, target.block->y, target.block->z}, target.data, engine) :
                               entity_pick(p, target.entity, engine);
    if (!item.empty()) take_pick(p, std::move(item), engine, out);
}

} // namespace circuit::view
