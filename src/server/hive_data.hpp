// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_effects.hpp"
#include <circuit/gameplay/hive_resident.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server {

// The name of a bee as a save spells it, and back.
inline std::optional<protocol::nbt::Tag> resident_name(const contracts::ComponentPatch& name, int protocol) {
    const auto* codec = protocol::ComponentCodec::for_protocol(protocol);
    if (!codec || name.protocol() != protocol || name.added().size() != 1) return {};
    auto tag = codec->to_save(gameplay::AnimalName::custom_name, name.added().front().value, {});
    return tag ? std::optional(std::move(*tag)) : std::nullopt;
}
inline std::optional<contracts::ComponentPatch> read_resident_name(const protocol::nbt::Tag& tag, int protocol) {
    const auto* codec = protocol::ComponentCodec::for_protocol(protocol);
    if (!codec) return {};
    constexpr auto type = gameplay::AnimalName::custom_name;
    auto value = codec->from_save(type, tag, {});
    if (!value) return {};
    const auto saved = codec->to_save(type, *value, {});
    if (!saved || codec->from_save(type, *saved, {}) != value) return {};
    auto patch = contracts::ComponentPatch::make(protocol, {{type, std::move(*value)}}, {}, {});
    if (!gameplay::AnimalName::valid_text(patch)) return {};
    return patch;
}

inline protocol::nbt::Tag hive_tag(const contracts::apiary::Hive& hive, int protocol) {
    using namespace protocol::nbt;
    using contracts::apiary::Bee;
    auto box = Tag::compound();
    box.set("id", Tag::string("minecraft:beehive"));
    if (protocol == 772) box.set("components", Tag::compound());
    if (auto f = hive.flower) box.set("flower_pos", Tag::int_array({f->x, f->y, f->z}));
    auto list = Tag::list(TagType::end);
    for (const auto& bee : hive.bees) {
        auto data = Tag::compound();
        data.set("id", Tag::string("minecraft:bee"));
        if (bee.has(Bee::age_field)) data.set("Age", Tag::int_(bee.age));
        if (bee.has(Bee::forced_field)) data.set("ForcedAge", Tag::int_(bee.forced));
        if (bee.has(Bee::anger_field)) data.set("AngerTime", Tag::int_(bee.anger));
        if (bee.has(Bee::love_field)) data.set("InLove", Tag::int_(bee.love));
        if (bee.has(Bee::nectar_field)) data.set("HasNectar", Tag::boolean(bee.nectar));
        if (bee.has(Bee::stung_field)) data.set("HasStung", Tag::boolean(bee.stung));
        if (bee.has(Bee::persistent_field)) data.set("PersistenceRequired", Tag::boolean(bee.persistent));
        if (bee.has(Bee::invulnerable_field)) data.set("Invulnerable", Tag::boolean(bee.invulnerable));
        if (bee.has(Bee::ai_field)) data.set("NoAI", Tag::boolean(bee.no_ai));
        if (bee.has(Bee::silent_field)) data.set("Silent", Tag::boolean(bee.silent));
        if (bee.has(Bee::gravity_field)) data.set("NoGravity", Tag::boolean(bee.no_gravity));
        if (bee.has(Bee::health_field)) data.set("Health", Tag::float_(bee.health));
        if (bee.has(Bee::attributes_field)) data.set("attributes", Tag::list(TagType::end));
        if (bee.has(Bee::absorption_field)) data.set("AbsorptionAmount", Tag::float_(0.f));
        if (bee.has(Bee::tags_field)) {
            auto tags = Tag::list(TagType::end);
            for (const auto& tag : bee.tags) tags.push(Tag::string(tag));
            data.set("Tags", std::move(tags));
        }
        if (!bee.name.empty())
            if (auto name = resident_name(bee.name, protocol)) data.set("CustomName", std::move(*name));
        if (bee.name_visible) data.set("CustomNameVisible", Tag::boolean(true));
        if (bee.glowing) data.set("Glowing", Tag::boolean(true));
        if (bee.frozen) data.set("TicksFrozen", Tag::int_(bee.frozen));
        if (!bee.effects.empty()) {
            auto active = Tag::list(TagType::compound);
            for (const auto& effect : gameplay::hive_resident::effects_of(bee))
                active.push(anvil::saved_effects::save_levels(effect));
            data.set("active_effects", std::move(active));
        }
        auto entry = Tag::compound();
        entry.set("ticks_in_hive", Tag::int_(bee.ticks));
        entry.set("min_ticks_in_hive", Tag::int_(bee.minimum));
        entry.set("entity_data", std::move(data));
        list.push(std::move(entry));
    }
    box.set("bees", std::move(list));
    return box;
}

