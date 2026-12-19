// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/equippable.hpp>
#include <circuit/contracts/instrument.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::contracts {
namespace {
using Bytes = std::span<const std::byte>;

// Both pinned component schemas use type 28. The registry sizes below match
// the generated tables in src/protocol/component_schema.cpp.
constexpr std::uint16_t type = 28;

bool known(std::int32_t protocol) noexcept { return protocol == 769 || protocol == 772; }

// Only canonical nonnegative VarInts are used here. The largest value is
// the holder-set count, bounded by the component codec at 2^16.
std::optional<unsigned> number(Bytes& in, unsigned max) noexcept {
    unsigned value{};
    for (unsigned shift = 0; shift <= 14 && !in.empty(); shift += 7) {
        const auto b = std::to_integer<unsigned>(in.front());
        in = in.subspan(1);
        value |= (b & 127u) << shift;
        if (b < 128) {
            if ((shift && b == 0) || value > max) return {};
            return value;
        }
    }
    return {};
}

bool flag(Bytes& in, bool& value) noexcept {
    if (in.empty() || in.front() > std::byte{1}) return false;
    value = in.front() == std::byte{1};
    in = in.subspan(1);
    return true;
}

bool identifier(Bytes& in, std::string_view& text) noexcept {
    const auto size = number(in, 32767);
    if (!size || !*size || *size > in.size()) return false;
    text = {reinterpret_cast<const char*>(in.data()), *size};
    in = in.subspan(*size);
    const auto colon = text.find(':');
    if (colon == text.size() - 1) return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = text[i];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' || i == colon) continue;
        if (c != '/' || (colon != text.npos && i < colon)) return false;
    }
    return true;
}

bool resource(Bytes& in, std::string_view& text) noexcept {
    bool present{};
    return flag(in, present) && (!present || identifier(in, text));
}

bool sound(Bytes& in, unsigned count, EquipSoundHolder& value) noexcept {
    const auto start = in;
    const auto holder = number(in, count);
    if (!holder) return false;
    if (*holder) {
        value.id = static_cast<std::int32_t>(*holder - 1);
    } else {
        bool fixed{};
        if (!identifier(in, value.name) || !flag(in, fixed)) return false;
        if (fixed) {
            if (in.size() < 4) return false;
            std::uint32_t bits{};
            for (auto b : in.first(4)) bits = (bits << 8) | std::to_integer<std::uint32_t>(b);
            value.range = std::bit_cast<float>(bits);
            if (!std::isfinite(*value.range)) return false;
            in = in.subspan(4);
        }
    }
    value.bytes = start.first(start.size() - in.size());
    return true;
}

bool entities(Bytes& in, unsigned count, EquipEntitySet& value) noexcept {
    bool present{};
    if (!flag(in, present)) return false;
    if (!present) return true;
    const auto start = in;
    const auto size = number(in, 1u << 16);
    if (!size) return false;
    if (*size == 0) {
        if (!identifier(in, value.tag)) return false;
    } else {
        if (*size - 1 > in.size()) return false;
        for (unsigned i = 1; i < *size; ++i)
            if (!number(in, count - 1)) return false;
    }
    value.bytes = start.first(start.size() - in.size());
    return true;
}
} // namespace

std::optional<bool> EquipEntitySet::allows(std::int32_t registry_id) const noexcept {
    if (registry_id < 0) return false;
    if (bytes.empty()) return true;
    auto in = bytes;
    const auto size = number(in, 1u << 16);
    if (!size || !*size) return {};
    bool found{};
    for (unsigned i = 1; i < *size; ++i) {
        const auto id = number(in, 150);
        if (!id) return {};
        if (*id == static_cast<unsigned>(registry_id)) found = true;
    }
    if (!in.empty()) return {};
    return found;
}

std::optional<EquipSoundHolder> item_sound(std::int32_t protocol, Bytes& in) noexcept {
    auto next = in;
    EquipSoundHolder value;
    if (!known(protocol) || !sound(next, protocol == 772 ? 1728 : 1651, value)) return {};
    in = next;
    return value;
}

bool has_instrument(const ComponentPatch& patch) noexcept {
    if (!known(patch.protocol())) return false;
    const auto id = patch.protocol() == 769 ? 50 : 52;
    return std::ranges::any_of(patch.added(), [id](const auto& part) { return part.type == id; });
}

bool removes_instrument(const ComponentPatch& patch) noexcept {
    if (!known(patch.protocol())) return false;
    const auto id = patch.protocol() == 769 ? 50 : 52;
    return std::ranges::find(patch.removed(), id) != patch.removed().end();
}

bool removes_use_cooldown(const ComponentPatch& patch) noexcept {
    if (!known(patch.protocol())) return false;
    const auto id = patch.protocol() == 769 ? 24 : 23;
    return std::ranges::find(patch.removed(), id) != patch.removed().end();
}

std::optional<UseCooldown> use_cooldown_value(Bytes in) {
    if (in.size() < 5) return {};
    std::uint32_t bits{};
    for (auto b : in.first(4)) bits = (bits << 8) | std::to_integer<std::uint32_t>(b);
    const auto seconds = std::bit_cast<float>(bits);
    if (!std::isfinite(seconds) || seconds <= 0) return {};
    in = in.subspan(4);
    std::string_view group;
    if (!resource(in, group) || !in.empty()) return {};
    std::string name(group);
    if (!name.empty() && !name.contains(':')) name.insert(0, "minecraft:");
    return UseCooldown{seconds, std::move(name)};
}

std::optional<UseCooldown> use_cooldown(const ComponentPatch& patch) {
    if (!known(patch.protocol())) return {};
    const auto id = patch.protocol() == 769 ? 24 : 23;
    for (const auto& part : patch.added())
        if (part.type == id) return use_cooldown_value(part.value);
    return {};
}

bool has_equippable(const ComponentPatch& patch) noexcept {
    return known(patch.protocol()) && std::ranges::any_of(patch.added(), [](const auto& part) { return part.type == type; });
}

bool removes_equippable(const ComponentPatch& patch) noexcept {
    return known(patch.protocol()) && std::ranges::find(patch.removed(), type) != patch.removed().end();
}

std::optional<Equippable> equippable_value(std::int32_t protocol, Bytes in) noexcept {
    if (!known(protocol)) return {};
    const bool modern = protocol == 772;
    const unsigned sound_count = modern ? 1728 : 1651;
    const auto slot = number(in, modern ? 7 : 6);
    Equippable result;
    if (!slot || !sound(in, sound_count, result.equip_sound) || !resource(in, result.asset_id) ||
        !resource(in, result.camera_overlay) || !entities(in, modern ? 151 : 149, result.allowed_entities) ||
        !flag(in, result.dispensable) || !flag(in, result.swappable) || !flag(in, result.damage_on_hurt)) return {};
    result.slot = static_cast<EquipSlot>(*slot);
    if (modern && (!flag(in, result.equip_on_interact) || !flag(in, result.can_be_sheared) ||
                   !sound(in, sound_count, result.shearing_sound))) return {};
    if (!in.empty()) return {};
    return result;
}

std::optional<Equippable> equippable(const ComponentPatch& patch) noexcept {
    if (!known(patch.protocol()) || removes_equippable(patch)) return {};
    const ComponentPatch::Added* found = nullptr;
    for (const auto& part : patch.added()) {
        if (part.type != type) continue;
        if (found) return {};
        found = &part;
    }
    return found ? equippable_value(patch.protocol(), found->value) : std::nullopt;
}

} // namespace circuit::contracts
