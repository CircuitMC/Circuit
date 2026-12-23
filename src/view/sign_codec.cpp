// SPDX-License-Identifier: AGPL-3.0-only
#include "wire_ids.hpp"
#include <circuit/contracts/sign_event.hpp>
#include <circuit/gameplay/sign.hpp>
#include <stdexcept>

namespace circuit::server {
Bytes Wire::open_sign_editor(WirePosition pos, bool front) const {
    protocol::Writer w;
    w.position(pos).boolean(front);
    return packet(id_->open_sign_editor, w);
}

Bytes Wire::sign_action(const contracts::TraceRecord& event, std::int64_t seed) const {
    using contracts::sign_event::Action;
    const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.a));
    const auto pos = event.pos;
    if (event.kind != contracts::TraceKind::sign_action || event.key.phase != contracts::Phase::commands ||
        !contracts::sign_event::valid_action(event.a) || (!event.b && !event.c) ||
        !state || !gameplay::is_sign(*state) || !contracts::within_border(pos) || pos.y < -4096 || pos.y > 4095)
        throw std::invalid_argument("invalid sign action");
    const bool hanging = gameplay::hanging_sign(*state);
    const bool old = protocol_ == 769;
    int holder{};
    const auto op = static_cast<Action>(event.a >> 32);
    switch (op) {
    case Action::place: holder = hanging ? (old ? 682 : 699) : (old ? 1613 : 1689); break;
    case Action::dye: holder = old ? 476 : 488; break;
    case Action::glow: holder = old ? 625 : 642; break;
    case Action::clear: holder = old ? 770 : 796; break;
    case Action::denied: holder = (old ? 1556 : 1597) - int(hanging); break;
    case Action::wax: return level_event(3003, {pos.x, pos.y, pos.z}, 0);
    }
    protocol::Writer w;
    w.varint(holder).varint(4).i32(pos.x * 8 + 4).i32(pos.y * 8 + 4).i32(pos.z * 8 + 4)
        .f32(1.f).f32(op == Action::place ? .8f : 1.f).i64(seed);
    return packet(id_->sound, w);
}
} // namespace circuit::server
