// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace circuit::gameplay {
enum class EntityKind : std::uint8_t;

// Immutable release data. A known registry type with no simulation
// descriptor still owns its complete interval in a weighted draw.
struct BiomePopulation {
    enum class Category { monster, creature, ambient, axolotls, underground, aquatic, fish, misc, count };
    struct Group {
        std::string type;
        std::optional<EntityKind> kind;
        int weight{}, minimum{}, maximum{};
        bool operator==(const Group&) const = default;
    };
    struct Pool {
        std::vector<Group> groups;
        int total{};

        [[nodiscard]] const Group* draw(int value) const noexcept {
            if (value < 0 || value >= total) return nullptr;
            for (const auto& group : groups) {
                if (value < group.weight) return &group;
                value -= group.weight;
            }
            return nullptr;
        }
        [[nodiscard]] bool permits(EntityKind kind) const noexcept {
            for (const auto& group : groups) if (group.kind == kind && group.weight) return true;
            return false;
        }
    };
    struct Cost {
        std::string type;
        std::optional<EntityKind> kind;
        double charge{}, budget{};
    };

    std::array<Pool, static_cast<std::size_t>(Category::count)> pools;
    std::vector<Cost> costs;
    float generation_chance{.1f};

    [[nodiscard]] const Pool& pool(Category category) const { return pools.at(static_cast<std::size_t>(category)); }
    [[nodiscard]] const Cost* cost(EntityKind kind) const noexcept {
        for (const auto& entry : costs) if (entry.kind == kind) return &entry;
        return nullptr;
    }
};
} // namespace circuit::gameplay
