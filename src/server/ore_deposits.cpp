// SPDX-License-Identifier: AGPL-3.0-only
#include "ore_deposits.hpp"
#include "density_json.hpp"
#include "density_preset.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::server {
namespace {
using namespace density_json;

Json feature(const data::DataPacks& packs, std::string_view kind, const std::string& key) {
    const auto* entries = packs.resources(kind);
    if (!entries || !density_preset_name(key)) unsupported("ore feature reference");
    const auto it = entries->find(key);
    if (it == entries->end() || it->second.size() > 65536) unsupported(key);
    auto parsed = Json::parse(it->second);
    if (!parsed || parsed->kind() != Kind::object || parsed->members().size() != 2) unsupported(key);
    return std::move(*parsed);
}

int anchor(const Json& node, contracts::WorldShape shape) {
    if (node.kind() != Kind::object || node.members().size() != 1) unsupported("ore height anchor");
    const auto& name = node.members().front().first;
    const int value = integer(node, name, -4064, 4062);
    if (name == "absolute") return value;
    if (name == "above_bottom") return shape.min_y + value;
    if (name == "below_top") return shape.min_y + shape.height - value - 1;
    unsupported("ore height anchor");
}

void elevation(const Json& node, contracts::WorldShape shape, OreDeposit& deposit) {
    if (node.kind() != Kind::object) unsupported("ore height");
    if (!node.find("type")) {
        deposit.low = deposit.high = anchor(node, shape);
        deposit.fixed = true;
    } else {
        const auto& kind = text(node, "type");
        if (kind == "minecraft:constant") {
            if (node.members().size() != 2) unsupported("constant ore height");
            deposit.low = deposit.high = anchor(field(node, "value"), shape);
            deposit.fixed = true;
        } else {
            const bool plateau = node.find("plateau") != nullptr;
            if (kind == "minecraft:trapezoid")
                deposit.plateau = plateau ? integer(node, "plateau", 0, 8192) : 0;
            else if (kind != "minecraft:uniform" || plateau) unsupported("ore height provider");
            if (node.members().size() != (plateau ? 4u : 3u)) unsupported("ore height fields");
            deposit.low = anchor(field(node, "min_inclusive"), shape);
            deposit.high = anchor(field(node, "max_inclusive"), shape);
        }
    }
    if (deposit.low > deposit.high || !shape.contains_y(deposit.low) || !shape.contains_y(deposit.high))
        unsupported("ore height range");
}

void modifiers(const Json& placement, contracts::WorldShape shape, OreDeposit& deposit) {
    if (placement.kind() != Kind::array || placement.items().size() > 5) unsupported("ore placement modifiers");
    // Modifier order controls the random cursor. Admit only the compiled
    // ordering. A biome test is redundant for a single common feature list.
    int previous = -1;
    bool height = false;
    for (const auto& entry : placement.items()) {
        if (entry.kind() != Kind::object) unsupported("ore modifier");
        const auto& kind = text(entry, "type");
        int step{};
        if (kind == "minecraft:count") {
            deposit.count = integer(entry, "count", 0, 256);
        } else if (kind == "minecraft:rarity_filter") {
            step = 1;
            deposit.rarity = 1.f / static_cast<float>(integer(entry, "chance", 1, 1000000));
        } else if (kind == "minecraft:in_square") {
            step = 2;
            deposit.square = true;
        } else if (kind == "minecraft:height_range") {
            step = 3;
            elevation(field(entry, "height"), shape, deposit);
            height = true;
        } else if (kind == "minecraft:biome") {
            step = 4;
            deposit.biome_filter = true;
        } else unsupported("ore modifier");
        if (step <= previous || entry.members().size() != (step == 2 || step == 4 ? 1u : 2u))
            unsupported("ore modifier order or shape");
        previous = step;
    }
    if (!height) unsupported("missing ore height");
}

std::uint8_t material(std::vector<std::string>& materials, const std::string& block) {
    auto at = std::ranges::find(materials, block);
    if (at != materials.end()) return static_cast<std::uint8_t>(at - materials.begin() + 1);
    if (materials.size() >= 255) unsupported("ore palette size");
    materials.push_back(block);
    return static_cast<std::uint8_t>(materials.size());
}

void replace(const contracts::VersionBundle& bundle, const data::DataPacks& packs, const Json& entry,
             OreDeposit& deposit, std::vector<std::string>& materials) {
    if (entry.kind() != Kind::object || entry.members().size() != 2) unsupported("ore target");
    const auto& target = object(entry, "target", 2);
    const auto& name = text(object(entry, "state", 1), "Name");
    const std::array layers{gameplay::FlatLayer{name, 1}};
    if (!gameplay::expand_flat_layers(bundle, layers)) unsupported("ore result");
    const auto state = material(materials, name);
    const auto add = [&](const std::string& block) {
        if (block == "minecraft:air" || block == "minecraft:water" || block == "minecraft:lava" ||
            !gameplay::registry::find_block(bundle.schema.content_release, block))
            unsupported("ore target block");
        const auto it = std::ranges::find(materials, block);
        if (it == materials.end()) return;
        auto& slot = deposit.replace[it - materials.begin() + 1];
        if (slot) unsupported("ambiguous ore target");
        slot = state;
    };
    const auto& kind = text(target, "predicate_type");
    if (kind == "minecraft:block_match") add(text(target, "block"));
    else if (kind == "minecraft:tag_match") {
        const auto* list = packs.tag("block", text(target, "tag"));
        if (!list || list->size() > 256) unsupported("ore target tag");
        for (const auto& value : *list) add(value);
    } else unsupported("ore target predicate");
}

} // namespace

std::vector<OreDeposit> read_ores(const contracts::VersionBundle& bundle, const data::DataPacks& packs,
                                  const FeatureSchedule& schedule, std::vector<std::string>& materials) {
    using namespace density_json;
    std::vector<OreDeposit> deposits;
    int work = 0;
    for (const auto& item : feature_order(schedule)) {
        const auto placed = feature(packs, "worldgen/placed_feature", item.id);
        const auto configured = feature(packs, "worldgen/configured_feature", text(placed, "feature"));
        const auto& kind = text(configured, "type");
        auto& deposit = deposits.emplace_back();
        if (item.biomes.count() != schedule.size()) deposit.eligible = item.biomes;
        if (kind == "minecraft:scattered_ore") deposit.scattered = true;
        else if (kind != "minecraft:ore") unsupported("underground feature");
        modifiers(field(placed, "placement"), bundle.world, deposit);
        const auto& config = object(configured, "config", 3);
        deposit.size = integer(config, "size", 0, 64);
        deposit.discard = static_cast<float>(number(config, "discard_chance_on_air_exposure", 0., 1.));
        const auto& targets = field(config, "targets");
        if (targets.kind() != Kind::array || targets.items().empty() || targets.items().size() > 16)
            unsupported("ore targets");
        work += deposit.count * (1 + deposit.size * deposit.size);
        if (work > 262144) unsupported("ore placement budget");
        for (const auto& entry : targets.items()) replace(bundle, packs, entry, deposit, materials);
    }
    return deposits;
}

} // namespace circuit::server
