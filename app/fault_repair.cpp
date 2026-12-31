// SPDX-License-Identifier: AGPL-3.0-only
#include "fault_repair.hpp"
#include <circuit/evidence/content.hpp>
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <format>
#include <span>
#include <utility>
#include <vector>

namespace circuit::app::faults {
namespace {
using namespace contracts;
using namespace gameplay;
namespace unit = runtime::unit;

template <class... F> struct Visit : F... { using F::operator()...; };

std::string_view level_name(DimensionId level) {
    switch (level) {
    case DimensionId::overworld: return "overworld";
    case DimensionId::the_nether: return "the_nether";
    case DimensionId::the_end: return "the_end";
    }
    return "an unknown level";
}

std::string place(DimensionId level, BlockPos pos) {
    return std::format("{} {} {} in {}", pos.x, pos.y, pos.z, level_name(level));
}

const LevelDump* find_level(const WorldDump& state, DimensionId id) {
    const auto it = std::ranges::find(state.levels, id, &LevelDump::dimension);
    return it == state.levels.end() ? nullptr : &*it;
}
LevelDump* find_level(WorldDump& state, DimensionId id) {
    return const_cast<LevelDump*>(find_level(std::as_const(state), id));
}

// Names of the target version.
class Names {
public:
    explicit Names(const VersionBundle& bundle) : mapping_(evidence::ContentMapping::for_game_version(bundle.schema.content_release)) {}

