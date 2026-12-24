// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/storage/entity_components.hpp>

namespace circuit::storage {

// The tick loop can use the stored star count without a protocol decoder.
// Recompute it on both storage boundaries to prevent an edited count from
// giving a plain rocket damage or hiding a malformed explosion list.
bool valid_rocket_charge(const gameplay::FireworkRocketPayload& r) {
    const auto& patch = r.projectile.components;
    if (patch.empty()) return !r.explosions;
    const auto* codec = protocol::ComponentCodec::for_protocol(patch.protocol());
    if (!codec) return false;
    const auto type = codec->type_id("fireworks");
    if (!type) return false;
    for (const auto& field : patch.added()) {
        if (field.type != *type) continue;
        const auto value = codec->to_save(*type, field.value, {});
        if (!value) return false;
        const auto* list = value->find("explosions");
        return (list ? list->items().size() : 0) == r.explosions;
    }
    return !r.explosions;
}

bool valid_arrow_data(const gameplay::Entity& e) {
    const auto& shot = e.arrow().shot;
    if (!shot) return true;
    const auto& patch = shot->copies_data ? shot->projectile.components : e.arrow_data();
    if (patch.empty()) return !shot->copies_data;
    const auto* codec = protocol::ComponentCodec::for_protocol(patch.protocol());
    if (!gameplay::PlayerArrow::has_data(patch) || !codec || codec->type_id("custom_data") != 0) return false;
    const auto& entry = patch.added().front();
    return codec->canonical_value(entry.type, entry.value, {}) == entry.value;
}

// Display text is an opaque custom_name component in the release that
// created it. Never flatten formatted names or transcode them through
// plain text on a column boundary.
bool canonical_name(const contracts::ComponentPatch& text) {
    if (text.empty()) return true;
    const auto* codec = protocol::ComponentCodec::for_protocol(text.protocol());
    if (!codec || codec->type_id("custom_name") != gameplay::AnimalName::custom_name ||
        text.added().size() != 1 || text.added().front().type != gameplay::AnimalName::custom_name) return false;
    const auto& field = text.added().front();
    return codec->canonical_value(field.type, field.value, {}) == field.value;
}

bool valid_components(const gameplay::Entity& e) {
    return canonical_name(e.animal_name()) &&
           (e.kind != gameplay::EntityKind::arrow || valid_arrow_data(e)) &&
           (e.kind != gameplay::EntityKind::firework_rocket || valid_rocket_charge(e.rocket()));
}
} // namespace circuit::storage