// A nest can carry sparse entity data. Refuse extensions as a unit so
// disk import can preserve them without creating a second, live occupant.
inline std::optional<contracts::apiary::Bee> read_occupant(const protocol::nbt::Tag& entry, int protocol, bool placing) {
    using protocol::nbt::TagType;
    using contracts::apiary::Bee;
    if (entry.type() != TagType::compound) return {};
    const auto* ticks = entry.find("ticks_in_hive");
    const auto* minimum = entry.find("min_ticks_in_hive");
    const auto* data = entry.find("entity_data");
    if (!ticks || ticks->type() != TagType::int_ || !minimum || minimum->type() != TagType::int_ ||
        entry.keys().size() != (data ? 3u : 2u)) return {};
    // A command may supply only the timers. Imported records still
    // require an explicit, qualified identity.
    if (!placing && (!data || !data->find("id"))) return {};
    if (data && data->type() != TagType::compound) return {};
    Bee bee;
    bee.ticks = ticks->integer();
    bee.minimum = minimum->integer();
    if (!data) return gameplay::hive_resident::valid(bee) ? std::optional{bee} : std::nullopt;
    for (const auto& k : data->keys()) {
        const auto& v = *data->find(k);
        if (k == "id" && v.type() == TagType::string &&
            (v.text() == "minecraft:bee" || (placing && v.text() == "bee"))) continue;
        if (v.type() == TagType::byte_ && v.integer() != 0 && v.integer() != 1) return {};
        if (k == "Age" && v.type() == TagType::int_) {
            bee.age = v.integer();
            bee.fields |= Bee::age_field;
            continue;
        }
        if (k == "ForcedAge" && v.type() == TagType::int_) {
            bee.forced = v.integer();
            bee.fields |= Bee::forced_field;
            continue;
        }
        if (k == "AngerTime" && v.type() == TagType::int_) {
            bee.anger = v.integer();
            bee.fields |= Bee::anger_field;
            continue;
        }
        if (k == "InLove" && v.type() == TagType::int_ && v.integer() >= 0 && v.integer() <= 600) {
            bee.love = v.integer();
            bee.fields |= Bee::love_field;
            continue;
        }
        if (k == "HasNectar" && v.type() == TagType::byte_) {
            bee.nectar = v.integer();
            bee.fields |= Bee::nectar_field;
            continue;
        }
        if (k == "HasStung" && v.type() == TagType::byte_) {
            bee.stung = v.integer();
            bee.fields |= Bee::stung_field;
            continue;
        }
        if (k == "PersistenceRequired" && v.type() == TagType::byte_) {
            bee.persistent = v.integer();
            bee.fields |= Bee::persistent_field;
            continue;
        }
        if (k == "Invulnerable" && v.type() == TagType::byte_) {
            bee.invulnerable = v.integer();
            bee.fields |= Bee::invulnerable_field;
            continue;
        }
        if (k == "NoAI" && v.type() == TagType::byte_) {
            bee.no_ai = v.integer();
            bee.fields |= Bee::ai_field;
            continue;
        }
        if (k == "Silent" && v.type() == TagType::byte_) {
            bee.silent = v.integer();
            bee.fields |= Bee::silent_field;
            continue;
        }
        if (k == "NoGravity" && v.type() == TagType::byte_) {
            bee.no_gravity = v.integer();
            bee.fields |= Bee::gravity_field;
            continue;
        }
        if (k == "Health" && v.type() == TagType::float_) {
            bee.health = static_cast<float>(v.real());
            bee.fields |= Bee::health_field;
            continue;
        }
        if (k == "attributes" && v.type() == TagType::list && v.items().empty()) {
            bee.fields |= Bee::attributes_field;
            continue;
        }
        if (k == "AbsorptionAmount" && v.type() == TagType::float_ && v.real() == 0.) {
            bee.fields |= Bee::absorption_field;
            continue;
        }
        if (k == "Tags" && v.type() == TagType::list && v.items().size() <= contracts::max_projectile_tags) {
            bee.fields |= Bee::tags_field;
            for (const auto& t : v.items()) {
                if (t.type() != TagType::string) return {};
                bee.tags.push_back(t.text());
            }
            continue;
        }
        if (k == "CustomName") {
            auto name = read_resident_name(v, protocol);
            if (!name) return {};
            bee.name = std::move(*name);
            continue;
        }
        if ((k == "CustomNameVisible" || k == "Glowing") && v == protocol::nbt::Tag::byte(1)) {
            (k == "Glowing" ? bee.glowing : bee.name_visible) = true;
            continue;
        }
        if (k == "TicksFrozen" && v.type() == TagType::int_ && v.integer() > 0) {
            bee.frozen = static_cast<std::int32_t>(v.integer());
            continue;
        }
        if (k == "active_effects" && v.type() == TagType::list && !v.items().empty() &&
            v.items().size() <= gameplay::effects::count) {
            std::vector<gameplay::effects::Effect> active;
            for (const auto& item : v.items()) {
                auto effect = anvil::saved_effects::read_levels(item);
                if (!effect || !anvil::saved_effects::same_record(item, anvil::saved_effects::save_levels(*effect))) return {};
                active.push_back(std::move(*effect));
            }
            std::ranges::sort(active, {}, &gameplay::effects::Effect::id);
            gameplay::hive_resident::keep_effects(bee, active);
            continue;
        }
        return {};
    }
    if (bee.extra()) bee.fields |= Bee::extra_field;
    if (!gameplay::hive_resident::valid(bee)) return {};
    return bee;
}

