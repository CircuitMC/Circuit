// SPDX-License-Identifier: AGPL-3.0-only
#include "score_wire.hpp"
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
}

Bytes ScoreWire::objective(const Scoreboard& board, Text name, bool update) const {
    const auto it = board.objectives().find(name);
    if (it == board.objectives().end()) throw std::invalid_argument("unknown score objective");
    Writer out;
    out.varint(objective_).string(name).u8(update ? 2 : 0);
    protocol::nbt::write_network(out, protocol::nbt::text(it->second.display));
    return out.varint(it->second.hearts ? 1 : 0).boolean(false).take();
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

Bytes ScoreWire::score(ScoreRef ref, std::int32_t value) const {
    require_name(ref.objective);
    require_holder(ref.holder);
    return Writer().varint(score_).string(ref.holder).string(ref.objective).varint(value)
                   .boolean(false).boolean(false).take(); // no custom name or number format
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
