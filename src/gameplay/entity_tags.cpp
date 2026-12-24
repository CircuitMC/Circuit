// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/world_types.hpp>
#include <utility>

namespace circuit::gameplay {
namespace {
// The list kept inside the payload, for the kinds that saved one before
// marker 295 existed. Every other kind uses EntityHeader::labels.
template <class E>
auto payload_tags(E& e) -> decltype(&e.labels) {
    if (!e.matches_kind()) return nullptr;
    if (e.has_ground_body()) return &e.hostile_mob().tags;
    if (e.fish_family()) return &e.fish().tags;
    if (e.hanging()) return &e.wall().tags;
    if (e.exhibition()) return &e.exhibit().tags;
    if (e.kind == EntityKind::evoker_fangs) return &e.fangs().tags;
    if (e.kind == EntityKind::eye_of_ender) return &e.eye().tags;
    if (e.kind == EntityKind::ominous_item_spawner) return &e.ominous_item().tags;
    return nullptr;
}

// The hash of a Java string: 31 h + c over its UTF-16 units.
std::uint32_t string_hash(std::string_view text) noexcept {
    std::uint32_t hash{};
    const auto unit = [&](std::uint32_t c) { hash = 31 * hash + c; };
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const std::size_t size = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        std::uint32_t c = size == 1 ? lead : lead & (0x7f >> size);
        for (std::size_t k = 1; k < size && i + k < text.size(); ++k)
            c = c << 6 | (static_cast<unsigned char>(text[i + k]) & 0x3f);
        i += size;
        if (c < 0x10000) unit(c);
        else {
            unit(0xd800 + ((c - 0x10000) >> 10));
            unit(0xdc00 + ((c - 0x10000) & 0x3ff));
        }
    }
    return hash ^ (hash >> 16);
}
} // namespace

std::optional<EntityTags> EntityTags::with(std::string_view name) const {
    std::vector<std::string> names(values().begin(), values().end());
    names.emplace_back(name);
    // The set starts with 16 buckets and doubles above three quarters full.
    std::size_t buckets = 16;
    while (names.size() * 4 > buckets * 3) buckets *= 2;
    std::ranges::stable_sort(names, {}, [&](const std::string& tag) { return string_hash(tag) & (buckets - 1); });
    return make(std::move(names));
}

std::optional<EntityTags> EntityTags::without(std::string_view name) const {
    std::vector<std::string> names(values().begin(), values().end());
    std::erase(names, name);
    return make(std::move(names));
}

bool Entity::own_tag_slot() const noexcept {
    return has_ground_body() || fish_family() || hanging() || exhibition() || undead_family() ||
           directional_projectile() || has_separate_tag_slot(kind) || kind == EntityKind::evoker_fangs ||
           kind == EntityKind::eye_of_ender || kind == EntityKind::ominous_item_spawner || kind == EntityKind::trident;
}

const EntityTags& Entity::tags() const noexcept {
    if (const auto* own = payload_tags(*this)) return *own;
    return projectile_tags();
}

bool Entity::set_tags(EntityTags value) {
    if (!own_tag_slot()) {
        labels = std::move(value);
        return true;
    }
    if (auto* own = payload_tags(*this)) {
        *own = std::move(value);
        return true;
    }
    return set_projectile_tags(std::move(value));
}
} // namespace circuit::gameplay
