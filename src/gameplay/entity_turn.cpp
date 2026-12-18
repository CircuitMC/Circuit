// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_turn.hpp"
#include "cow_breeding.hpp"
#include <stdexcept>

namespace circuit::gameplay::detail {

void run_cow_turn(RuleContext& ctx, contracts::EntityId id, EntityTurn turn) {
    if (ctx.dimension() != contracts::DimensionId::overworld || !ctx.final_ids())
        throw std::invalid_argument("cow activity requires the primary level and final identities");
    const auto result = animal::advance_cow(ctx, id, turn.slot, turn.started);
    if (result) return;
    switch (result.error()) {
    case animal::CowError::exhausted: throw std::overflow_error("cannot reserve the calf and experience identities");
    case animal::CowError::unavailable: throw std::invalid_argument("cow movement outside the loaded terrain");
    case animal::CowError::unsupported: throw std::invalid_argument("unsupported cow encounter");
    case animal::CowError::duplicate: throw std::invalid_argument("duplicate cow identity");
    case animal::CowError::invalid: throw std::invalid_argument("invalid cow turn");
    }
    throw std::logic_error("unknown cow transition");
}

} // namespace circuit::gameplay::detail
