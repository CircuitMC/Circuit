// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
namespace {
PlayerKey actor(const CommandBody& body, bool& used) {
    if (const auto* input = std::get_if<PlayerUseAnimal>(&body); input && input->inspect_hand) {
        used = true;
        return input->player;
    }
    if (const auto* input = std::get_if<PlayerMove>(&body)) return input->player;
    if (const auto* input = std::get_if<PlayerSneak>(&body)) return input->player;
    if (const auto* input = std::get_if<PlayerResume>(&body)) return input->player;
    throw std::logic_error("unsupported frozen command");
}
} // namespace

void Sessions::commit_prefix(std::span<const Command> admitted, const runtime::CommandPrefix& receipt) {
    if (!avatars() || config_.chunk_projection != ChunkProjection::current ||
        !ticking_.frozen || ticking_.steps ||
        !published_ || *published_ == UINT64_MAX || receipt.target != *published_ + 1 || admitted.empty() ||
        receipt.first_root != (prefix_ ? prefix_->roots : 0) || admitted.size() > UINT64_MAX - receipt.first_root ||
        (prefix_ && (prefix_->pending || receipt.events.size() > SIZE_MAX - prefix_->records)))
        throw std::logic_error("unexpected frozen command group");

    // Validate the complete receipt before changing a subscription. One
    // command may write the same slot repeatedly or produce no slot at all.
    std::map<SlotKey, std::uint64_t> touched;
    std::vector<AnimalNotice> animals;
    CoatChanges dyes;
    auto last = prefix_ ? prefix_->admission : 0;
    auto root = receipt.first_root;
    std::size_t index{}, score_index{}, bar_index{}, storage_index{};
    bool used = false;
    for (const auto& command : admitted) {
        if (command.admission <= last || command.dimension != DimensionId::overworld)
            throw std::logic_error("invalid frozen command admission");
        const auto* write = std::get_if<ScoreMutation>(&command.body);
        const auto* change = std::get_if<BossMutation>(&command.body);
        const auto* storage = std::get_if<CommandStorage>(&command.body);
        const auto owner = (write || change || storage) ? PlayerKey{} : actor(command.body, used);
        const runtime::StorageUpdate* stored{};
        if (storage) {
            if (!scores_ || !storage->valid() || storage_index == receipt.command_storage.size())
                throw std::logic_error("missing frozen storage outcome");
            stored = &receipt.command_storage[storage_index++];
            if (stored->admission != command.admission || stored->command != *storage)
                throw std::logic_error("foreign frozen storage outcome");
            used = true;
        }
        const runtime::BossUpdate* bar{};
        if (change) {
            if (!scores_ || !change->valid() || bar_index == receipt.bossbars.size())
                throw std::logic_error("missing frozen boss bar outcome");
            bar = &receipt.bossbars[bar_index++];
            if (bar->admission != command.admission || bar->command != *change)
                throw std::logic_error("foreign frozen boss bar outcome");
            used = true;
        }
        const runtime::ScoreUpdate* score{};
        if (write) {
            if (!scores_ || !write->valid() || score_index == receipt.scores.size())
                throw std::logic_error("missing frozen scoreboard outcome");
            score = &receipt.scores[score_index++];
            if (score->admission != command.admission || score->command != *write ||
                (!std::holds_alternative<ScoreMutation::Operate>(write->write) && score->source))
                throw std::logic_error("foreign frozen scoreboard outcome");
            used = true;
        }
        last = command.admission;
        bool verdict = false;
        bool may_feed = false;
        for (; index < receipt.events.size() && receipt.events[index].key.root == root; ++index) {
            const auto& event = receipt.events[index];
            if (event.key.tick != receipt.target || event.key.phase != Phase::commands || event.key.level != 0 ||
                event.dimension != command.dimension || (index && event.key <= receipt.events[index - 1].key))
                throw std::logic_error("unordered frozen command receipt");
            if (event.kind == TraceKind::command_applied || event.kind == TraceKind::command_rejected) {
                if (verdict || event.a != last) throw std::logic_error("unexpected frozen command verdict");
                verdict = true;
                may_feed = event.kind == TraceKind::command_applied;
                if (score && score->result.has_value() != may_feed)
                    throw std::logic_error("contradictory frozen scoreboard outcome");
                if (bar && bar->result.has_value() != may_feed)
                    throw std::logic_error("contradictory frozen boss bar outcome");
                if (stored && stored->result.has_value() != may_feed)
                    throw std::logic_error("contradictory frozen storage outcome");
            } else if (score || bar || stored) throw std::logic_error("foreign event for a global command root");
            if (event.kind == TraceKind::animal_love_started) {
                const auto* use = std::get_if<PlayerUseAnimal>(&command.body);
                if (!may_feed || !use || !event.a || use->target.value != event.a || event.b || event.c)
                    throw std::logic_error("invalid frozen animal feedback");
                animals.push_back({use->target});
                may_feed = false;
            }
            if (event.kind == TraceKind::sheep_dyed) {
                const auto* use = std::get_if<PlayerUseAnimal>(&command.body);
                if (!may_feed || !use || use->target.value != event.a || owner != PlayerKey{event.b, event.c} ||
                    bundle_.rules->id != portal_rules)
                    throw std::logic_error("invalid frozen dye action");
                read_dye(std::span{receipt.events}.subspan(index), dyes, prefix_ ? &prefix_->coats.colors : nullptr);
                animals.push_back({use->target, owner});
                may_feed = false;
            }
            if (event.kind == TraceKind::sheep_wool_changed &&
                (!index || receipt.events[index - 1].kind != TraceKind::sheep_dyed))
                throw std::logic_error("orphan frozen sheep color");
            if (event.kind == TraceKind::player_slot_changed && event.c >> 48 <= player_slots) {
                may_feed = false;
                if (owner != PlayerKey{event.a, event.b}) throw std::logic_error("foreign frozen slot");
                const auto slot = static_cast<std::uint8_t>(event.c >> 48);
                touched[{owner, slot}] = event.c & ((std::uint64_t{1} << 48) - 1);
            }
        }
        if (!verdict) throw std::logic_error("missing frozen command verdict");
        ++root;
    }
    if (!used || index != receipt.events.size() || touched.size() != receipt.slots.size() ||
        score_index != receipt.scores.size() || bar_index != receipt.bossbars.size() ||
        storage_index != receipt.command_storage.size())
        throw std::logic_error("incomplete frozen command receipt");
    auto it = touched.begin();
    for (const auto& slot : receipt.slots) {
        if (it->first != SlotKey{slot.player, slot.slot} || it->second != pack_stack(slot.value))
            throw std::logic_error("inconsistent frozen inventory slot");
        ++it;
    }

    if (!prefix_) prefix_.emplace();
    prefix_->target = receipt.target;
    prefix_->admission = last;
    prefix_->roots = root;
    prefix_->records += index;
    prefix_->last = receipt.events.back();
    prefix_->pending = true;
    prefix_->animals = std::move(animals);
    for (const auto& [target, color] : dyes) {
        prefix_->coats.colors[target] = color;
        prefix_->coats.changed.push_back(target);
    }
    prefix_->scores.insert(prefix_->scores.end(), receipt.scores.begin(), receipt.scores.end());
    prefix_->bossbars.insert(prefix_->bossbars.end(), receipt.bossbars.begin(), receipt.bossbars.end());
    for (const auto& update : receipt.command_storage) {
        prefix_->storage.push_back(update);
        prefix_->storage_bytes += update.command.value.bytes().size();
    }
    for (const auto& slot : receipt.slots) {
        prefix_->slots[{slot.player, slot.slot}] = slot.value;
        const auto owner = online_.find({slot.player.hi, slot.player.lo});
        if (owner != online_.end()) clients_.at(owner->second).dirty.insert(slot.slot);
    }
}

std::optional<gameplay::PlayerInventory> Sessions::inventory_at(const runtime::Engine& engine, PlayerKey key) const {
    auto inventory = engine.player(key);
    if (!prefix_ || engine.time() == prefix_->target) return inventory;
    for (auto it = prefix_->slots.lower_bound({key, 0}); it != prefix_->slots.end() && it->first.first == key; ++it) {
        if (!inventory) inventory.emplace().player = key;
        const auto slot = it->first.second;
        (slot == player_slots ? inventory->cursor : inventory->slots[slot]) = it->second;
    }
    return inventory;
}

bool Sessions::published_slot(const Client& client, std::size_t index, const TraceRecord& event) const {
    // Only the exact leading records were eligible. Later writes to the
    // same slot, even a write back to its previous value, must still run.
    if (index >= prefix_->records || event.key.phase != Phase::commands || event.key.root >= prefix_->roots)
        return false;
    const auto slot = static_cast<std::uint8_t>(event.c >> 48);
    const auto it = prefix_->slots.find({{event.a, event.b}, slot});
    const auto& visible = slot == player_slots ? client.cursor : client.items[slot];
    return it != prefix_->slots.end() && it->second == visible;
}

} // namespace circuit::view
