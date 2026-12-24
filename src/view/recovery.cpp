// SPDX-License-Identifier: AGPL-3.0-only
#include "recovery.hpp"
#include "avatar.hpp"
#include "sessions.hpp"
#include "../server/cart_data.hpp"
#include "command_feedback.hpp"
#include "data_command.hpp"
#include "throwable.hpp"
#include "village_label.hpp"
#include <circuit/contracts/trace.hpp>
#include <expected>
#include <format>
#include <optional>
#include <stdexcept>
#include <variant>

namespace circuit::view {
using namespace contracts;
using net::ConnId;
using gameplay::Entity;
using gameplay::EntityKind;

bool recovery::mismatch(const std::exception& e) noexcept {
    // A runtime_error is an exhausted resource or a failed device.
    return dynamic_cast<const std::logic_error*>(&e) || dynamic_cast<const std::bad_optional_access*>(&e) ||
           dynamic_cast<const std::bad_variant_access*>(&e) || dynamic_cast<const std::bad_expected_access<void>*>(&e);
}

void recovery::Reads::advance(const std::vector<Command>&) {
    throw EngineFailure{std::make_exception_ptr(std::logic_error("the presentation cannot advance a world"))};
}

bool Sessions::recover(const std::exception& e, std::string_view stage, std::span<const TraceRecord> events,
                       std::size_t at) {
    if (!config_.presentation_fault || !recovery::mismatch(e)) return false;
    if (bundles_) bundles_->close();
    report_fault(e.what(), stage, events, at);
    return true;
}

bool Sessions::first_fault(std::string kind) {
    constexpr std::size_t kinds = 256;
    return faults_.size() < kinds && faults_.insert(std::move(kind)).second;
}

bool Sessions::tolerate(const std::exception& e, std::string_view part, std::string_view effect) {
    if (!config_.presentation_fault || !recovery::mismatch(e)) return false;
    if (first_fault(std::format("{}/{}", part, e.what())))
        config_.presentation_fault(std::format("Presentation mismatch in {}: {}. {} Further cases of this kind are "
                                               "not reported.", part, e.what(), effect));
    return true;
}

void Sessions::report_fault(std::string_view what, std::string_view stage, std::span<const TraceRecord> events, std::size_t at) {
    const auto* record = at < events.size() ? &events[at] : nullptr;
    const auto kind = std::format("{}/{}/{}", stage, record ? static_cast<int>(record->kind) : -1, what);
    constexpr std::size_t context = 12;
    if (!first_fault(kind)) return;
    auto text = std::format("Presentation mismatch in {}: {}. The records are not shown and their viewers get the "
                            "current state. Further cases of this kind are not reported.", stage, what);
    if (record) {
        const auto same = [&](std::size_t i) {
            return events[i].key.phase == record->key.phase && events[i].key.root == record->key.root;
        };
        auto first = at, last = at + 1;
        while (first && at - first < context && same(first - 1)) --first;
        while (last < events.size() && last - at < context && same(last)) ++last;
        for (auto i = first; i < last; ++i) text += std::format("\n  {} {}", i == at ? '>' : ' ', describe(events[i]));
    }
    config_.presentation_fault(text);
}

void Sessions::stale(std::span<const TraceRecord> events) {
    for (const auto& e : events) {
        const ChunkKey column{e.dimension, chunk_of(e.pos)};
        for (auto id : view_.columns().watchers(column))
            if (clients_.contains(id)) {
                stale(id);
                clients_.at(id).stale->insert(column);
            }
        if (const auto who = online_.find({e.a, e.b}); who != online_.end()) stale(who->second);
    }
}

void Sessions::stale(ConnId id) {
    auto& mark = clients_.at(id).stale;
    if (!mark) mark.emplace();
}

// The blocks of a turn whose updates were lost.
void Sessions::stale_blocks(const runtime::Engine& engine) {
    const auto mark = [&](ChunkKey column) {
        for (auto id : view_.columns().watchers(column)) if (clients_.contains(id)) {
            stale(id);
            clients_.at(id).stale->insert(column);
        }
    };
    if (published_ == engine.time()) {
        if (prefix_) for (const auto& [_, cell] : prefix_->blocks) mark({cell.level, chunk_of(cell.pos)});
        return;
    }
    for (const auto& change : engine.changes().blocks) mark({change.level, chunk_of(change.pos)});
    for (const auto& [level, pos] : engine.changes().block_entities) mark({level, chunk_of(pos)});
}

// What the session itself waits for ends with the verdict, shown or not.
void Sessions::settle(const TraceRecord& verdict) {
    const auto action = actions_.extract(verdict.a);
    if (!action.empty() && find(action.mapped().id)) stale(action.mapped().id);
    for (auto& [id, client] : clients_) {
        if (client.pending_wear.through == verdict.a) client.pending_wear = {};
        if (client.pending_hands && client.pending_hands->through == verdict.a) {
            client.pending_hands.reset();
            client.refresh_hands = true;
        }
        if (!client.avatar) continue;
        auto& a = *client.avatar;
        crossbow_result(id, verdict.a, verdict.kind == TraceKind::command_applied);
        if (a.trident_pending == verdict.a) a.trident_pending.reset();
        if (a.spin_pending == verdict.a) a.spin_pending.reset();
        (void)a.cooldowns.resolve(verdict.a);
        a.equipment_uses.erase(verdict.a);
        a.swings.erase(verdict.a);
    }
}

// The parts of a verdict that no later state repeats.
void Sessions::acknowledge(const TraceRecord& e, const Action& a, const runtime::Engine& engine, net::Outbox& out) {
    using enum TraceKind;
    if (a.command_edit && e.kind == command_applied)
        out.send(a.id, wire_.system_chat(command_feedback::translated("advMode.setCommand.success",
            command_feedback::strings({*a.command_edit}))));
    if (a.boat_move.value && e.kind == command_rejected) {
        const auto hull = cart_image(engine, {players_.at(a.id).dimension, a.boat_move});
        if (hull && hull->kind == EntityKind::boat)
            out.send(a.id, wire_.move_vehicle(hull->position, hull->boat().yaw, hull->boat().fittings.pitch));
        else if (hull && (gameplay::equine(hull->kind) || hull->kind == EntityKind::camel))
            out.send(a.id, wire_.move_vehicle(hull->position, hull->mob().yaw, hull->mob().pitch));
    }
    if (a.cart.value && e.kind == command_applied)
        open_cart(players_.at(a.id), a.cart, engine, out);
}

const TraceRecord* Sessions::loot_receipt(std::span<const TraceRecord> events, std::size_t i) {
    const auto& e = events[i];
    const TraceRecord* receipt = nullptr;
    for (auto j = i + 1; j < events.size() && events[j].key.phase == e.key.phase &&
         events[j].key.root == e.key.root; ++j) {
        if (events[j].kind != TraceKind::loot_granted) continue;
        if (receipt || events[j].dimension != e.dimension) throw std::logic_error("inconsistent loot receipt");
        receipt = &events[j];
    }
    if ((e.kind == TraceKind::command_applied) != (receipt != nullptr))
        throw std::logic_error("missing or unexpected loot receipt");
    return receipt;
}

void Sessions::summon_failure(ConnId id, net::Outbox& out) {
    out.send(id, wire_.system_chat(command_feedback::red_line(command_feedback::translated("commands.summon.failed"))));
}

protocol::Bytes Sessions::summon_success(const Entity& born) const {
    const bool modern = bundle_.protocol == 772;
    const bool spectral = born.kind == EntityKind::arrow && born.arrow().shot &&
                          born.arrow().shot->projectile.item == gameplay::items::spectral_arrow;
    const auto type = !modern && born.kind == EntityKind::splash ? "minecraft:potion" :
                      born.kind == EntityKind::splash && born.splash().lingering ?
                      "minecraft:lingering_potion" :
                      born.kind == EntityKind::minecart ? server::cart_data::id(born.minecart().load.type()) :
                      spectral ? "minecraft:spectral_arrow" : gameplay::entity_kind_name(born.kind);
    auto with = protocol::nbt::Tag::list(protocol::nbt::TagType::compound);
    auto shown = config_.command_help && operation_commands(*config_.command_help)
        ? data_entity_name(born, tables_) : std::nullopt;
    with.push(shown ? std::move(*shown) : born.village_family() ? command_feedback::village_label(born, modern) :
        command_feedback::entity_name({born.uuid.high, born.uuid.low}, type.substr(10), modern));
    auto text = protocol::nbt::Tag::compound();
    text.set("with", std::move(with));
    text.set("translate", protocol::nbt::Tag::string("commands.summon.success"));
    return wire_.system_chat(text);
}

// A move of the player by the world. The rotation stays relative.
void Sessions::arrive(ConnId id, DimensionId level, Vec3 at, net::Outbox& out) {
    auto& p = players_.at(id);
    auto& c = clients_.at(id);
    // A cross-level respawn already carried this relocation.
    if (p.dimension != level || c.transfer_slot) return;
    if (c.teleport == INT32_MAX) throw std::overflow_error("teleport number exhausted");
    p.awaiting_position = true;
    out.send(id, wire_.player_position(++c.teleport, at, 0, 0, 504));
}

// The merchant ended the trade.
void Sessions::dismiss(ConnId id, EntityId merchant, net::Outbox& out) {
    auto& c = clients_.at(id);
    if (!c.window || c.window->merchant != merchant) return;
    out.send(id, wire_.close_screen(c.window->id));
    c.window.reset();
    c.grid_resends = 0;
    c.highlights.erase(c.highlights.lower_bound(player_slots), c.highlights.end());
}

// Messages of a dropped root that the current state does not repeat. The
// records before `shown` were presented.
void Sessions::catch_up(std::span<const TraceRecord> root, std::size_t shown, const runtime::Engine& engine, net::Outbox& out) {
    using enum TraceKind;
    const auto message = [&](std::size_t i) {
        const auto& e = root[i];
        const auto owner = [&](PlayerKey key) {
            const auto who = online_.find({key.hi, key.lo});
            return who == online_.end() ? std::nullopt : std::optional{who->second};
        };
        const bool current = config_.chunk_projection == ChunkProjection::current;
        switch (e.kind) {
        case gateway_arrival:
            if (const auto id = owner({e.a, e.b}); id && current && within_border(e.pos))
                arrive(*id, e.dimension, {e.pos.x + .5, double(e.pos.y), e.pos.z + .5}, out);
            break;
        case pearl_arrival: {
            const TraceRecord* hit = nullptr;
            for (auto j = i; j-- && !hit;) if (root[j].kind == pearl_hit) hit = &root[j];
            const Vec3 at{bits_double(e.a), bits_double(e.b), bits_double(e.c)};
            if (!hit || !current || !avatars() || !within_border(at)) break;
            if (const auto id = owner(pearl_owner(hit, e))) arrive(*id, e.dimension, at, out);
            break;
        }
        case container_opened: {
            const auto id = owner({e.a, e.b});
            if (!id || players_.at(*id).dimension != e.dimension) break;
            const auto& p = players_.at(*id);
            try {
                open_window(p, e.pos, engine, out);
            } catch (const std::exception& fault) {
                if (!tolerate(fault, "a container that was opened", "It is closed again.")) throw;
                // The rules must not count a viewer without a window.
                if (!clients_.at(*id).window)
                    admit(CloseContainer{p.key(), throw_from(p).first, throw_from(p).second, false, e.pos}, Action{*id});
            }
            break;
        }
        case player_strike: case player_hurt:
            if (const auto id = owner({e.a, e.b}); id && current && players_.at(*id).dimension == e.dimension)
                protected_hit(players_.at(*id), e.key, out);
            break;
        case merchant_closed:
            if (const auto id = owner({e.a, e.b}); id && current) dismiss(*id, {e.c}, out);
            break;
        case command_applied: case command_rejected: {
            const auto found = actions_.find(e.a);
            if (found == actions_.end() || !find(found->second.id)) break;
            const auto& a = found->second;
            acknowledge(e, a, engine, out);
            if (a.loot_reply) loot_reply(a.id, loot_receipt(root, i), engine, a.loot_at, out);
            if (a.summon != Action::Summon::none && e.kind == command_rejected) summon_failure(a.id, out);
            if (a.summon == Action::Summon::all && e.kind == command_applied && i + 1 < root.size() &&
                root[i + 1].kind == entity_spawned)
                if (const auto born = engine.appearance(e.dimension, {root[i + 1].a}))
                    out.send(a.id, summon_success(*born));
            if (e.kind == command_rejected && players_.at(a.id).dimension == e.dimension)
                for (const auto pos : a.correct) correct(engine, out, a.id, pos);
            break;
        }
        default: break;
        }
    };
    for (auto i = shown; i < root.size(); ++i) try {
        message(i);
    } catch (const std::exception& fault) {
        if (!tolerate(fault, "a message of dropped records", "It is not sent.")) throw;
    }
}

// Forget what these clients were shown and show the current state. A world
// that fails in every turn repeats this once a second only.
void Sessions::refresh_stale(net::Outbox& out) {
    constexpr std::uint64_t interval = 20;
    ++publications_;
    for (auto& [id, client] : clients_) {
        if (!client.stale || !client.initialized || (client.refreshed && publications_ - client.refreshed < interval)) continue;
        client.refreshed = publications_;
        const auto columns = *std::exchange(client.stale, {});
        auto& p = players_.at(id);
        reset_camera(p, out);
        for (const auto& [subject, number] : std::exchange(client.others, {})) {
            out.send(id, wire_.remove_entities({number}));
            if (const auto seen = followers_.find(subject); seen != followers_.end()) seen->second.erase(id);
        }
        moved_.insert(id);
        view_.refresh(id, out);
        for (const auto& key : columns) view_.resend_chunk(id, key);
        client.resync = client.experience = true;
        if (!client.health_after_slots) client.health.reset();
        if (client.window) client.window->resync = true;
    }
}

} // namespace circuit::view
