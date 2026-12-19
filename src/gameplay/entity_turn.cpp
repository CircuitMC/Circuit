// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_turn.hpp"
#include "cow_breeding.hpp"
#include <stdexcept>

namespace circuit::gameplay::detail {

void run_breeding_turn(RuleContext& ctx, contracts::EntityId id, EntityTurn turn) {
    const auto* body = ctx.peek_entity(id);
    if (!body || !ctx.final_ids() ||
        (body->has_breeding_activity() && !breeding_host(body->kind, body->animal().activity.origin, ctx.dimension())))
        throw std::invalid_argument("breeding activity requires a supported host and final identities");
    const auto result = animal::advance_breeding(ctx, id, turn.slot, turn.started);
    if (result) return;
    switch (result.error()) {
    case animal::CowError::exhausted: throw std::overflow_error("cannot reserve linked animal or drop identities");
    case animal::CowError::unavailable: throw std::invalid_argument("animal movement outside the loaded terrain");
    case animal::CowError::unsupported: throw std::invalid_argument("unsupported breeding encounter");
    case animal::CowError::duplicate: throw std::invalid_argument("duplicate breeding identity");
    case animal::CowError::invalid: throw std::invalid_argument("invalid breeding turn");
    }
    throw std::logic_error("unknown breeding transition");
}

} // namespace circuit::gameplay::detail
