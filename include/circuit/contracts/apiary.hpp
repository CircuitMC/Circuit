// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/components.hpp>
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/projectile.hpp>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace circuit::contracts::apiary {

// An effect of a bee: the level shown, then the longer ones underneath it.
struct EffectLevel {
    std::int32_t amplifier{}, duration{};
    bool ambient{}, particles{true}, icon{true};
    bool operator==(const EffectLevel&) const = default;
};
struct Effect {
    std::uint8_t id{};
    std::vector<EffectLevel> levels;
    bool operator==(const Effect&) const = default;
};
inline constexpr std::size_t max_effects = 64, max_effect_levels = 256;
inline constexpr std::size_t max_name_bytes = (1U << 20) + 64;

// A hive saves a bee without a world UUID, motion or activity. Generated
// nests can contain just its type. Preserve explicitly supplied defaults.
struct Bee {
    enum Field : std::uint16_t {
        age_field = 1, health_field = 2, nectar_field = 4, stung_field = 8,
        persistent_field = 16, invulnerable_field = 32, forced_field = 64, love_field = 128,
        anger_field = 256, attributes_field = 512, absorption_field = 1024, ai_field = 2048,
        silent_field = 4096, gravity_field = 8192, tags_field = 16384,
        extra_field = 32768, // set exactly when one of the fields below is
        regular = 2047
    };
    std::int32_t ticks{}, minimum{600}, age{}, forced{}, anger{};
    std::uint16_t fields{}, love{};
    float health{10.f};
    bool nectar{}, stung{}, persistent{}, invulnerable{}, no_ai{}, silent{}, no_gravity{};
    std::vector<std::string> tags;
    // Fields that few bees have. Their records keep the shorter form without them.
    ComponentPatch name{};
    bool name_visible{}, glowing{};
    std::int32_t frozen{};
    std::vector<Effect> effects;
    [[nodiscard]] bool extra() const noexcept {
        return !name.empty() || name_visible || glowing || frozen || !effects.empty();
    }
    [[nodiscard]] bool has(Field f) const noexcept { return fields & f; }
    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const Bee&) const = default;
};

struct Hive {
    std::optional<BlockPos> flower;
    std::vector<Bee> bees;
    [[nodiscard]] bool has_extra() const noexcept {
        for (const auto& bee : bees) if (bee.has(Bee::extra_field)) return true;
        return false;
    }
    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const Hive&) const = default;
};

class Record {
    std::shared_ptr<Hive> data_;
public:
    Record() = default;
    explicit Record(Hive h) : data_(std::make_shared<Hive>(std::move(h))) {}
    explicit operator bool() const noexcept { return bool(data_); }
    const Hive& operator*() const noexcept { return *data_; }
    const Hive* operator->() const noexcept { return data_.get(); }
    Hive& edit() {
        if (!data_) data_ = std::make_shared<Hive>();
        else if (!data_.unique()) data_ = std::make_shared<Hive>(*data_);
        return *data_;
    }
    bool operator==(const Record& other) const noexcept {
        return data_ == other.data_ || (data_ && other.data_ && *data_ == *other.data_);
    }
};

inline constexpr std::size_t max_payload =
    3 * (max_projectile_tag_bytes + 2 * max_projectile_tags + 64 + max_name_bytes + 8 +
         max_effects * (3 + 9 * max_effect_levels)) + 16;
[[nodiscard]] std::vector<std::byte> encode(const Record&);
[[nodiscard]] std::optional<Record> decode(std::span<const std::byte>);
} // namespace circuit::contracts::apiary
