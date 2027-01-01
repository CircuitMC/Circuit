// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_query.hpp"
#include "server_data.hpp"
#include "../gameplay/places.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/runtime/engine.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::server {

namespace places = gameplay::places;

std::optional<std::uint32_t> place_types(const data::DataPacks* packs, std::int32_t protocol, std::string_view id, bool tag) {
    const auto bit = [&](std::string_view name) -> places::Types {
        if (!std::ranges::contains(point_of_interest_names(protocol), name)) return 0;
        const auto at = std::ranges::find(places::names, name.substr(name.find(':') + 1)) - places::names.begin();
        return places::Types{1} << at;
    };
    if (!tag) {
        const auto type = bit(id);
        return type ? std::optional(type) : std::nullopt;
    }
    const auto* members = packs ? packs->tag("point_of_interest_type", id) : nullptr;
    if (!members) return {};
    places::Types types{};
    for (const auto& name : *members) types |= bit(name);
    return types;
}

std::expected<StructureSearch::Result, std::string> find_place(const CommandSource& source, contracts::DimensionId level,
                                                               contracts::BlockPos origin, const std::string& name) {
    if (!contracts::within_border(origin) || !source.sender.allowed || name.empty())
        return std::unexpected("Point of interest query unavailable.");
    const bool tag = name.front() == '#';
    const auto types = place_types(source.packs, source.bundle.protocol, std::string_view(name).substr(tag), tag);
    StructureSearch::Result result{name};
    if (!types) return result;
    places::Search search(origin, *types);
    source.engine.find_place(level, search);
    if (const auto& at = search.place()) {
        const auto x = double(at->x) - origin.x, z = double(at->z) - origin.z;
        result.answer = StructureAnswer{tag ? name + " (minecraft:" + std::string(search.type()) + ")" : name, *at,
                                        static_cast<std::int32_t>(std::sqrt(x*x + z*z)), true};
    }
    return result;
}

} // namespace circuit::server
