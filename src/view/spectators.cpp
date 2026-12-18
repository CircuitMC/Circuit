// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <circuit/gameplay/rules.hpp>

namespace circuit::view {
using namespace contracts;
namespace input = server::intent;
namespace {
constexpr auto level = DimensionId::overworld;
}

bool Sessions::spectator_action(Player& p, const server::Intent& intent, const runtime::Engine& engine,
                                net::Outbox& out) {
    auto& c = clients_.at(p.id);
    if (const auto* attack = std::get_if<input::Attack>(&intent)) {
        if (!p.awaiting_position)
            for (const auto& [id, number] : c.others) {
                if (number != attack->entity || players_.at(id).dimension != p.dimension ||
                    !relocate_camera(p, players_.at(id).position)) continue;
                c.camera = id;
                out.send(p.id, wire_.set_camera(number));
                send_position(p, out);
                break;
            }
    } else if (const auto* jump = std::get_if<input::TeleportToEntity>(&intent)) {
        const auto target = online_.find(jump->target);
        if (target != online_.end() && players_.at(target->second).dimension == p.dimension &&
            relocate_camera(p, players_.at(target->second).position)) {
            if (c.camera) out.send(p.id, wire_.set_camera(p.number));
            c.camera.reset();
            send_position(p, out);
        }
    } else if (const auto* dig = std::get_if<input::Dig>(&intent)) {
        if (dig->status == 0) correct(engine, out, p.id, {dig->pos.x, dig->pos.y, dig->pos.z});
        if (dig->status >= 0 && dig->status <= 2) c.acknowledgements.push_back(dig->sequence);
    } else if (const auto* use = std::get_if<input::UseOn>(&intent)) {
        const BlockPos at{use->pos.x, use->pos.y, use->pos.z};
        const bool valid = use->face >= 0 && use->face < 6;
        const auto b = engine.block(level, at);
        if (valid && !p.awaiting_position && b && view_.columns().watching(p.id, {level, chunk_of(at)}) &&
            gameplay::is_container(b->type()) && !b->is(gameplay::BlockType::chiseled_bookshelf)) {
            const auto above = engine.block(level, at.relative(Direction::up));
            if (!b->is(gameplay::BlockType::chest) || !above || !gameplay::conductor(*above)) open_window(p, at, engine, out);
        }
        correct(engine, out, p.id, at);
        if (valid) correct(engine, out, p.id, at.relative(static_cast<Direction>(use->face)));
        c.acknowledgements.push_back(use->sequence);
    } else if (const auto* use = std::get_if<input::Use>(&intent)) {
        c.acknowledgements.push_back(use->sequence);
    } else if (std::holds_alternative<input::CreativeSlot>(intent)) {
        c.resync = true;
    } else return c.camera && std::holds_alternative<input::Move>(intent);
    return true;
}

void Sessions::follow(const runtime::Engine& engine, net::Outbox& out) {
    for (auto& [id, c] : clients_) {
        if (!c.camera) continue;
        auto& p = players_.at(id);
        const auto* other = find(*c.camera);
        const auto inventory = other ? engine.player(other->key()) : std::nullopt;
        if (other && other->dimension == p.dimension && !p.sneaking &&
            inventory && inventory->avatar && !inventory->avatar->living.dead &&
            relocate_camera(p, other->position)) continue;
        c.camera.reset();
        out.send(id, wire_.set_camera(p.number));
        send_position(p, out);
    }
}

} // namespace circuit::view
