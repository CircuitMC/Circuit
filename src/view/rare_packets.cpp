// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "data_command.hpp"
#include "../server/command_data.hpp"
#include "../server/command_target.hpp"
#include "../server/common_payload.hpp"
#include "../server/refusal.hpp"
#include <circuit/runtime/engine.hpp>
#include <algorithm>

// Packets that no game action sends: the ping of the debug screen, the
// queries behind its copy key, the difficulty of an operator, and the answers
// to questions that this server did not ask. Recorded with join/inputs.
namespace circuit::view {
namespace {
using protocol::Bound;
using protocol::State;
using protocol::Writer;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace refusal = server::refusal;

// A record as the query sends it: without what the command of the client
// repeats itself, the kind and the place.
Tag queried(const Tag& root) {
    auto out = Tag::compound();
    for (std::size_t i = 0; i < root.keys().size(); ++i) {
        const auto& key = root.keys()[i];
        if (key != "id" && key != "x" && key != "y" && key != "z") out.set(key, root.items()[i]);
    }
    return out;
}
} // namespace

net::Bytes Sessions::tag_answer(std::int32_t transaction, const Tag& record) const {
    Writer out;
    out.varint(wire_.ids().id(State::play, Bound::clientbound, "tag_query")).varint(transaction);
    protocol::nbt::write_network(out, record);
    return out.take();
}

std::optional<std::string> Sessions::rare_packet(Player& p, std::string_view name, protocol::Reader& fields, net::Outbox& out,
                                                 const runtime::Engine* engine) {
    const auto unreadable = [&] { return refusal::generic(refusal::undecodable(name)); };
    const auto finished = [&]() -> std::string {
        if (fields.remaining()) return refusal::generic(refusal::oversized("play", name, fields.remaining()));
        return {};
    };
    // Each value is read to its end before anything happens.
    if (name == "client_tick_end") return finished();
    if (name == "pong") return fields.i32() ? finished() : unreadable();
    if (name == "configuration_acknowledged") {
        auto fault = finished();
        return fault.empty() ? refusal::generic("java.lang.IllegalStateException: Client acknowledged config, but none was requested")
                             : std::move(fault);
    }
    if (name == "cookie_response") {
        if (!server::common::cookie(fields)) return unreadable();
        auto fault = finished();
        return fault.empty() ? "translate:multiplayer.disconnect.unexpected_query_response" : std::move(fault);
    }
    if (name == "resource_pack") {
        // A late answer to the pack of the configuration.
        const auto id = fields.uuid();
        const auto status = fields.varint();
        return id && status && *status >= 0 && *status <= 7 ? finished() : unreadable();
    }
    if (name == "ping_request") {
        const auto value = fields.i64();
        if (!value) return unreadable();
        auto fault = finished();
        if (fault.empty())
            out.send(p.id, Writer().varint(wire_.ids().id(State::play, Bound::clientbound, "pong_response")).i64(*value).take());
        return fault;
    }
    if (name == "change_difficulty") {
        // Values beyond the last one start again at peaceful.
        // 1.21.6 and later write it as a number of variable length.
        const auto value = wire_.ids().protocol() >= 771 ? fields.varint() : fields.u8().transform([](std::uint8_t v) { return std::int32_t{v}; });
        if (!value) return unreadable();
        auto fault = finished();
        // The lock binds the menu, not the command of the same name.
        if (fault.empty() && permission(p) >= 2 && difficulty_ && !difficulty_locked_ && !config_.host_rules.hardcore) choose_difficulty(p, static_cast<std::uint8_t>(*value & 3), out);
        return fault;
    }
    if (name == "lock_difficulty") {
        const auto locked = fields.boolean();
        if (!locked) return unreadable();
        auto fault = finished();
        if (fault.empty() && permission(p) >= 2 && difficulty_) {
            if (*locked != difficulty_locked_) {
                contracts::StoredPlacement change;
                change.return_only = true;
                change.operation = contracts::DifficultyLock{*locked};
                if (bundle_.rules->id != contracts::portal_rules || !commands_.admit(change, contracts::DimensionId::overworld)) return fault;
                difficulty_locked_ = *locked; // seen by the next packets of this batch
            }
            broadcast(difficulty_packet(), out);
        }
        return fault;
    }
    if (name == "debug_sample_subscription") {
        const auto kind = fields.varint();
        if (!kind || *kind != 0) return unreadable();
        auto fault = finished();
        // One request lasted longer than the recorded 100 seconds.
        if (fault.empty() && permission(p) >= 2) clients_.at(p.id).sampling = true;
        return fault;
    }
    if (name == "chat_ack" && !config_.verified_only) {
        // An offline session keeps no signed messages that could be confirmed.
        const auto count = fields.varint();
        if (!count) return unreadable();
        auto fault = finished();
        return !fault.empty() || *count == 0 ? std::move(fault) : "translate:multiplayer.disconnect.chat_validation_failed";
    }
    if (name == "entity_tag_query") {
        const auto transaction = fields.varint(), target = fields.varint();
        if (!transaction || !target) return unreadable();
        auto fault = finished();
        if (!fault.empty() || permission(p) < 2 || !engine) return fault;
        // The model does not hold every saved field of a living creature. Then
        // the client gets no record instead of an incomplete one.
        const auto known = view_.resolve(p.id, *target);
        const auto actor = known && known->first == p.dimension ? engine->entity(known->first, known->second) : std::nullopt;
        if (actor)
            if (const auto record = entity_data_source(*actor, {}, bundle_, tables_, wire_, palette()))
                out.send(p.id, tag_answer(*transaction, queried(*record)));
        return fault;
    }
    if (name == "block_entity_tag_query") {
        const auto transaction = fields.varint();
        const auto place = fields.position();
        if (!transaction || !place) return unreadable();
        const contracts::BlockPos at{place->x, place->y, place->z};
        auto fault = finished();
        if (!fault.empty() || permission(p) < 2 || !engine) return fault;
        Tag record;
        const auto block = engine->block(p.dimension, at);
        const auto found = engine->block_entity(p.dimension, at);
        if (block && !block->is_unloaded() && found && *found) {
            auto root = block_data_source(**found, *block, at, tables_, wire_);
            // No answer is better than one that lacks a part.
            if (!root) return fault;
            record = queried(*root);
        }
        out.send(p.id, tag_answer(*transaction, record));
        return fault;
    }
    return {};
}

void Sessions::sample_tick(std::array<std::int64_t, 4> parts, net::Outbox& out) {
    net::Frame frame;
    for (const auto& [id, client] : clients_) {
        if (!client.sampling) continue;
        const auto& player = players_.at(id);
        if (permission(player) < 2 || !current_roster(player)) continue;
        if (!frame) {
            Writer w;
            w.varint(wire_.ids().id(State::play, Bound::clientbound, "debug_sample")).varint(4);
            for (const auto part : parts) w.i64(part);
            frame = out.share(w.varint(0).take());
        }
        out.send(id, frame);
    }
}

} // namespace circuit::view
