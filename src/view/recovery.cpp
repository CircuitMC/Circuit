// SPDX-License-Identifier: AGPL-3.0-only
#include "recovery.hpp"
#include "avatar.hpp"
#include "sessions.hpp"
#include <circuit/contracts/trace.hpp>
#include <expected>
#include <format>
#include <optional>
#include <stdexcept>
#include <variant>

namespace circuit::view {
using namespace contracts;
using net::ConnId;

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
