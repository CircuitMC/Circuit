// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <limits>
#include <new>

namespace circuit::gameplay::items {
namespace {
using contracts::ComponentPatch;
using contracts::ItemStack;
using Added = ComponentPatch::Added;
constexpr std::uint16_t damage_type = 3; // both 769 and 772
constexpr auto largest_counter = std::numeric_limits<std::uint16_t>::max();

bool supported(std::int32_t protocol) noexcept { return protocol == 769 || protocol == 772; }

// A canonical nonnegative VarInt has no redundant final zero group.
std::optional<std::int32_t> decode(std::span<const std::byte> bytes) noexcept {
    if (bytes.empty() || bytes.size() > 5) return {};
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const auto octet = std::to_integer<unsigned>(bytes[i]);
        if ((i == 4 && octet > 7) || (i != 0 && octet == 0) ||
            ((octet & 128u) != 0) != (i + 1 < bytes.size())) return {};
        value |= (octet & 127u) << (7 * i);
    }
    return static_cast<std::int32_t>(value);
}

Added encode(std::int32_t value) {
    Added out{damage_type, {}};
    while (value >= 128) {
        out.value.push_back(static_cast<std::byte>((value & 127) | 128));
        value >>= 7;
    }
    out.value.push_back(static_cast<std::byte>(value));
    return out;
}

ComponentPatch replace(const ComponentPatch& patch, std::int32_t protocol, std::optional<std::int32_t> raw) {
    std::vector<Added> entries;
    entries.reserve(patch.added().size() + (raw ? 1u : 0u));
    for (const auto& a : patch.added()) {
        if (raw && a.type >= damage_type) {
            entries.push_back(encode(*raw));
            raw.reset();
        }
        if (a.type != damage_type) entries.push_back(a);
    }
    if (raw) entries.push_back(encode(*raw));
    const auto removed = patch.removed();
    return ComponentPatch::make(protocol, std::move(entries), {removed.begin(), removed.end()}, patch.typed());
}

struct State {
    std::optional<std::int32_t> raw;
    bool extra{};
};

std::optional<State> inspect(const ItemStack& stack) noexcept {
    const auto* defaults = info(stack.item);
    const auto& patch = stack.components;
    if (!defaults || (!patch.empty() && !supported(patch.protocol()))) return {};
    const auto limit = max_damage(stack);
    if (stack.damage > limit) return {};
    const bool removed = removes_limit(patch, damage_type);
    State state;
    for (const auto& entry : patch.added()) {
        if (entry.type > damage_type) break;
        if (entry.type != damage_type) continue;
        if (removed || state.extra) return {};
        state.raw = decode(entry.value);
        if (!state.raw || std::min(*state.raw, limit) != stack.damage) return {};
        if (*state.raw == stack.damage && (stack.damage || defaults->max_damage)) return {};
        state.extra = true;
    }
    if (removed && stack.damage) return {};
    if (!state.extra && !removed && (stack.damage || defaults->max_damage)) state.raw = stack.damage;
    return state;
}

bool write(ItemStack& stack, std::int32_t protocol, std::int32_t raw, bool had_extra) noexcept {
    const auto effective = std::min(raw, max_damage(stack));
    if (effective < 0 || effective > largest_counter) return false;
    const bool extra = raw != effective || (!raw && !info(stack.item)->max_damage);
    if (extra || had_extra) {
        try {
            stack.components = replace(stack.components, protocol, extra ? std::optional{raw} : std::nullopt);
        } catch (const std::bad_alloc&) {
            return false;
        }
    }
    stack.damage = static_cast<std::uint16_t>(effective);
    return true;
}
} // namespace

bool valid_damage(const ItemStack& stack) noexcept { return inspect(stack).has_value(); }

std::optional<std::int32_t> raw_damage(const ItemStack& stack) noexcept {
    const auto state = inspect(stack);
    return state ? state->raw : std::nullopt;
}

bool has_damage(const ItemStack& stack) noexcept { return raw_damage(stack).has_value(); }

bool assign_damage(ItemStack& stack, std::int32_t protocol, std::optional<std::int32_t> delta) noexcept {
    const auto& patch = stack.components;
    if (stack.damage || !supported(protocol) || (!patch.empty() && patch.protocol() != protocol)) return false;
    const auto state = inspect(stack);
    if (!state || state->extra) return false;
    if (!delta) return true;
    if (*delta < 0 || removes_limit(patch, damage_type)) return false;
    return write(stack, protocol, *delta, false);
}

std::optional<DamageParts> split_damage(const ItemStack& stack) noexcept {
    const auto state = inspect(stack);
    if (!state) return {};
    if (!state->extra)
        return DamageParts{stack.damage ? state->raw : std::nullopt, stack.components};
    try {
        return DamageParts{state->raw, replace(stack.components, stack.components.protocol(), {})};
    } catch (const std::bad_alloc&) {
        return {};
    }
}

bool set_damage(ItemStack& stack, std::int32_t value) noexcept {
    const auto state = inspect(stack);
    const auto limit = max_damage(stack);
    if (!state || !state->raw || limit <= 0 || limit > largest_counter) return false;
    const auto raw = std::clamp(value, 0, limit);
    if (raw == *state->raw) return true;
    return write(stack, stack.components.protocol(), raw, state->extra);
}

// A limit can be removed independently of the item type. The unbreakable
// marker is component 4 in both supported releases.
std::int32_t wear_limit(const ItemStack& stack) noexcept {
    const auto maximum = max_damage(stack);
    if (maximum <= 0 || maximum > largest_counter ||
        stack.empty() || !has_damage(stack)) return 0;
    for (const auto& entry : stack.components.added()) if (entry.type == 4) return 0;
    return maximum;
}

// Return whether a slot update is needed. Compare in a wide type before
// incrementing so an already exhausted stack cannot wrap to pristine.
bool apply_wear(ItemStack& stack, std::int32_t amount) noexcept {
    if (amount <= 0) return false;
    const auto maximum = wear_limit(stack);
    if (!maximum) return false;
    const auto damage = static_cast<std::int64_t>(stack.damage) + amount;
    if (damage < maximum) return set_damage(stack, static_cast<std::int32_t>(damage));
    stack = {};
    return true;
}
} // namespace circuit::gameplay::items
