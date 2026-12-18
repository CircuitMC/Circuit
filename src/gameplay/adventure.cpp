// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/adventure.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/protocol/nbt.hpp>
#include "block_registry_data.hpp"
#include <algorithm>
#include <charconv>
#include <optional>
#include <span>
#include <vector>

namespace circuit::gameplay::adventure {
namespace {
// Both pinned schemas number these components alike. Their block sets
// contain block registry IDs, not block-state palette IDs.
enum class Permission : std::uint16_t { place_on = 11, mine = 12 };

using Bytes = std::span<const std::byte>;

bool consume(Bytes& bytes, std::byte value) {
    if (bytes.empty() || bytes.front() != value) return false;
    bytes = bytes.subspan(1);
    return true;
}

// The codec's limit for arrays and holder sets also bounds every block
// ID. Accept only the canonical nonnegative VarInt within that limit.
std::optional<unsigned> number(Bytes& bytes) {
    unsigned value = 0;
    for (unsigned shift = 0; shift <= 14 && !bytes.empty(); shift += 7) {
        const unsigned b = std::to_integer<unsigned>(bytes.front());
        bytes = bytes.subspan(1);
        value |= (b & 127u) << shift;
        if (b < 128) {
            if ((shift && !b) || value > (1u << 16)) return std::nullopt;
            return value;
        }
    }
    return std::nullopt;
}

// Keys and values in both block-state tables are lower-case ASCII tokens.
std::optional<std::string_view> token(Bytes& bytes) {
    const auto length = number(bytes);
    if (!length || !*length || *length > 32767 || *length > bytes.size()) return std::nullopt;
    const std::string_view value(reinterpret_cast<const char*>(bytes.data()), *length);
    if (!std::ranges::all_of(value, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        })) return std::nullopt;
    bytes = bytes.subspan(*length);
    return value;
}

std::optional<unsigned> decimal(std::string_view text) {
    if (text.empty() || (text.size() > 1 && text.front() == '0')) return std::nullopt;
    unsigned number{};
    const auto end = text.data() + text.size();
    const auto [tail, ec] = std::from_chars(text.data(), end, number);
    if (ec != std::errc{} || tail != end) return std::nullopt;
    return number;
}

// Use X, Y, Z for inclusive bounds on the axis property. Other enum orders
// are not inferred from the alphabet or from palette indices.
std::optional<unsigned> comparable(std::string_view name, std::string_view text) {
    if (name != "axis") return decimal(text);
    if (text == "x") return 0;
    if (text == "y") return 1;
    if (text == "z") return 2;
    return std::nullopt;
}

bool bound(Bytes& bytes, std::string_view name, std::optional<unsigned>& value) {
    if (consume(bytes, std::byte{0})) return true;
    if (!consume(bytes, std::byte{1})) return false;
    const auto text = token(bytes);
    if (!text) return false;
    value = comparable(name, *text);
    return value.has_value();
}

// A present endpoint must denote a value supported by the property.
bool in_domain(const registry::data::PropertyData& property, std::optional<unsigned> bound) {
    if (!bound) return true;
    const auto values = std::span(registry::data::values + property.first_value, property.value_count);
    return std::ranges::any_of(values, [&](std::string_view s) { return comparable(property.name, s) == bound; });
}

bool properties(Bytes& bytes, unsigned block, unsigned state, bool& matches) {
    if (consume(bytes, std::byte{0})) return true;
    if (!consume(bytes, std::byte{1})) return false;
    const auto count = number(bytes);
    if (!count || *count > 255) return false; // BlockData::property_count is a byte.
    const auto actual = registry::properties(state);
    // A duplicate key is invalid even on an alternative which lacks that
    // property. Keep views into the component and validate every clause.
    std::vector<std::string_view> seen;
    seen.reserve(*count);
    for (unsigned i = 0; i < *count; ++i) {
        const auto name = token(bytes);
        if (!name || std::ranges::find(seen, *name) != seen.end()) return false;
        seen.push_back(*name);
        const auto property = std::ranges::find(actual, *name, &registry::Property::first);
        if (property == actual.end()) matches = false;
        if (consume(bytes, std::byte{1})) {
            const auto wanted = token(bytes);
            if (!wanted) return false;
            if (matches && property->second != *wanted) matches = false;
        } else {
            std::optional<unsigned> low, high;
            if (!consume(bytes, std::byte{0}) || !bound(bytes, *name, low) || !bound(bytes, *name, high)) return false;
            if (matches && (low || high)) {
                const auto first = registry::data::blocks[block].first_property;
                const auto& domain = registry::data::properties[first + (property - actual.begin())];
                if (!in_domain(domain, low) || !in_domain(domain, high)) return false;
                const auto value = comparable(*name, property->second);
                if (!value || (low && *value < *low) || (high && *value > *high)) matches = false;
            }
        }
    }
    return true;
}

// A zero holder-set prefix carries a resource location. Compare the
// exact bytes against names validated by the pack resolver. Unbound
// or missing tags cannot authorize even as part of a disjunction.
bool tagged(Bytes& bytes, const GameData* data, unsigned block, bool& clause) {
    const auto length = number(bytes);
    if (!data || !length || !*length || *length > 32767 || *length > bytes.size()) return false;
    const std::string_view name(reinterpret_cast<const char*>(bytes.data()), *length);
    bytes = bytes.subspan(*length);
    const auto tag = data->block_tags.find(name);
    if (tag == data->block_tags.end()) return false;
    clause = std::ranges::binary_search(tag->second, block);
    return true;
}

bool block_set(Bytes& bytes, const registry::data::VersionTable& table, unsigned block, const GameData* data, bool& matches) {
    // Absent is unrestricted. A present holder set with count 1 is an
    // empty explicit list and matches nothing.
    if (consume(bytes, std::byte{0})) {
        matches = true;
        return true;
    }
    if (!consume(bytes, std::byte{1})) return false;
    const auto holders = number(bytes);
    if (!holders) return false;
    if (*holders == 0) return tagged(bytes, data, block, matches);
    for (unsigned i = 1; i < *holders; ++i) {
        const auto id = number(bytes);
        if (!id || *id >= table.block_count) return false;
        if (table.blocks[*id].block == block) matches = true;
    }
    return true;
}

// A malformed or unrecognized encoding invalidates all alternatives,
// even when an earlier clause already matches.
bool restrictions(Bytes& bytes, unsigned state, bool legacy, bool& matches) {
    if (consume(bytes, std::byte{1})) {
        protocol::Reader reader(bytes);
        const auto tag = protocol::nbt::read_network(reader, {.reject_duplicate_keys = true});
        if (!tag || tag->type() != protocol::nbt::TagType::compound) return false;
        bytes = reader.rest();
        // On 772 the empty compound checks for a block entity. Anything
        // more specific requires its actual data, unavailable here.
        matches = matches && !legacy && tag->keys().empty() && !registry::block_entity_type(state).empty();
    } else if (!consume(bytes, std::byte{0})) return false;
    if (legacy) return true;

    // 772 has exact component matchers followed by partial matchers.
    // The only nonempty encoding handled here is a single damage value.
    if (consume(bytes, std::byte{1})) {
        constexpr std::byte damage_type{3};
        if (!consume(bytes, damage_type)) return false;
        protocol::Reader reader(bytes);
        const auto damage = reader.varint();
        if (!damage || *damage < 0 || reader.position_in_input() != protocol::varint_size(*damage)) return false;
        // Exact damage in a block predicate does not compare tool wear
        // or constrain the target. Keep the holder, state and NBT result.
        bytes = reader.rest();
    } else if (!consume(bytes, std::byte{0})) return false;
    return consume(bytes, std::byte{0}); // no partial matchers
}

bool predicate(Bytes& bytes, const registry::data::VersionTable& table, unsigned block, unsigned state,
               const GameData* data, bool legacy, bool& match) {
    bool clause = false;
    if (!block_set(bytes, table, block, data, clause)) return false;
    if (!properties(bytes, block, state, clause) || !restrictions(bytes, state, legacy, clause)) return false;
    match |= clause;
    return true;
}

bool permits(const contracts::VersionBundle& version, const contracts::ItemStack& held, BlockState target,
             Permission permission, const GameData* data) {
    const auto& patch = held.components;
    if (held.empty() || patch.protocol() != version.protocol || version.schema.component_schema != version.protocol ||
        target.is_air() || target.is_unloaded() || !BlockState::decode(target.raw())) return false;
    const bool legacy = version.protocol == 769;
    if ((!legacy && version.protocol != 772) ||
        version.schema.content_release != (legacy ? "1.21.4" : "1.21.8")) return false;
    const auto type = static_cast<std::uint16_t>(permission);
    const auto added = patch.added();
    const auto entry = std::ranges::find(added, type, &contracts::ComponentPatch::Added::type);
    if (entry == added.end() || std::ranges::find(patch.removed(), type) != patch.removed().end()) return false;

    const auto state = registry_equivalent(target);
    if (!state || !registry::to_wire(version.schema.content_release, *state)) return false;
    const auto block = registry::block_of(*state);
    if (!block) return false;
    const auto tables = std::span(registry::data::versions, registry::data::version_count);
    const auto table = std::ranges::find(tables, version.schema.content_release, &registry::data::VersionTable::release);
    if (table == tables.end()) return false;

    Bytes bytes = entry->value;
    if (data && data->block_tag_protocol != version.protocol) data = nullptr;
    const auto count = number(bytes);
    if (!count) return false;
    // OR across clauses, but even after a match the complete component
    // must use a known encoding. Never authorize from a valid prefix.
    bool match = false;
    for (unsigned i = 0; i < *count; ++i)
        if (!predicate(bytes, *table, *block, *state, data, legacy, match)) return false;
    if (legacy && !consume(bytes, std::byte{0}) && !consume(bytes, std::byte{1})) return false; // showTooltip
    return match && bytes.empty();
}
} // namespace

bool can_place_on(const contracts::VersionBundle& version, const contracts::ItemStack& held, BlockState clicked, const GameData* data) {
    return permits(version, held, clicked, Permission::place_on, data);
}

bool can_break(const contracts::VersionBundle& version, const contracts::ItemStack& held, BlockState target, const GameData* data) {
    return permits(version, held, target, Permission::mine, data);
}

} // namespace circuit::gameplay::adventure