inline std::optional<gameplay::BlockEntity> read_hive(const protocol::nbt::Tag& tag, int protocol, bool placing = false) {
    using protocol::nbt::TagType;
    if (tag.type() != TagType::compound || (protocol != 769 && protocol != 772)) return {};
    gameplay::BlockEntity box;
    box.kind = gameplay::BlockType::other;
    auto& hive = box.hive.edit();
    for (const auto& k : tag.keys()) {
        const auto& v = *tag.find(k);
        if ((k == "x" || k == "y" || k == "z") && v.type() == TagType::int_) continue;
        if (k == "id" && v.type() == TagType::string && v.text() == "minecraft:beehive") continue;
        if (k == "keepPacked" && v.type() == TagType::byte_ && !v.integer()) continue;
        if (k == "components" && v.type() == TagType::compound && v.keys().empty()) continue;
        if (k == "flower_pos" && v.type() == TagType::int_array && v.array().size() == 3) {
            const auto& a = v.array();
            hive.flower = contracts::BlockPos{static_cast<int>(a[0]), static_cast<int>(a[1]), static_cast<int>(a[2])};
            continue;
        }
        if (k == "bees" && v.type() == TagType::list && v.items().size() <= 3) {
            for (const auto& data : v.items()) {
                auto occupant = read_occupant(data, protocol, placing);
                if (!occupant) return {};
                hive.bees.push_back(std::move(*occupant));
            }
            continue;
        }
        return {};
    }
    if (!hive.valid()) return {};
    return box;
}

} // namespace circuit::server
