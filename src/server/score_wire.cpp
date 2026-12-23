// SPDX-License-Identifier: AGPL-3.0-only
#include "score_wire.hpp"
#include "styled_literal.hpp"
#include "../view/command_feedback.hpp"
#include <circuit/protocol/nbt.hpp>
#include <circuit/protocol/packets.hpp>
#include <stdexcept>

namespace circuit::server {
namespace {
using Text = std::string_view;
using protocol::Bytes;
using protocol::Writer;

void require_name(Text name) {
    if (!Scoreboard::valid_objective(name)) throw std::invalid_argument("invalid score objective");
}

void require_holder(Text name) {
    if (!Scoreboard::valid_holder(name)) throw std::invalid_argument("invalid score holder");
}

void number_format(Writer& out, const contracts::ScoreFormat& format) {
    using Kind = contracts::ScoreFormat::Kind;
    out.boolean(format.kind != Kind::inherited);
    if (format.kind == Kind::inherited) return;
    out.varint(static_cast<std::int32_t>(format.kind) - 1);
    if (format.kind == Kind::fixed) protocol::nbt::write_network(out, styled_literal(format.value));
    if (format.kind == Kind::styled) protocol::nbt::write_network(out, literal_style(format.value));
}
} // namespace

ScoreWire::ScoreWire(std::int32_t version) {
    const auto* ids = protocol::PacketIds::for_protocol(version);
    if (!ids) throw std::invalid_argument("no packet table for scoreboard");
    const auto play = [ids](Text name) {
        return ids->id(protocol::State::play, protocol::Bound::clientbound, name);
    };
    objective_ = play("set_objective");
    display_ = play("set_display_objective");
    score_ = play("set_score");
    reset_ = play("reset_score");
    team_ = play("set_player_team");
    modern_ = version == 772;
}

Bytes ScoreWire::team(Text name, const Scoreboard::Team& value, bool update,
                      std::span<const Text> roster) const {
    require_name(name);
    if (!value.valid() || (update && !roster.empty())) throw std::invalid_argument("invalid team");
    Writer out;
    out.varint(team_).string(name).u8(update ? 2 : 0);
    protocol::nbt::write_network(out, styled_literal(value.display));
    out.u8(value.friendly_fire | (value.see_invisible << 1));
    if (modern_) out.varint(value.visibility).varint(value.collision);
    else out.string(contracts::team_visibility[value.visibility]).string(contracts::team_collision[value.collision]);
    out.varint(value.color == 16 ? 21 : value.color);
    protocol::nbt::write_network(out, styled_literal(value.prefix));
    protocol::nbt::write_network(out, styled_literal(value.suffix));
    if (!update) {
        out.varint(static_cast<std::int32_t>(roster.size()));
        for (const auto member : roster) out.string(member);
    }
    return out.take();
}

Bytes ScoreWire::remove_team(Text name) const {
    require_name(name);
    return Writer().varint(team_).string(name).u8(1).take();
}

Bytes ScoreWire::members(Text name, std::span<const Text> members, bool joining) const {
    require_name(name);
    Writer out;
    out.varint(team_).string(name).u8(joining ? 3 : 4).varint(static_cast<std::int32_t>(members.size()));
    for (const auto member : members) {
        require_holder(member);
        out.string(member);
    }
    return out.take();
}
Bytes ScoreWire::objective(const Scoreboard& board, Text name, bool update) const {
    const auto it = board.objectives().find(name);
    if (it == board.objectives().end()) throw std::invalid_argument("unknown score objective");
    Writer out;
    out.varint(objective_).string(name).u8(update ? 2 : 0);
    auto label = it->second.settings.style;
    label.text = it->second.display;
    protocol::nbt::write_network(out, styled_literal(label));
    out.varint(it->second.hearts ? 1 : 0);
    number_format(out, it->second.settings.format);
    return out.take();
}

Bytes ScoreWire::remove(Text name) const {
    require_name(name);
    return Writer().varint(objective_).string(name).u8(1).take();
}

Bytes ScoreWire::display(std::size_t slot, std::optional<Text> name) const {
    if (slot >= Scoreboard::slot_count) throw std::invalid_argument("invalid score slot");
    if (name) require_name(*name);
    return Writer().varint(display_).varint(static_cast<std::int32_t>(slot)).string(name.value_or("")).take();
}

Bytes ScoreWire::score(ScoreRef ref, std::int32_t value, const Scoreboard* board) const {
    require_name(ref.objective);
    require_holder(ref.holder);
    Writer out;
    out.varint(score_).string(ref.holder).string(ref.objective).varint(value);
    if (board) {
        const auto objective = board->objectives().find(ref.objective);
        if (objective == board->objectives().end()) throw std::invalid_argument("unknown score objective");
        const auto& rows = objective->second.settings.rows;
        if (const auto entry = rows.find(ref.holder); entry != rows.end()) {
            const auto& row = entry->second;
            const auto key = row.profile;
            out.boolean(row.display || key != contracts::PlayerKey{});
            if (row.display) protocol::nbt::write_network(out, styled_literal(*row.display));
            else if (key != contracts::PlayerKey{})
                protocol::nbt::write_network(out, view::command_feedback::display_player(
                    {key.hi, key.lo}, entry->first, modern_));
            number_format(out, row.format);
            return out.take();
        }
    }
    return out.boolean(false).boolean(false).take();
}

Bytes ScoreWire::reset(Text holder, std::optional<Text> name) const {
    require_holder(holder);
    if (name) require_name(*name);
    Writer out;
    out.varint(reset_).string(holder).boolean(name.has_value());
    if (name) out.string(*name);
    return out.take();
}
} // namespace circuit::server
