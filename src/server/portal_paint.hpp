// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_portal.hpp"
#include <array>
#include <map>
#include <string_view>

namespace circuit::server::jigsaw {

// Resolve and check every output state once, including the states which
// are possible only on one side of a material randomization.
class PortalPaint {
    using State = gameplay::BlockState;
    using Key = std::uint32_t;
    std::string release_;
    std::map<std::string, State, std::less<>> named_;
    std::array<std::array<State,8>,2> stairs_{};
    std::map<Key, State> wet_, black_, moss_;
    std::map<Key, std::string_view> kinds_;
    State make(std::string_view);
    void record(State);
    void outputs(State);
public:
    PortalPaint(const contracts::VersionBundle&, const Catalog&);
    void visit(const std::function<void(State)>&) const;
    State get(std::string_view) const;
    State paint(const Piece&, const PortalPattern::Cell&, contracts::BlockPos, bool wet) const;
};

} // namespace circuit::server::jigsaw
