// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"

namespace circuit::view {

// Hurt from an ordinary command is already on the wire when the rescue
// is presented. A projectile or melee wound is delivered in ordered()
// instead. In both paths the effects precede event 35 and each rescued
// hit has its own presentation, even inside the same damage cooldown.
void Sessions::protected_hit(Player& p, contracts::OrderKey hit, net::Outbox& out) {
    auto& client = clients_.at(p.id);
    if (!client.avatar) return;
    auto& pending = client.avatar->protection;
    auto it = pending.find(hit);
    if (it == pending.end()) return;
    const auto status = [&](std::uint8_t code) {
        const auto packet = wire_.entity_event(p.number, code);
        out.send(p.id, packet);
        if (const auto seen = followers_.find(p.id); seen != followers_.end())
            for (const auto viewer : seen->second) out.send(viewer, packet);
    };
    const auto position = [&](contracts::Vec3 point) {
        if (client.teleport == INT32_MAX) throw std::overflow_error("teleport number exhausted");
        p.awaiting_position = true;
        out.send(p.id, wire_.player_position(++client.teleport, point, 0, 0, 504));
    };
    auto at = it->second.origin;
    for (const auto& step : it->second.steps) {
        if (const auto* update = std::get_if<protocol::Bytes>(&step)) out.send(p.id, *update);
        else if (const auto* cue = std::get_if<gameplay::food::PlaySound>(&step)) {
            consumption_sound(at, p.dimension, cue->sound, out);
        } else {
            const auto& jump = std::get<AvatarView::Protection::Jump>(step);
            position(jump.destination);
            if (!jump.accepted) {
                // Both packets are addressed to the player. Rejected
                // trials never move a camera or play the arrival effect.
                position(at);
                continue;
            }
            at = jump.destination;
            status(46);
            const auto sound = wire_.player_sound(server::Wire::PlayerSound::chorus_teleport, at, 1, 1,
                                                   static_cast<std::int64_t>(sound_seed_++));
            out.send(nearby(at, 16, p.dimension), out.share(sound));
        }
    }
    status(35);
    pending.erase(it);
}
} // namespace circuit::view
