// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/apiary.hpp>
#include <algorithm>
#include <bit>
#include <stdexcept>
#include <type_traits>

namespace circuit::contracts::apiary {
bool Bee::valid() const noexcept {
    return has(extra_field) == extra() && ticks >= 0 && minimum >= 0 && forced >= 0 && anger >= 0 && love <= 600 &&
           health > 0.f && health <= 10.f && (has(health_field) || health == 10.f) &&
           (!age || has(age_field)) && (!forced || has(forced_field)) && (!love || has(love_field)) &&
           (!anger || has(anger_field)) && (!nectar || has(nectar_field)) && (!stung || has(stung_field)) &&
           (!persistent || has(persistent_field)) && (!invulnerable || has(invulnerable_field)) &&
           (!no_ai || has(ai_field)) && (!silent || has(silent_field)) && (!no_gravity || has(gravity_field)) &&
           (tags.empty() || has(tags_field)) && valid_projectile_tags(tags) &&
           frozen >= 0 && name.value_bytes() < max_name_bytes && effects.size() <= max_effects &&
           std::ranges::all_of(effects, [](const Effect& e) { return !e.levels.empty() && e.levels.size() <= max_effect_levels; });
}
bool Hive::valid() const noexcept {
    return (!flower || within_border(*flower)) && bees.size() <= 3 && std::ranges::all_of(bees, &Bee::valid);
}

std::vector<std::byte> encode(const Record& record) {
    if (!record || !record->valid()) throw std::invalid_argument("invalid hive");
    std::vector<std::byte> bytes;
    const auto write = [&]<class T>(T n) {
        auto value = static_cast<std::make_unsigned_t<T>>(n);
        for (unsigned i = 0; i < sizeof(T); ++i) bytes.push_back(static_cast<std::byte>(value >> (8*i)));
    };
    write(static_cast<std::uint8_t>(record->bees.size() | (record->flower ? 4 : 0)));
    if (const auto pos = record->flower) {
        write(pos->x); write(pos->y); write(pos->z);
    }
    for (const auto& b : record->bees) {
        write(b.ticks); write(b.minimum); write(b.fields); write(b.age); write(b.forced); write(b.love); write(b.anger);
        write(std::bit_cast<std::uint32_t>(b.health));
        write(static_cast<std::uint8_t>(b.nectar | (b.stung << 1) | (b.persistent << 2) |
              (b.invulnerable << 3) | (b.no_ai << 4) | (b.silent << 5) | (b.no_gravity << 6)));
        write(static_cast<std::uint16_t>(b.tags.size()));
        for (const auto& name : b.tags) {
            write(static_cast<std::uint16_t>(name.size()));
            for (unsigned char c : name) bytes.push_back(static_cast<std::byte>(c));
        }
        if (!b.has(Bee::extra_field)) continue;
        write(static_cast<std::uint8_t>(b.name_visible | (b.glowing << 1)));
        write(b.frozen);
        write_patch(bytes, b.name);
        write(static_cast<std::uint8_t>(b.effects.size()));
        for (const auto& effect : b.effects) {
            write(effect.id);
            write(static_cast<std::uint16_t>(effect.levels.size()));
            for (const auto& level : effect.levels) {
                write(level.amplifier); write(level.duration);
                write(static_cast<std::uint8_t>(level.ambient | (level.particles << 1) | (level.icon << 2)));
            }
        }
    }
    return bytes;
}

std::optional<Record> decode(std::span<const std::byte> bytes) {
    if (bytes.size() > max_payload) return {};
    const auto take = [&]<class T>(T& n) {
        if (bytes.size() < sizeof(T)) return false;
        std::uint32_t value{};
        for (unsigned i = 0; i < sizeof(T); ++i) value |= std::to_integer<std::uint32_t>(bytes[i]) << (8*i);
        n = std::bit_cast<T>(static_cast<std::make_unsigned_t<T>>(value));
        bytes = bytes.subspan(sizeof(T));
        return true;
    };
    Hive hive;
    std::uint8_t header{};
    if (!take(header) || header > 7) return {};
    if (header & 4) {
        auto& p = hive.flower.emplace();
        if (!take(p.x) || !take(p.y) || !take(p.z)) return {};
    }
    hive.bees.resize(header & 3);
    for (auto& b : hive.bees) {
        std::uint8_t flags{};
        std::uint32_t health{};
        std::uint16_t count{};
        if (!take(b.ticks) || !take(b.minimum) || !take(b.fields) || !take(b.age) || !take(b.forced) ||
            !take(b.love) || !take(b.anger) || !take(health) || !take(flags) || flags > 127 ||
            !take(count) || count > max_projectile_tags) return {};
        b.health = std::bit_cast<float>(health);
        b.nectar = flags & 1;
        b.stung = flags & 2;
        b.persistent = flags & 4;
        b.invulnerable = flags & 8;
        b.no_ai = flags & 16;
        b.silent = flags & 32;
        b.no_gravity = flags & 64;
        for (unsigned i = 0; i < count; ++i) {
            std::uint16_t size{};
            if (!take(size) || bytes.size() < size) return {};
            b.tags.emplace_back(reinterpret_cast<const char*>(bytes.data()), size);
            bytes = bytes.subspan(size);
        }
        if (!b.has(Bee::extra_field)) continue;
        std::uint8_t shown{}, effects{};
        if (!take(shown) || shown > 3 || !take(b.frozen)) return {};
        b.name_visible = shown & 1;
        b.glowing = shown & 2;
        auto name = read_patch(bytes);
        if (!name || !take(effects) || effects > max_effects) return {};
        b.name = std::move(*name);
        for (unsigned i = 0; i < effects; ++i) {
            auto& effect = b.effects.emplace_back();
            std::uint16_t levels{};
            if (!take(effect.id) || !take(levels) || !levels || levels > max_effect_levels) return {};
            for (unsigned n = 0; n < levels; ++n) {
                auto& level = effect.levels.emplace_back();
                std::uint8_t bits{};
                if (!take(level.amplifier) || !take(level.duration) || !take(bits) || bits > 7) return {};
                level.ambient = bits & 1;
                level.particles = bits & 2;
                level.icon = bits & 4;
            }
        }
    }
    if (!bytes.empty() || !hive.valid()) return {};
    return Record{std::move(hive)};
}
} // namespace circuit::contracts::apiary
