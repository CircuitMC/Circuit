// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <vector>

namespace circuit::gameplay::detail {

// A search is deterministic given its parameters and the answers to its
// probes. Recheck each distinct answer, including unavailable terrain, in
// the current world. No world pointers or generation counters survive.
template <class Profile, class Cell, class Path>
class RecentPaths {
    using Pos = contracts::BlockPos;
    struct Key {
        Pos start, goal;
        Profile profile;
        contracts::DimensionId dimension;
        int protocol, min_y, height;
        bool operator==(const Key&) const = default;
    };
    struct Probe {
        Pos at;
        Cell value;
    };
    struct Record {
        std::optional<Key> key;
        std::vector<Probe> probes;
        Path path;
    };
    std::array<Record, 32> recent_;

    // One index for the record being written. Stop collecting if the way
    // is too large to keep, without limiting the search itself.
    static constexpr std::size_t limit = 4096;
    struct Slot {
        std::uint16_t stamp{}, index{};
    };
    std::array<Slot, 2 * limit> slots_{};
    std::uint16_t stamp_{};

public:
    Path find(const RuleContext& ctx, const Profile& profile, Pos start, Pos goal, auto read, auto search,
              bool* rough = nullptr) {
        const Key key{start, goal, profile, ctx.dimension(), ctx.bundle().protocol, ctx.world().min_y, ctx.world().height};
        const std::hash<Pos> hash;
        auto& record = recent_[(hash(start) + 2 * hash(goal)) % recent_.size()];
        auto& probes = record.probes;
        if (record.key == key) {
            // Reading the animal terrain also observes rough ground, even
            // when a web and air give the same answer. Discard observations
            // from validation if the new search may take a different way.
            const bool before = rough && *rough;
            if (std::ranges::all_of(probes, [&](auto p) { return read(p.at) == p.value; })) return record.path;
            if (rough) *rough = before;
        }

        record.key.reset();
        probes.clear();
        if (!++stamp_) {
            slots_.fill({});
            ++stamp_;
        }
        const auto observe = [&](Pos p) {
            // Adjacent bodies and their margins overlap. Reuse pure
            // classifications within this search. Animal callbacks that
            // also report rough ground keep their ordinary read sequence.
            const auto h = hash(p);
            auto i = (h ^ h >> 15) % slots_.size();
            while (slots_[i].stamp == stamp_) {
                const auto& prior = probes[slots_[i].index];
                if (prior.at == p) return rough ? read(p) : prior.value;
                i = (i + 1) % slots_.size();
            }
            const auto value = read(p);
            if (probes.size() == limit) return value;
            slots_[i] = {stamp_, static_cast<std::uint16_t>(probes.size())};
            probes.push_back({p, value});
            return value;
        };
        auto result = search(observe);
        if (probes.size() < limit) {
            record.path = result;
            record.key.emplace(key);
        }
        return result;
    }
};
} // namespace circuit::gameplay::detail
