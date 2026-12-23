// SPDX-License-Identifier: AGPL-3.0-only
#include "sign_prefix.hpp"
#include <circuit/contracts/sign_event.hpp>
#include <circuit/gameplay/sign.hpp>
#include <circuit/gameplay/wool.hpp>
#include <algorithm>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
namespace {
[[noreturn]] void invalid() { throw std::logic_error("inconsistent frozen sign receipt"); }
} // namespace

void SignEdits::block(Cell cell, gameplay::BlockState previous, gameplay::BlockState current) {
    if (!gameplay::is_sign(current)) {
        changed_.erase(cell);
        return;
    }
    auto& write = changed_[cell];
    if (!gameplay::same_block(previous, current)) {
        write = {};
        write.required = true;
    }
    write.hanging = gameplay::hanging_sign(current);
}

void SignEdits::inspect(const Command& command, std::span<const TraceRecord> group) {
    using enum TraceKind;
    using sign_event::Action;
    if (group.empty()) invalid();
    if (group.front().kind == command_rejected) {
        if (group.size() != 1) invalid();
        return;
    }
    if (group.front().kind != command_applied || group.size() < 2) invalid();
    const auto* use = contracts::get_if<PlayerUse>(&command.body);
    const auto* edit = contracts::get_if<PlayerSignUpdate>(&command.body);
    const bool placement = use && use->place_sign_only;
    const auto pos = edit ? edit->pos : placement ? use->pos.relative(use->face) : use->pos;
    const auto actor = edit ? edit->player : use->player;
    if (!edit && !placement && !(use->reach & 1)) invalid();
    const auto start = placement ? group.size() - 2 : 1;
    const auto& first = group[start];
    const auto raw = static_cast<std::uint32_t>(first.a);
    const auto state = gameplay::BlockState::decode(raw);
    if (!state || !gameplay::is_sign(*state)) invalid();
    for (std::size_t i = 1; i < group.size(); ++i) {
        const auto& e = group[i];
        if (e.kind != sign_action && e.kind != sign_open && e.kind != sign_text) continue;
        if (i < start || PlayerKey{e.b, e.c} != actor || e.pos != pos ||
            static_cast<std::uint32_t>(e.a) != raw ||
            (e.kind == sign_action ? !sign_event::valid_action(e.a) : e.a >> 32 > 1)) invalid();
    }
    const Cell cell{command.dimension, pos};
    if (placement) {
        if (!changed_.contains(cell) || first.kind != sign_action || first.a != raw ||
            group.back().kind != sign_open || group.back().a != sign_event::payload(raw, 1)) invalid();
        auto& write = changed_.at(cell);
        write.editor = actor;
        write.waxed = false;
        for (auto& side : write.faces) {
            side.glowing = false;
            side.color = 15;
        }
        return;
    }
    if (!edit && (first.kind == sign_open ||
                  (first.kind == sign_action && first.a == sign_event::payload(raw, Action::denied)))) {
        if (group.size() != 2) invalid();
        if (auto it = changed_.find(cell); it != changed_.end() && first.kind == sign_open) it->second.editor = actor;
        return;
    }
    auto& write = changed_[cell];
    write.required = true;
    write.hanging = gameplay::hanging_sign(*state);
    if (edit) {
        if (group.size() != 2 || first.kind != sign_text || first.a != sign_event::payload(raw, edit->front)) invalid();
        write.faces[edit->front].update = edit;
        write.editor = PlayerKey{};
        write.waxed = false;
        return;
    }
    if (first.kind != sign_action || group.size() != (use->survival ? 4u : 3u) ||
        group[2].kind != sign_text || use->cooling) invalid();
    const auto op = static_cast<Action>(first.a >> 32);
    auto& face = write.faces[group[2].a >> 32];
    std::uint16_t item{};
    if (use->survival) {
        const auto& debit = group[3];
        item = static_cast<std::uint16_t>(debit.c >> 8);
        if (debit.kind != player_slot_changed || PlayerKey{debit.a, debit.b} != actor ||
            debit.c >> 48 != use->slot || !!item != !!(debit.c & 255)) invalid();
    }
    write.waxed = op == Action::wax;
    switch (op) {
    case Action::glow:
        if (item && item != gameplay::items::glow_ink_sac) invalid();
        face.glowing = true;
        break;
    case Action::clear:
        if (item && item != gameplay::items::ink_sac) invalid();
        face.glowing = false;
        break;
    case Action::wax:
        if (item && item != gameplay::items::honeycomb) invalid();
        write.editor = PlayerKey{};
        break;
    case Action::dye:
        face.color = gameplay::wool::dye_color(item);
        if (item && !face.color) invalid();
        break;
    default: invalid();
    }
}

void SignEdits::verify(const runtime::CommandPrefix& receipt) const {
    for (const auto& [cell, expected] : changed_) {
        const auto it = receipt.signs.find(cell);
        if (it == receipt.signs.end()) {
            if (expected.required) invalid();
            continue;
        }
        if (!it->second || !it->second->valid()) invalid();
        const auto& record = *it->second;
        if (expected.hanging != record.hanging || (expected.waxed && *expected.waxed != record.waxed) ||
            (expected.editor && *expected.editor != record.editor)) invalid();
        for (unsigned i = 0; i < 2; ++i) {
            const auto& plan = expected.faces[i];
            const auto& side = i ? record.front : record.back;
            if ((plan.color && *plan.color != side.color) || (plan.glowing && *plan.glowing != side.glowing)) invalid();
            if (plan.update)
                for (std::size_t n = 0; n < 4; ++n)
                    if (side.lines[n] != gameplay::plain_sign_line(plan.update->lines[n])) invalid();
        }
    }
    for (const auto& [cell, record] : receipt.signs)
        if (!changed_.contains(cell)) invalid();
}
} // namespace circuit::view
