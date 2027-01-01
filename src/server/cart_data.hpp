// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_data.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace circuit::server::cart_data {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

[[nodiscard]] constexpr std::string_view vessel_id(std::string_view name) noexcept {
    constexpr std::string_view domain = "minecraft:";
    if (name.starts_with(domain)) name.remove_prefix(domain.size());
    for (const auto& types : {&contracts::boat_types, &contracts::chest_boat_types})
        for (const auto key : *types)
            if (key.substr(domain.size()) == name) return key;
    return {};
}
using Cage = contracts::PassiveSpawner;
using Field = std::pair<std::string_view, std::int16_t Cage::*>;
inline constexpr Field timing[]{
    {"Delay", &Cage::delay}, {"MinSpawnDelay", &Cage::min_delay}, {"MaxSpawnDelay", &Cage::max_delay},
    {"SpawnCount", &Cage::count}, {"MaxNearbyEntities", &Cage::nearby},
    {"RequiredPlayerRange", &Cage::activation_range}, {"SpawnRange", &Cage::spawn_range},
};

inline std::string_view id(gameplay::CartType type) {
    switch (type) {
    case gameplay::CartType::hopper: return "minecraft:hopper_minecart";
    case gameplay::CartType::chest: return "minecraft:chest_minecart";
    case gameplay::CartType::spawner: return "minecraft:spawner_minecart";
    case gameplay::CartType::furnace: return "minecraft:furnace_minecart";
    case gameplay::CartType::tnt: return "minecraft:tnt_minecart";
    case gameplay::CartType::command: return "minecraft:command_block_minecart";
    case gameplay::CartType::passenger: return "minecraft:minecart";
    }
    return {};
}

inline gameplay::CartType type(std::string_view key) {
    using enum gameplay::CartType;
    if (key.starts_with("minecraft:")) key.remove_prefix(10);
    if (key == "hopper_minecart") return hopper;
    if (key == "chest_minecart") return chest;
    if (key == "spawner_minecart") return spawner;
    if (key == "furnace_minecart") return furnace;
    if (key == "tnt_minecart") return tnt;
    if (key == "command_block_minecart") return command;
    return passenger;
}

inline std::optional<Cage> cage(const Tag& tag, int protocol) {
    Cage c;
    if (protocol == 769) c.delay = 0;
    for (const auto& [key, member] : timing) {
        const auto* value = tag.find(key);
        if (!value) continue;
        if (value->type() < TagType::byte_ || value->type() > TagType::long_ ||
            value->integer() < INT16_MIN || value->integer() > INT16_MAX) return {};
        c.*member = static_cast<std::int16_t>(value->integer());
    }
    const auto* data = tag.find("SpawnData");
    if (const auto* list = tag.find("SpawnPotentials")) {
        if (list->type() != TagType::list || list->items().size() != 1) return {};
        const auto& choice = list->items().front();
        if (choice.type() != TagType::compound || choice.keys().size() != 2) return {};
        const auto* weight = choice.find("weight");
        const auto* candidate = choice.find("data");
        if (!weight || *weight != Tag::int_(1) || !candidate || (data && *data != *candidate)) return {};
        data = candidate;
    }
    if (data) {
        if (data->type() != TagType::compound || data->keys().size() != 1) return {};
        const auto* entity = data->find("entity");
        if (!entity || entity->type() != TagType::compound || entity->keys().size() > 1) return {};
        if (!entity->keys().empty()) {
            const auto* name = entity->find("id");
            if (!name || name->type() != TagType::string || !gameplay::set_spawner_target(c, name->text())) return {};
        }
    }
    auto probe = c;
    if (!probe.code()) probe.species = contracts::AnimalSpecies::pig;
    if (!probe.valid() || !probe.fits(protocol)) return {};
    return c;
}

inline void save_cage(Tag& tag, const Cage& cage) {
    for (const auto& [key, member] : timing) tag.set(std::string(key), Tag::short_(cage.*member));
    auto entity = Tag::compound();
    if (cage.code()) entity.set("id", Tag::string(std::string(gameplay::entity_kind_name(gameplay::spawner_kind(cage).value()))));
    auto data = Tag::compound();
    data.set("entity", std::move(entity));
    if (cage.code()) tag.set("SpawnData", data);
    auto choice = Tag::compound();
    choice.set("weight", Tag::int_(1));
    choice.set("data", std::move(data));
    auto list = Tag::list(TagType::compound);
    list.push(std::move(choice));
    tag.set("SpawnPotentials", std::move(list));
}

inline constexpr std::string_view command_fields[]{
    "Command", "LastExecution", "UpdateLastExecution", "LastOutput", "SuccessCount", "TrackOutput"
};

inline bool device_key(gameplay::CartType kind, std::string_view key) {
    if (kind == gameplay::CartType::command)
        return std::ranges::find(command_fields, key) != std::end(command_fields);
    return (kind == gameplay::CartType::furnace && (key == "Fuel" || key == "PushX" || key == "PushZ")) ||
           (kind == gameplay::CartType::tnt && (key == "fuse" || key == "explosion_power" ||
                                                 key == "explosion_speed_factor"));
}

