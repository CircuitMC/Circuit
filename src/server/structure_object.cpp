// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_material.hpp"
#include <circuit/gameplay/spawner.hpp>
#include "structure_json.hpp"
#include "structure_resource.hpp"
#include "nested_argument.hpp"
#include "registries.hpp"
#include "trial_data.hpp"
#include <circuit/evidence/content.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <algorithm>
#include <utility>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using template_nbt::Tag;
using template_nbt::TagType;
using template_nbt::fields;
using structure_json::bad;
using gameplay::BlockEntity;
using gameplay::BlockType;
using gameplay::BlockState;
using gameplay::DeferredLoot;

void cage(const Tag& data, BlockEntity& box) {
    if (!fields(data,{"id","SpawnData","SpawnPotentials","Delay","MinSpawnDelay","MaxSpawnDelay",
                      "SpawnCount","MaxNearbyEntities","RequiredPlayerRange","SpawnRange"}))
        bad("unsupported template spawner");
    const auto* spawn = data.find("SpawnData");
    const auto* mob = spawn ? spawn->find("entity") : nullptr;
    const auto* type = mob ? mob->find("id") : nullptr;
    const auto* alternatives = data.find("SpawnPotentials");
    if (!type || type->type() != TagType::string || !fields(*mob,{"id"}) || !fields(*spawn,{"entity"}) ||
        !template_nbt::list_of(alternatives,TagType::compound) || alternatives->items().size() != 1)
        bad("unsupported template spawner choices");
    const auto& only = alternatives->items().front();
    const auto* weight = only.find("weight");
    const auto* choice = only.find("data");
    if (!fields(only,{"weight","data"}) || !weight || *weight != Tag::int_(1) || !choice || *choice != *spawn)
        bad("inconsistent template spawner choices");
    auto& target = box.spawner.emplace();
    if (!gameplay::set_spawner_target(target,type->text())) bad("unknown template spawner mob");
    const auto timer = [&](std::string_view field) {
        const auto* value = data.find(field);
        if (!value || value->type() != TagType::short_) bad("invalid template spawner timer");
        return static_cast<std::int16_t>(value->integer());
    };
    target.delay = timer("Delay");
    target.min_delay = timer("MinSpawnDelay");
    target.max_delay = timer("MaxSpawnDelay");
    target.count = timer("SpawnCount");
    target.nearby = timer("MaxNearbyEntities");
    target.activation_range = timer("RequiredPlayerRange");
    target.spawn_range = timer("SpawnRange");
    if (!box.valid_spawner()) bad("invalid template spawner bounds");
}

void storage(const VersionBundle& bundle, const Tag& data, BlockEntity& box) {
    const bool pot = box.pot_sherds.has_value();
    const bool hopper = box.kind == BlockType::hopper;
    const auto* contents = data.find(pot ? "item" : "Items");
    if (const auto* table = data.find("LootTable")) {
        if (contents || hopper || table->type() != TagType::string ||
            !valid_storage_id(table->text()) || table->text() == DeferredLoot::bonus_name)
            bad("invalid trial container table");
        // A template has no signed seed. Draw it only when placing the
        // containing column. This intermediate record cannot be saved.
        box.loot = {DeferredLoot::Table::named,0,table->text()};
        return;
    }
    if (!contents) return;
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
    if (!tables || !codec) bad("missing trial item tables");
    // Templates name enchantments and other synchronized entries. A mansion
    // room, for example, keeps an enchanted axe in its chest.
    const auto* base = synced_registries(bundle.schema.registries);
    if (!base) bad("missing trial item registries");
    auto registries = *base;
    if (std::ranges::find(registries, enchantment_registry().registry, &RegistryEntries::registry) == registries.end())
        registries.push_back(enchantment_registry());
    const auto context = component_context(bundle, std::move(registries));
    nested_argument::Components reader{*tables,*codec,context};
    reader.enchanted = true;
    if (pot) {
        const auto stack = reader.stack(*contents);
        if (!stack) bad("invalid decorated pot item");
        box.slots.front() = *stack;
        return;
    }
    if (!template_nbt::list_of(contents,TagType::compound) || contents->items().size() > box.slots.size())
        bad("invalid trial container items");
    for (const auto& entry : contents->items()) {
        const auto* slot = entry.find("Slot");
        if (!fields(entry,{"id","count","components","Slot"}) || !slot || slot->type() != TagType::byte_ ||
            slot->integer() < 0 || std::cmp_greater_equal(slot->integer(),box.slots.size()))
            bad("invalid trial container slot");
        auto stack = Tag::compound();
        for (const auto& key : entry.keys()) if (key != "Slot") stack.set(key, *entry.find(key));
        auto item = reader.stack(stack);
        auto& dst = box.slots[static_cast<std::size_t>(slot->integer())];
        if (!item || !dst.empty()) bad("invalid or duplicate item in trial container");
        dst = std::move(*item);
    }
}

