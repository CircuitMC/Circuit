// SPDX-License-Identifier: AGPL-3.0-only
#include "entities.hpp"
#include <circuit/contracts/uuid_text.hpp>
#include <algorithm>

namespace circuit::view {

void EntityView::watch_transmitters(const runtime::Engine& engine, bool active) {
    if (!active) {
        transmitters_.reset();
        return;
    }
    if (transmitters_) return;
    // A restored world may already contain transmitters before any player
    // connects. From this point the normal publication read maintains them.
    transmitters_.emplace();
    for (const auto level : contracts::level_order) {
        (void)engine.visit_loaded_entities(level, [&](const gameplay::Entity& e) {
            if (e.locator.read().transmit) update_transmitter({level, e.id}, &e);
        });
    }
}

void EntityView::refresh_transmitter(Target key, std::uint64_t admission) {
    if (!transmitters_) return;
    if (auto it = transmitters_->find(key); it != transmitters_->end()) it->second.revision = admission;
}

void EntityView::update_transmitter(Target key, const gameplay::Entity* image) {
    if (!image || !image->locator.read().transmit || image->locator.read().sending(false) == 0. ||
        !image->waypoint_source() || image->returns || image->uuid == entity::Uuid{}) {
        if (!transmitters_->empty()) transmitters_->erase(key);
        return;
    }
    static const auto hidden = gameplay::effects::id("invisibility");
    if (std::ranges::any_of(image->animal_effects(), [&](const auto& effect) { return effect.id == hidden; })) {
        transmitters_->erase(key);
        return;
    }
    auto& source = (*transmitters_)[key];
    const protocol::Uuid uuid{image->uuid.high, image->uuid.low};
    if (source.uuid != uuid) {
        source.uuid = uuid;
        source.holder = contracts::uuid_text(uuid.high, uuid.low);
        source.revision = 0;
    }
    source.position = image->position;
    source.settings = image->locator.read();
}
} // namespace circuit::view
