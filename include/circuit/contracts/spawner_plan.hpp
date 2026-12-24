// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trial.hpp>
#include <algorithm>

// The creatures a spawner chooses from: what the 16 bytes of its clock and
// target (PassiveSpawner) do not hold. A spawner of one plain creature has
// no plan.
namespace circuit::contracts::cage_plan {

// Light levels that replace the usual rules for the place of a creature.
struct LightRule {
    std::uint8_t block_min{}, block_max{15}, sky_min{}, sky_max{15};
    [[nodiscard]] constexpr bool valid() const noexcept {
        return block_min <= block_max && block_max <= 15 && sky_min <= sky_max && sky_max <= 15;
    }
    [[nodiscard]] constexpr bool admits(int block, int sky) const noexcept {
        return block >= block_min && block <= block_max && sky >= sky_min && sky <= sky_max;
    }
    bool operator==(const LightRule&) const = default;
};

struct Candidate {
    trial::Spawn creature;
    std::optional<LightRule> light{};
    bool operator==(const Candidate&) const = default;
};

struct Plan {
    Candidate current;                                 // of the next pulse; without an id, still to be drawn
    std::vector<trial::Entry<Candidate>> potentials{}; // drawn from after each; none keeps the current one
    [[nodiscard]] bool valid() const noexcept;
    // Whether the version has all of the creatures.
    [[nodiscard]] bool fits(std::int32_t protocol) const noexcept {
        const auto known = [&](const Candidate& c) { return protocol == 772 || c.creature.id != "minecraft:happy_ghast"; };
        return known(current) && std::ranges::all_of(potentials, [&](const auto& row) { return known(row.data); });
    }
    [[nodiscard]] bool drawn() const noexcept { return !current.creature.id.empty(); }
    bool operator==(const Plan&) const = default;
};

class Record {
    std::shared_ptr<const Plan> data_{};
public:
    Record() = default;
    explicit Record(Plan value) : data_(std::make_shared<const Plan>(std::move(value))) {}
    explicit operator bool() const noexcept { return bool(data_); }
    const Plan& operator*() const noexcept { return *data_; }
    const Plan* operator->() const noexcept { return data_.get(); }
    bool operator==(const Record& other) const {
        return data_ == other.data_ || (data_ && other.data_ && *data_ == *other.data_);
    }
};

// At most trial::max_choices candidates and trial::max_payload bytes.
[[nodiscard]] std::vector<std::byte> encode(const Record&);
[[nodiscard]] std::optional<Record> decode(std::span<const std::byte>);

} // namespace circuit::contracts::cage_plan