    [[nodiscard]] std::string block(BlockState state) const {
        return mapping_ ? mapping_->notation(state) : "an unnamed block";
    }
    [[nodiscard]] std::string stack(const ItemStack& s) const {
        auto text = std::format("{} {}", s.count, mapping_ ? mapping_->item_name(s.item) : std::format("item {}", s.item));
        if (s.damage) text += std::format(" (damage {})", s.damage);
        if (!s.components.empty()) text += " (with components)";
        return text;
    }
    // Every nonempty stack with its slot.
    [[nodiscard]] std::string contents(std::span<const ItemStack> slots) const {
        std::string text;
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (!slots[i].empty()) text += std::format("{}slot {}: {}", text.empty() ? "" : ", ", i, stack(slots[i]));
        return text.empty() ? "no stacks" : text;
    }

private:
    const evidence::ContentMapping* mapping_;
};

std::string block_at(const LevelDump* level, BlockPos pos, const Names& names) {
    if (level) {
        const auto it = std::ranges::lower_bound(level->blocks, pos, {}, [](const auto& entry) { return entry.first; });
        if (it != level->blocks.end() && it->first == pos)
            if (const auto state = BlockState::decode(it->second)) return names.block(*state);
    }
    return "a block";
}

// A persistent identity finds the entity in every level, also if it came
// back under a new number in the failed tick. A number alone must be the one
// that the state holds.
const Entity* find_entity(const WorldDump& state, const unit::Entity& who, DimensionId* where = nullptr) {
    for (const auto& level : state.levels)
        for (const auto& e : level.entities)
            if (e.kind == who.kind && (who.uuid != entity::Uuid{} ? e.uuid == who.uuid : e.id == who.id)) {
                if (where) *where = level.dimension;
                return &e;
            }
    return nullptr;
}

std::string entity_name(const unit::Entity& e, DimensionId level) {
    auto text = std::string(entity_kind_name(e.kind));
    if (e.uuid != entity::Uuid{}) text += " " + e.uuid.text();
    else text += std::format(" number {}", e.id.value);
    return text + std::format(" at {:.2f} {:.2f} {:.2f} in {}", e.position.x, e.position.y, e.position.z, level_name(level));
}
std::string entity_name(const Entity& e, DimensionId level) {
    return entity_name(unit::Entity{e.id, e.uuid, e.kind, e.position}, level);
}

std::expected<std::string, std::string> remove_entity(WorldDump& state, const unit::Entity& who, const Names& names) {
    DimensionId where{};
    const auto* found = find_entity(state, who, &where);
    if (!found) return std::unexpected("the entity is not in the last good state; it entered the world in the failed tick");
    const auto id = found->id;
    auto text = "removed the entity " + entity_name(*found, where);
    if (!found->saved_stack().empty()) text += ", stack: " + names.stack(found->saved_stack());
    if (found->is_vehicle() && found->vehicle_load()) text += ", load: " + names.contents(found->vehicle_load()->slots);
    auto& level = *find_level(state, where);
    // Only the links that name this entity by number go with it.
    for (auto& e : level.entities) {
        if (e.id == id) continue;
        if (e.jockey() == id) {
            e.mob().edit_equipped().jockey = {};
            text += "; released from its mount " + entity_name(e, where);
        }
        if (!e.is_vehicle()) continue;
        for (std::size_t i = 0; i < e.vehicle_ride().read().seats.size(); ++i) {
            if (e.vehicle_ride().read().seats[i].creature != id) continue;
            e.vehicle_ride().edit().vacate(i);
            text += "; released from its seat in " + entity_name(e, where);
            break;
        }
    }
    for (auto& p : state.players)
        if (p.avatar && p.avatar->vehicle == id && p.avatar->dimension == where) {
            p.avatar->vehicle = {};
            text += "; its rider " + entity::Uuid{p.player.hi, p.player.lo}.text() + " stands there now";
        }
    std::erase_if(level.entities, [&](const Entity& e) { return e.id == id; });
    return text;
}

std::expected<std::string, std::string> empty_block_entity(WorldDump& state, DimensionId where, BlockPos pos,
                                                           const VersionBundle& bundle, const Names& names) {
    auto* level = find_level(state, where);
    if (!level) return std::unexpected("the last good state has no such level");
    const auto it = std::ranges::find(level->block_entities, pos, [](const auto& entry) { return entry.first; });
    if (it == level->block_entities.end())
        return std::unexpected("the block entity is not in the last good state; it was made in the failed tick");
    auto& old = it->second;
    if (old.kind == BlockType::moving_piston) return std::unexpected("a moving block has no empty form");
    auto text = std::format("emptied the block entity of {} at {}, lost {}", block_at(level, pos, names), place(where, pos),
                            names.contents(old.slots));
    BlockEntity fresh{old.kind, old.order, std::vector<ItemStack>(container_size(old.kind)),
                      BlockEntity::initial_cooldown(old.kind, bundle)};
    if (fresh == old) return std::unexpected("the block entity is empty already");
    old = std::move(fresh);
    return text + ", and its other data";
}
} // namespace

std::string describe(const runtime::FaultUnit& fault, const WorldDump* state, const VersionBundle& bundle) {
    const Names names(bundle);
    const auto* level = state ? find_level(*state, fault.level) : nullptr;
    return std::visit(Visit{
        [](const std::monostate&) { return std::string("work that belongs to no single unit"); },
        [](const unit::Command& c) { return std::format("the command with admission {}", c.admission); },
        [](const unit::ScheduledFunction& f) { return std::format("the scheduled function {}{}, due at {}", f.tag ? "#" : "", f.id, f.due); },
        [](const unit::QueuedCommand& c) { return std::format("queued command {} of the tick", c.index); },
        [&](const unit::ScheduledTick& t) {
            return std::format("the scheduled {} tick of {} at {}", t.list == TickList::block ? "block" : "fluid",
                               block_at(level, t.tick.pos, names), place(fault.level, t.tick.pos));
        },
        [&](const unit::BlockEvent& e) {
            return std::format("the block event {} {} of {} at {}", e.event.event, e.event.param,
                               block_at(level, e.event.pos, names), place(fault.level, e.event.pos));
        },
        [&](const unit::RandomTicks& r) {
            return std::format("the random ticks of column {} {} in {}", r.column.x, r.column.z, level_name(fault.level));
        },
        [&](const unit::LevelStage& s) { return std::format("the chunk stage of {}, root {}", level_name(fault.level), s.root); },
        [&](const unit::Player& p) {
            return std::format("the turn of player {} in {}", entity::Uuid{p.key.hi, p.key.lo}.text(), level_name(fault.level));
        },
        [&](const unit::Entity& e) { return "the turn of " + entity_name(e, fault.level); },
        [&](const unit::BlockEntity& b) {
            return std::format("the block entity of {} at {}", block_at(level, b.pos, names), place(fault.level, b.pos));
        },
    }, fault.work);
}

bool stored(const runtime::FaultUnit& fault) noexcept {
    return std::visit(Visit{
        [](const unit::ScheduledFunction&) { return true; },
        [](const unit::ScheduledTick&) { return true; },
        [](const unit::BlockEvent&) { return true; },
        [](const unit::Entity&) { return true; },
        [](const unit::BlockEntity&) { return true; },
        [](const auto&) { return false; },
    }, fault.work);
}

std::expected<std::string, std::string> remove(WorldDump& state, const runtime::FaultUnit& fault, const VersionBundle& bundle) {
    using Result = std::expected<std::string, std::string>;
    const Names names(bundle);
    return std::visit(Visit{
        [&](const unit::Entity& e) { return remove_entity(state, e, names); },
        [&](const unit::BlockEntity& b) { return empty_block_entity(state, fault.level, b.pos, bundle, names); },
        [&](const unit::ScheduledTick& t) -> Result {
            const auto text = "removed " + describe(fault, &state, bundle);
            auto* level = find_level(state, fault.level);
            // The suborder is unique in its level. The due tick can have
            // moved while the column was away.
            if (!level || !std::erase_if(level->ticks, [&](const auto& p) {
                    return p.list == t.list && p.tick.suborder == t.tick.suborder && p.tick.pos == t.tick.pos;
                }))
                return std::unexpected("the scheduled tick is not in the last good state");
            return text;
        },
        [&](const unit::BlockEvent& e) -> Result {
            const auto text = "removed " + describe(fault, &state, bundle);
            auto* level = find_level(state, fault.level);
            if (!level || !std::erase(level->block_events, e.event))
                return std::unexpected("the block event is not in the last good state; the failed tick raised it");
            return text;
        },
        [&](const unit::ScheduledFunction& f) -> Result {
            const FunctionSchedule::Entry gone{f.due, f.tag, f.id};
            FunctionSchedule rest;
            bool found = false;
            for (const auto& entry : state.schedule.entries()) {
                if (entry == gone) found = true;
                else if (!rest.add(entry, true)) return std::unexpected("the function schedule cannot be written again");
            }
            if (!found) return std::unexpected("the scheduled function is not in the last good state");
            state.schedule = std::move(rest);
            return "removed " + describe(fault, &state, bundle);
        },
        [](const std::monostate&) -> Result { return std::unexpected("the engine was running no single unit"); },
        [](const auto&) -> Result { return std::unexpected("this kind of work is not stored in the world"); },
    }, fault.work);
}

} // namespace circuit::app::faults