void container(const VersionBundle& bundle, const Material& material, const Tag& data, BlockEntity& box) {
    const auto type = material.object;
    if (type == "decorated_pot") {
        if (box.kind != BlockType::other || !fields(data,{"id","LootTable","sherds","item"}))
            bad("unsupported decorated pot data");
        box.pot_sherds = gameplay::brick_sides;
        box.slots.resize(1);
        if (const auto* pieces = data.find("sherds")) {
            const auto* mapping = evidence::ContentMapping::for_game_version(bundle.schema.content_release);
            if (!mapping || !template_nbt::list_of(pieces,TagType::string) || pieces->items().size() > 4)
                bad("invalid decorated pot sides");
            for (std::size_t i = 0; i < pieces->items().size(); ++i) {
                const auto value = mapping->item(pieces->items()[i].text());
                if (!value) bad("unknown sherd item");
                (*box.pot_sherds)[i] = *value;
            }
        }
    } else {
        const bool hopper = type == "hopper";
        if (hopper) {
            const auto* ticks = data.find("TransferCooldown");
            if (box.kind != BlockType::hopper || !fields(data,{"id","Items","TransferCooldown"}) ||
                !ticks || ticks->type() != TagType::int_ || ticks->integer() < -1 || ticks->integer() > 255)
                bad("unsupported trial hopper");
            box.cooldown = static_cast<std::int16_t>(ticks->integer());
        } else if (!fields(data,{"id","LootTable","Items"}) ||
                   !((type == "barrel" && box.kind == BlockType::barrel) ||
                     ((type=="chest" || type=="trapped_chest") && box.kind==BlockType::chest) ||
                     (type == "dispenser" && box.kind == BlockType::dispenser))) {
            bad("unsupported trial container");
        }
        box.slots.resize(gameplay::container_size(box.kind));
    }
    storage(bundle,data,box);
    if (!box.loot && (!box.valid_pot() || !box.valid_cooldown(true))) bad("invalid trial inventory");
}
} // namespace

void furnace_contents(const VersionBundle& bundle, const Tag& data, BlockEntity& box) {
    const auto* used = data.find("RecipesUsed");
    if (!used || used->type() != TagType::compound || used->keys().size() > 256 ||
        box.kind != BlockType::furnace || box.slots.size() != 3 || data.find("LootTable"))
        bad("invalid template furnace data");
    for (const auto& key : used->keys()) {
        const auto& count = *used->find(key);
        if (!valid_storage_id(key) || count.type() != TagType::int_ || count.integer() <= 0)
            bad("invalid template recipe history");
        box.recipes_used.emplace_back(key,static_cast<std::int32_t>(count.integer()));
    }
    std::ranges::sort(box.recipes_used);
    storage(bundle,data,box);
}

std::shared_ptr<const BlockEntity> trial_object(const VersionBundle& version, const Material& material,
                                                const Tag& data) {
    const auto* id = data.find("id");
    if (!id || id->type() != TagType::string || id->text() != "minecraft:" + std::string(material.object))
        bad("wrong trial block entity");
    auto box = std::make_shared<BlockEntity>();
    const auto first = BlockState::decode(material.states.front());
    if (!first) bad("missing trial block state");
    box->kind = first->type();
    if (material.object == "trial_spawner" || material.object == "vault") {
        auto value = read_trial_cell(version,data,*first);
        if (!value || !value->valid_trial() || value->order) bad("unsupported trial spawner or vault");
        *box = std::move(*value);
    } else if (material.object == "mob_spawner") {
        if (!gameplay::is_passive_spawner(*first)) bad("wrong template spawner block");
        cage(data,*box);
    } else if (material.object == "bed") {
        if (box->kind != BlockType::other || !fields(data,{"id"})) bad("unsupported trial bed");
        protocol::Writer saved;
        protocol::nbt::write_network(saved,data);
        box->saved = Blob(saved.take());
    } else container(version,material,data,*box);
    for (const auto raw : material.states) {
        const auto state = BlockState::decode(raw);
        if (!state || !state->is(box->kind) || !gameplay::trial_cell::matches(*state,box->trial) ||
            gameplay::is_decorated_pot(*state) != bool(box->pot_sherds)) bad("inconsistent rotated trial object");
    }
    return box;
}
} // namespace circuit::server::jigsaw
