// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "village_site.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace circuit::gameplay::places {

// The types of points of interest. 1.21.4 has no test instances.
inline constexpr std::array<std::string_view, 21> names{
    "armorer", "butcher", "cartographer", "cleric", "farmer", "fisherman", "fletcher", "leatherworker", "librarian",
    "mason", "shepherd", "toolsmith", "weaponsmith", "home", "meeting", "beehive", "bee_nest", "nether_portal",
    "lodestone", "test_instance", "lightning_rod"};
// A set of types: bit n stands for names[n].
using Types = std::uint32_t;

// The type of a state, or names.size() (probe villages/places).
inline std::size_t classify(BlockState state) {
    namespace site = detail::village;
    const auto at = [](std::string_view name) {
        return static_cast<std::size_t>(std::ranges::find(names, name) - names.begin());
    };
    const auto name = site::site_name(state);
    if (const auto job = site::occupation(name); job != contracts::Profession::none) {
        constexpr std::array<std::pair<contracts::Profession, std::string_view>, 13> jobs{{
            {contracts::Profession::armorer, "armorer"}, {contracts::Profession::butcher, "butcher"},
            {contracts::Profession::cartographer, "cartographer"}, {contracts::Profession::cleric, "cleric"},
            {contracts::Profession::farmer, "farmer"}, {contracts::Profession::fisherman, "fisherman"},
            {contracts::Profession::fletcher, "fletcher"}, {contracts::Profession::leatherworker, "leatherworker"},
            {contracts::Profession::librarian, "librarian"}, {contracts::Profession::mason, "mason"},
            {contracts::Profession::shepherd, "shepherd"}, {contracts::Profession::toolsmith, "toolsmith"},
            {contracts::Profession::weaponsmith, "weaponsmith"}}};
        return at(std::ranges::find(jobs, job, &decltype(jobs)::value_type::first)->second);
    }
    if (site::bed_head(state)) return at("home");
    if (name == "bell") return at("meeting");
    if (name == "test_instance_block") return at("test_instance");
    if (name == "lightning_rod") {
        // While it gives a signal it is none.
        for (const auto& [key, value] : registry::properties(*physics::registry_state_of(state)))
            if (key == "powered" && value == "true") return names.size();
        return at(name);
    }
    if (name == "beehive" || name == "bee_nest" || name == "nether_portal" || name == "lodestone") return at(name);
    return names.size();
}

inline Types type_of(BlockState state) {
    static const auto table = [] {
        std::vector<Types> out(registry::state_count() + 1);
        for (std::uint32_t s = 1; s < out.size(); ++s)
            if (const auto type = classify(BlockState::registered(s)); type < names.size()) out[s] = Types{1} << type;
        return out;
    }();
    const auto s = physics::registry_state_of(state);
    return s && *s < table.size() ? table[*s] : 0;
}

// Collects the nearest point of some types up to 256 blocks away.
class Search {
public:
    static constexpr int reach = 256;
    Search(contracts::BlockPos from, Types types) : from_(from), types_(types) {}

    [[nodiscard]] contracts::ChunkPos low() const { return contracts::chunk_of({from_.x - reach, 0, from_.z - reach}); }
    [[nodiscard]] contracts::ChunkPos high() const { return contracts::chunk_of({from_.x + reach, 0, from_.z + reach}); }
    [[nodiscard]] bool wants(BlockState state) const { return (type_of(state) & types_) != 0; }

    void consider(contracts::BlockPos at, BlockState state) {
        const auto type = type_of(state) & types_;
        if (!type) return;
        const auto x = std::int64_t{at.x} - from_.x, y = std::int64_t{at.y} - from_.y, z = std::int64_t{at.z} - from_.z;
        const auto distance = x*x + y*y + z*z;
        if (distance > reach * reach || (place_ && (distance > best_ || (distance == best_ && !before(at, *place_))))) return;
        best_ = distance;
        place_ = at;
        type_ = static_cast<std::size_t>(std::countr_zero(type));
    }

    [[nodiscard]] const std::optional<contracts::BlockPos>& place() const { return place_; }
    [[nodiscard]] std::string_view type() const { return names[type_]; }

private:
    // Equally far ones: the first column, and the last cell in it. The
    // official order inside a column also depends on how they came there.
    static bool before(contracts::BlockPos a, contracts::BlockPos b) {
        const auto p = contracts::chunk_of(a), q = contracts::chunk_of(b);
        return p != q ? p < q : b < a;
    }

    contracts::BlockPos from_;
    Types types_;
    std::int64_t best_{};
    std::optional<contracts::BlockPos> place_{};
    std::size_t type_{};
};

} // namespace circuit::gameplay::places