inline bool load_device(contracts::CartDevice& out, gameplay::CartType kind, const Tag& source, int protocol) {
    const auto integer = [&](std::string_view key, auto& number) {
        const auto* field = source.find(key);
        if (!field) return true;
        using Integer = std::remove_reference_t<decltype(number)>;
        if (field->type() < TagType::byte_ || field->type() > TagType::long_ ||
            !std::in_range<Integer>(field->integer())) return false;
        number = static_cast<Integer>(field->integer());
        return true;
    };
    const auto real = [&](std::string_view key, double& number) {
        const auto* field = source.find(key);
        if (!field) return true;
        if (field->type() < TagType::byte_ || field->type() > TagType::double_) return false;
        number = field->type() <= TagType::long_ ? static_cast<double>(field->integer()) : field->real();
        return std::isfinite(number);
    };
    for (auto key : {"Fuel", "PushX", "PushZ", "fuse", "explosion_power", "explosion_speed_factor"})
        if (source.find(key) && !device_key(kind, key)) return false;
    auto fields = Tag::compound();
    for (const auto key : command_fields) {
        if (const auto* field = source.find(key)) {
            if (kind != gameplay::CartType::command) return false;
            fields.set(std::string(key), *field);
        }
    }
    if (kind == gameplay::CartType::command) {
        auto memory = changed_command_data(fields, protocol);
        if (!memory) return false;
        out.emplace<contracts::CommandCart>(contracts::CommandRecord(std::move(*memory)));
        return true;
    }
    if (kind == gameplay::CartType::furnace) {
        auto& drive = out.emplace<contracts::FurnaceCart>();
        return integer("Fuel", drive.fuel) && real("PushX", drive.push_x) &&
               real("PushZ", drive.push_z) && drive.valid();
    }
    if (kind == gameplay::CartType::tnt) {
        auto& tnt = out.emplace<contracts::ExplosiveCart>();
        double size = tnt.power, factor = tnt.speed_factor;
        if (!integer("fuse", tnt.fuse) || !real("explosion_power", size) ||
            !real("explosion_speed_factor", factor)) return false;
        tnt.power = static_cast<float>(std::clamp(size, 0., 128.));
        tnt.speed_factor = static_cast<float>(std::clamp(factor, 0., 128.));
    }
    return true;
}

inline void save_device(Tag& tag, const contracts::CartDevice& device, int protocol) {
    if (const auto* card = std::get_if<contracts::CommandCart>(&device)) {
        const auto fields = command_block_data(*card->program, protocol);
        for (auto key : command_fields)
            if (const auto* field = fields.find(key)) tag.set(std::string(key), *field);
        return;
    }
    if (const auto* drive = std::get_if<contracts::FurnaceCart>(&device)) {
        tag.set("Fuel", Tag::short_(drive->fuel));
        tag.set("PushX", Tag::double_(drive->push_x));
        tag.set("PushZ", Tag::double_(drive->push_z));
    } else if (const auto* tnt = std::get_if<contracts::ExplosiveCart>(&device)) {
        tag.set("fuse", Tag::int_(tnt->fuse));
        if (tnt->power != 4.f) tag.set("explosion_power", Tag::float_(tnt->power));
        if (tnt->speed_factor != 1.f) tag.set("explosion_speed_factor", Tag::float_(tnt->speed_factor));
    }
}

// Resolve every cargo slot once. A duplicate or unsupported field is
// rejected before the caller can install a partial load.
template<class Stack, class Name>
bool load(contracts::CartSummon& cart, gameplay::CartType kind, const Tag& tag, int protocol,
          Stack&& stack, Name&& name) {
    if (!load_device(cart.device, kind, tag, protocol)) return false;
    cart.slots.resize(gameplay::CartData::capacity(kind));
    if (const auto* custom = tag.find("CustomName")) {
        const auto text = name(*custom);
        if (!text || text->empty()) return false;
        cart.name = *text;
    }
    if (tag.find("LootTable") || tag.find("LootTableSeed")) {
        const auto* table = tag.find("LootTable");
        const auto* seed = tag.find("LootTableSeed");
        if (cart.slots.empty() || !table || table->type() != TagType::string ||
            (seed && seed->type() != TagType::long_)) return false;
        auto key = std::string(table->text());
        if (!key.contains(':')) key = "minecraft:" + key;
        cart.loot = contracts::VehicleLoot{std::move(key), seed ? seed->integer() : 0};
    }
    if (const auto* enabled = tag.find("Enabled")) {
        if (kind != gameplay::CartType::hopper || enabled->type() != TagType::byte_ ||
            (enabled->integer() != 0 && enabled->integer() != 1)) return false;
        cart.disabled = !enabled->integer();
    }
    if (const auto* items = tag.find("Items")) {
        if (cart.slots.empty() || items->type() != TagType::list || items->items().size() > cart.slots.size()) return false;
        for (const auto& value : items->items()) {
            if (value.type() != TagType::compound) return false;
            const auto* index = value.find("Slot");
            if (!index || index->type() < TagType::byte_ || index->type() > TagType::long_ ||
                index->integer() < 0 || static_cast<std::uint64_t>(index->integer()) >= cart.slots.size()) return false;
            auto& slot = cart.slots[static_cast<std::size_t>(index->integer())];
            if (!slot.empty()) return false;
            auto one = Tag::compound();
            for (std::size_t j = 0; j < value.keys().size(); ++j)
                if (value.keys()[j] != "Slot") one.set(value.keys()[j], value.items()[j]);
            auto item = stack(one);
            if (!item || item->empty()) return false;
            slot = std::move(*item);
        }
    }
    if (kind == gameplay::CartType::spawner) {
        cart.cage = cage(tag, protocol);
        if (!cart.cage) return false;
    }
    return kind == gameplay::CartType::passenger || cart.valid(id(kind));
}
} // namespace circuit::server::cart_data
