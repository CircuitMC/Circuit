// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "item_numbers.hpp"
#include "waypoint_targets.hpp"
#include "spawner.hpp"
#include "pot_data.hpp"
#include "campfire_data.hpp"
#include "trial_data.hpp"
#include "command_feedback.hpp"
#include "../server/editor_data.hpp"
#include <circuit/gameplay/editor_cell.hpp>
#include "../server/sign_data.hpp"
#include "../server/banner_io.hpp"
#include "../server/sensor_data.hpp"
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include "respawn.hpp"
#include "ignition.hpp"
#include "avatar.hpp"
#include <circuit/gameplay/rules.hpp>
#include <set>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace circuit::view {
using namespace contracts;
using net::ConnId;
namespace {
constexpr auto level = DimensionId::overworld;
protocol::WirePosition wire_pos(BlockPos p) { return {p.x, p.y, p.z}; }

std::span<const TraceRecord> event_root(std::span<const TraceRecord> events) {
    const auto& e = events.front();
    std::size_t end = 1;
    while (end < events.size()) {
        const auto& next = events[end];
        if (next.key.tick != e.key.tick || next.key.phase != e.key.phase || next.key.level != e.key.level ||
            next.key.root != e.key.root || next.kind == TraceKind::block_event_executed) break;
        ++end;
    }
    return events.first(end);
}

// A matching block type is also recorded for cancelled and obstructed
// events. Only the corresponding base transition in this root proves a
// movement. The final block can already belong to a different event.
std::optional<Direction> movement(std::span<const TraceRecord> root) {
    const auto& event = root.front();
    const bool sticky = event.a == static_cast<std::uint64_t>(gameplay::BlockType::sticky_piston);
    if (!event.c || (!sticky && event.a != static_cast<std::uint64_t>(gameplay::BlockType::piston))) return {};
    const bool pull = event.b == gameplay::piston_event::retract;
    if (!pull && event.b != gameplay::piston_event::extend) return {};
    for (const auto& write : root) {
        if (write.kind != TraceKind::block_changed || write.pos != event.pos || write.dimension != event.dimension) continue;
        const auto before = gameplay::BlockState::decode(static_cast<std::uint32_t>(write.a));
        if (!before) continue;
        const auto facing = before->facing();
        const auto base = gameplay::blocks::piston(facing, sticky);
        const auto after = pull ? gameplay::blocks::moving_piston(facing, sticky) : base.with_flag(true);
        if (write.a == base.with_flag(pull).raw() && write.b == after.raw()) return facing;
    }
    return {};
}

std::uint32_t local_cell(BlockPos p) {
    return ((p.x & 15) << 8) | ((p.z & 15) << 4) | (p.y & 15);
}

protocol::Writer section_packet(const server::Wire& wire, const server::BlockPalette& palette, ChunkPos column,
                                int y, std::span<const runtime::ChangeFeed::Block* const> changes) {
    // Signed section coordinates use 22, 22 and 20 bits in XZY order.
    const auto packed = ((std::uint64_t(column.x) & 0x3fffff) << 42) |
                        ((std::uint64_t(column.z) & 0x3fffff) << 20) | (y & 0xfffff);
    protocol::Writer packet;
    packet.varint(wire.ids().id(protocol::State::play, protocol::Bound::clientbound, "section_blocks_update"))
          .i64(std::bit_cast<std::int64_t>(packed)).varint(static_cast<std::int32_t>(changes.size()));
    for (const auto* change : changes) {
        const auto local = local_cell(change->pos);
        packet.varlong((std::int64_t{palette.wire(change->state)} << 12) | local);
    }
    return packet;
}

void order_slots(std::span<const runtime::ChangeFeed::Block*> cells) {
    using Cell = const runtime::ChangeFeed::Block*;
    std::array<Cell, 32> small{};
    std::vector<Cell> large;
    std::span<Cell> slots = small;
    Cell zero{};
    const auto insert = [&](Cell cell) {
        const auto key = local_cell(cell->pos);
        if (!key) {
            zero = cell;
            return;
        }
        const std::uint32_t product = key * 0x9e3779b9U;
        const auto mask = slots.size() - 1;
        auto pos = (product ^ (product >> 16)) & mask;
        while (slots[pos]) pos = (pos + 1) & mask;
        slots[pos] = cell;
    };
    for (std::size_t i = 0; i < cells.size(); ++i) {
        insert(cells[i]);
        if (i + 1 <= slots.size() * 3 / 4) continue;
        // Reinsert occupied positions in descending order after growth.
        const auto previous = slots;
        std::vector<Cell> next(2 * slots.size());
        slots = next;
        for (auto j = previous.size(); j-- > 0;)
            if (previous[j]) insert(previous[j]);
        large.swap(next);
    }
    auto out = cells.begin();
    if (zero) *out++ = zero;
    for (auto i = slots.size(); i-- > 0;)
        if (slots[i]) *out++ = slots[i];
}

// The observed section sets start with 32 slots. A newly activated
// rectangle fills X first, then Y, then Z, even when ignition started
// inside it. A collapse follows its support and first destruction writes.
void order_section(std::span<const runtime::ChangeFeed::Block*> cells, const ignition::Groups& groups) {
    using Cell = const runtime::ChangeFeed::Block*;
    if (std::ranges::all_of(cells, [&](Cell cell) { return groups.writes.at({cell->level, cell->pos}).opening; }))
        std::ranges::sort(cells, {}, [](Cell cell) { return std::tuple{cell->pos.z, cell->pos.y, cell->pos.x}; });
    else
        std::ranges::sort(cells, {}, [&](Cell cell) { return groups.writes.at({cell->level, cell->pos}).first; });

    order_slots(cells);
}

struct PistonWrite {
    std::optional<std::size_t> action; // absent for the later arrival
    std::uint64_t state;
};

bool moving(std::uint64_t raw) {
    const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(raw));
    return state && state->is(gameplay::BlockType::moving_piston);
}
} // namespace

const server::BlockPalette& Sessions::palette() {
    if (!palette_) palette_.emplace(tables_, mapping_);
    return *palette_;
}

void Sessions::correct(const runtime::Engine& engine, net::Outbox& out, ConnId to, BlockPos at) {
    const auto* player = find(to);
    if (!player || !gameplay::in_world(bundle_.shape(player->dimension), at)) return;
    const auto level = player->dimension;
    if (!view_.columns().watching(to, {level, chunk_of(at)})) return;
    if (prefix_ && published_ == engine.time()) {
        const auto sent = prefix_->blocks.find({level, at});
        if (sent != prefix_->blocks.end()) {
            out.send(to, wire_.block_update(wire_pos(at), palette().wire(sent->second.state)));
            return;
        }
    }
    if (const auto state = engine.block(level, at)) out.send(to, wire_.block_update(wire_pos(at), palette().wire(*state)));
}

// Reconstruct the few payload cells that can change the action byte.
// The terminal world may already have settled or overwritten the load.
void Sessions::short_pulses(const runtime::Engine& engine, std::span<PistonAction> actions) {
    struct Load {
        std::optional<Direction> facing;
        std::optional<std::size_t> vacated;
    };
    const std::span events{engine.events()};
    std::map<ignition::Position, Load> loads;
    std::size_t last{};
    for (const auto& action : actions) {
        if (action.code != gameplay::piston_event::retract) continue;
        last = action.event;
        loads.try_emplace({events[last].dimension, events[last].pos.relative(action.facing, 2)});
    }
    // A previously saved column can be loaded again before block events.
    // Check present access, but take motion from the start of the tick.
    for (auto it = loads.begin(); it != loads.end();) {
        const auto& [level, pos] = it->first;
        if (!engine.block(level, pos)) {
            it = loads.erase(it);
            continue;
        }
        const auto motion = engine.piston_motion_at_start(level, pos);
        if (motion && motion->extending && !motion->source) it->second.facing = motion->facing;
        ++it;
    }
    if (loads.empty()) return;
    std::size_t next{};
    for (auto& action : actions) {
        // Any earlier write invalidates the old payload, even if a later
        // write restores the same block state.
        while (next < action.event) {
            const auto& w = events[next++];
            if (w.kind != TraceKind::block_changed) continue;
            if (auto it = loads.find({w.dimension, w.pos}); it != loads.end()) it->second.facing.reset();
        }
        const auto& event = events[next];
        const auto level = event.dimension;
        const auto facing = action.facing;
        if (action.code == gameplay::piston_event::retract) {
            const auto it = loads.find({level, event.pos.relative(facing, 2)});
            if (it != loads.end() && it->second.facing == facing) action.code = 2;
            if (next == last) break;
            continue;
        }
        // An earlier extension can introduce a new payload. Require both
        // the destination and its displaced block in the same proved root.
        const auto root = event_root(events.subspan(next));
        const auto head = event.pos.relative(facing);
        const bool sticky = event.a == static_cast<std::uint64_t>(gameplay::BlockType::sticky_piston);
        for (const auto& w : root) {
            if (w.kind != TraceKind::block_changed || w.dimension != level) continue;
            const auto it = loads.find({level, w.pos.relative(facing)});
            if (it == loads.end()) continue;
            const auto before = gameplay::BlockState::decode(static_cast<std::uint32_t>(w.a));
            if (!before || before->is_air() || before->is(gameplay::BlockType::moving_piston)) continue;
            if (w.b == gameplay::blocks::air().raw() || w.b == gameplay::blocks::moving_piston(facing, w.pos == head && sticky).raw())
                it->second.vacated = next;
        }
        for (const auto& w : root) {
            if (w.kind != TraceKind::block_changed || w.dimension != level) continue;
            const auto it = loads.find({level, w.pos});
            if (it == loads.end()) continue;
            it->second.facing.reset();
            if (w.pos != head && it->second.vacated == next && w.b == gameplay::blocks::moving_piston(facing, false).raw())
                it->second.facing = facing;
        }
        next += root.size();
    }
}

void Sessions::publish_pastures(const runtime::Engine& engine, net::Outbox& out) {
    for (auto& [section, batch] : pastures_) {
        const auto& [column, y] = section;
        if (batch.viewers.empty()) continue;
        std::vector<const runtime::ChangeFeed::Block*> cells;
        for (const auto& cell : batch.cells) {
            // A later edit may have replaced the eaten block. The usual
            // change stream owns that newer state.
            if (engine.block(cell.level, cell.pos) == cell.state) cells.push_back(&cell);
        }
        if (cells.empty()) continue;
        if (cells.size() == 1) {
            const auto& cell = *cells.front();
            out.send(batch.viewers, out.share(wire_.block_update(wire_pos(cell.pos), palette().wire(cell.state))));
        } else {
            order_slots(cells);
            const auto packet = section_packet(wire_, palette(), column.pos, y, cells);
            out.send(batch.viewers, out.share(packet.bytes()));
        }
    }
    pastures_.clear();
}

void Sessions::blocks(const runtime::Engine& engine, net::Outbox& out, const ChunkWatchers::Changes& batch,
                      std::vector<PistonAction>& pistons, CageUpdates& cages, BucketUpdates& buckets) {
    ignition::Groups groups;
    InteractionUpdates interactions;
    predictions(engine, out, batch, interactions, groups);
    const auto data = [&](std::string_view part, auto make) { return recovery::tile_data(wire_.tolerance(), part, make); };
    const auto beacon = [&](BlockPos pos, int levels) {
        auto tag = protocol::nbt::Tag::compound();
        tag.set("Levels", protocol::nbt::Tag::int_(levels));
        return out.share(wire_.block_entity_data(wire_pos(pos), 15, tag));
    };
    for (const auto& [column, beacons] : batch.beacons) {
        const auto& delivered = batch.delivered.at(column);
        const std::vector<ConnId> ids(delivered.begin(), delivered.end());
        for (const auto& [pos, levels] : beacons) out.send(ids, beacon(pos, levels));
    }
    if (!pastures_.empty()) {
        // Rejoining or receiving a new chunk supersedes a queued delta.
        for (auto& [section, pasture] : pastures_) {
            const auto column = section.first;
            const auto fresh = batch.delivered.find(column);
            std::erase_if(pasture.viewers, [&](ConnId id) {
                return !view_.columns().watching(id, column) ||
                       (fresh != batch.delivered.end() && fresh->second.contains(id));
            });
        }
        if (published_ != engine.time() || (ticking_.frozen && !ticking_.steps)) publish_pastures(engine, out);
    }
    if (published_ == engine.time()) {
        // The tick image still predates these edits. Send a fresh write
        // to every watcher and an older write only to a new subscriber.
        if (prefix_ && (!prefix_->updates.empty() || !batch.delivered.empty())) {
            using Key = std::tuple<ChunkKey, int, bool>;
            std::map<Key, std::vector<const runtime::ChangeFeed::Block*>> sections;
            for (const auto& [key, cell] : prefix_->blocks) {
                if (!projects(cell.level)) continue;
                const ChunkKey column{cell.level, chunk_of(cell.pos)};
                const bool changed = prefix_->updates.contains(key);
                if (changed ? view_.columns().watchers(column).empty() : !batch.delivered.contains(column)) continue;
                sections[{column, cell.pos.y >> 4, changed}].push_back(&cell);
            }
            for (auto& [key, cells] : sections) {
                const auto& [column, y, changed] = key;
                const auto send = [&](const net::Frame& packet) {
                    if (changed) {
                        for (auto peer : view_.columns().watchers(column)) buckets.emplace_back(peer, packet);
                    } else {
                        for (auto peer : batch.delivered.at(column)) buckets.emplace_back(peer, packet);
                    }
                };
                if (cells.size() == 1) {
                    const auto& cell = *cells.front();
                    send(out.share(wire_.block_update(wire_pos(cell.pos), palette().wire(cell.state))));
                } else {
                    order_slots(cells);
                    send(out.share(section_packet(wire_, palette(), column.pos, y, cells).bytes()));
                }
                if (!prefix_->excavations.empty()) for (const auto* cell : cells) {
                    const auto it = prefix_->excavations.find({cell->level, cell->pos});
                    if (it != prefix_->excavations.end())
                        send(out.share(wire_.block_entity_data(wire_pos(cell->pos), 40,
                             data("a suspicious block", [&] { return excavation_data(it->second, wire_); }).value_or(protocol::nbt::Tag::compound()))));
                }
                if (!prefix_->trials.empty()) for (const auto* cell : cells) {
                    const auto it = prefix_->trials.find({cell->level, cell->pos});
                    if (it != prefix_->trials.end())
                        send(out.share(wire_.block_entity_data(wire_pos(cell->pos), it->second.spawner() ? 43 : 44,
                                                              data("a trial block", [&] { return trial_data(it->second, cell->state, wire_); }))));
                }
                if (!prefix_->editors.empty()) for (const auto* cell : cells) {
                    const auto it = prefix_->editors.find({cell->level, cell->pos});
                    if (it != prefix_->editors.end())
                        send(out.share(wire_.block_entity_data(wire_pos(cell->pos), server::editor_type(it->second),
                            data("a structure or jigsaw block", [&] { return server::editor_data(it->second, wire_.protocol()); }))));
                }
                if (!prefix_->conduits.empty()) for (const auto* cell : cells) {
                    const auto core = prefix_->conduits.find({cell->level, cell->pos});
                    if (core != prefix_->conduits.end())
                        send(out.share(wire_.block_entity_data(wire_pos(cell->pos), 26,
                                                              data("a conduit", [&] { return server::conduit_data({core->second}, wire_.protocol()); }))));
                }
                if (!prefix_->banners.empty()) for (const auto* cell : cells) {
                    const auto it = prefix_->banners.find({cell->level, cell->pos});
                    if (it == prefix_->banners.end()) continue;
                    if (auto tag = data("a banner", [&] { return server::banners::data(it->second, wire_.protocol()); }))
                        send(out.share(wire_.block_entity_data(wire_pos(cell->pos), 20, *tag)));
                }
                if (!prefix_->signs.empty()) for (const auto* cell : cells) {
                    const auto sign = prefix_->signs.find({cell->level, cell->pos});
                    if (sign != prefix_->signs.end()) {
                        const auto& record = *sign->second;
                        send(out.share(wire_.block_entity_data(wire_pos(cell->pos), record.hanging ? 8 : 7,
                                                              data("a sign", [&] { return server::sign_data(record, wire_.protocol()); }))));
                    }
                }
                if (!prefix_->campfires.empty()) for (const auto* cell : cells) {
                    auto fire = prefix_->campfires.find({cell->level, cell->pos});
                    if (fire != prefix_->campfires.end())
                        if (auto tag = data("a campfire", [&] { return campfire_data(fire->second, wire_); }))
                            send(out.share(wire_.block_entity_data(wire_pos(cell->pos), 33, *tag)));
                }
                if (!prefix_->cages.empty()) for (const auto* cell : cells) {
                    auto cage = prefix_->cages.find({cell->level, cell->pos});
                    if (cage != prefix_->cages.end())
                        send(out.share(wire_.block_entity_data(wire_pos(cell->pos), 9, data("a spawner", [&] { return spawner_data(cage->second); }))));
                }
            }
        }
        return;
    }
    // Newly introduced columns already contain the final blocks and have
    // just received any separately encoded beacon data.
    std::map<ChunkKey, std::vector<ConnId>> recipients;
    const auto old = [&](ChunkKey column) -> const std::vector<ConnId>& {
        auto [it, fresh] = recipients.try_emplace(column);
        auto& ids = it->second;
        if (!fresh) return ids;
        ids = view_.columns().watchers(column);
        if (auto sent = batch.delivered.find(column); sent != batch.delivered.end())
            std::erase_if(ids, [&](auto id) { return sent->second.contains(id); });
        return ids;
    };
    // Keep only the last writer of each affected cell. The ordered event
    // stream survives even when the initial and final blocks are identical.
    const bool spawners = bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current;
    std::set<ignition::Position> placed_pots;
    // A slot change with no accompanying block write still sends the
    // block, then the tile. Timer changes never send a tile by themselves.
    std::map<ignition::Position, bool> signs;
    std::set<ignition::Position> banners;
    std::map<ignition::Position, bool> campfires;
    std::map<ignition::Position, bool> conduits;
    std::map<ignition::Position, bool> trials, excavations, editors;
    std::map<ignition::Position, PistonWrite> writes;
    std::map<ignition::Position, std::uint64_t> bites;
    if (avatars()) {
        const std::span events{engine.events()};
        const auto remember = [&](std::size_t i) {
            const auto& e = events[i];
            auto [it, inserted] = cages.try_emplace({e.dimension, e.pos});
            if (inserted) it->second.viewers = old({e.dimension, chunk_of(e.pos)});
            it->second.event = i;
        };
        const auto begin = std::ranges::lower_bound(events, std::pair{std::uint8_t{0}, Phase::block_events}, {},
            [](const auto& e) { return std::pair{e.key.level, e.key.phase}; });
        const auto early = events.first(begin - events.begin());
        // Eggs reselect a configured cage on both versions. Only 772 can
        // also replace it by command. A countdown in the same tick can
        // restore the previous delay, so inspect even unchanged cells.
        if (spawners) {
            for (std::size_t i = 0; i < early.size(); ++i) {
                const auto& e = early[i];
                // Redstone can load a structure before the first block event.
                if (e.kind == TraceKind::editor_update && (!prefix_ || i >= prefix_->records))
                    editors[{e.dimension, e.pos}] = true;
                if (e.key.phase != Phase::commands) continue;
                if (e.kind == TraceKind::brush_update && (!prefix_ || i >= prefix_->records))
                    excavations[{e.dimension, e.pos}] = true;
                if (e.kind == TraceKind::editor_answer && (!prefix_ || i >= prefix_->records)) {
                    // The answer comes before the block and its data.
                    auto first = i;
                    while (first && events[first - 1].key.root == e.key.root && events[first - 1].key.phase == e.key.phase) --first;
                    const auto action = actions_.find(events[first].a);
                    if (action != actions_.end()) answer_editor(action->second.id, static_cast<contracts::editor::Answer>(e.a), action->second.editor_name, out);
                }
                if (e.kind == TraceKind::trial_update && (!prefix_ || i >= prefix_->records))
                    trials[{e.dimension, e.pos}] = true;
                if (e.kind == TraceKind::sign_text && (!prefix_ || i >= prefix_->records))
                    signs[{e.dimension, e.pos}] = true;
                if (e.kind == TraceKind::campfire_slot && (!prefix_ || i >= prefix_->records))
                    campfires[{e.dimension, e.pos}] = true;
                // A same-state replacement can change only the faces.
                // Slot-only edits do not send incremental tile packets.
                if (e.kind == TraceKind::block_changed && (e.b & 255) == std::to_underlying(gameplay::BlockType::other)) {
                    const auto block = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.b));
                    if (block && gameplay::is_decorated_pot(*block)) placed_pots.emplace(e.dimension, e.pos);
                }
                if (e.kind == TraceKind::spawner_reset && e.b == 2) remember(i);
                else if (!cages.empty() && e.kind == TraceKind::block_changed) cages.erase({e.dimension, e.pos});
            }
        }
        for (std::size_t i = begin - events.begin(); i < events.size();) {
            const auto& e = events[i];
            const auto level = e.dimension;
            if (e.key.level != static_cast<std::uint8_t>(level) || !projects(level)) { ++i; continue; }
            if (e.kind == TraceKind::block_event_executed && e.key.phase == Phase::block_events) {
                const auto root = event_root(events.subspan(i));
                if (const auto facing = movement(root)) {
                    const auto action = pistons.size();
                    pistons.push_back({i, *facing, static_cast<std::uint8_t>(e.b), {}});
                    const bool pull = e.b == gameplay::piston_event::retract;
                    std::set<BlockPos> affected{e.pos, e.pos.relative(*facing)};
                    for (const auto& w : root) {
                        if (spawners && w.kind == TraceKind::editor_update) editors[{w.dimension, w.pos}] = true;
                        if (w.kind != TraceKind::block_changed || w.dimension != level || !moving(w.b)) continue;
                        affected.insert(w.pos);
                        affected.insert(w.pos.relative(pull ? *facing : opposite(*facing)));
                    }
                    for (const auto& w : root) {
                        if (w.kind != TraceKind::block_changed || w.dimension != level) continue;
                        if (affected.contains(w.pos)) writes[{level, w.pos}] = {action, w.b};
                        else writes.erase({level, w.pos});
                    }
                    i += root.size();
                    continue;
                }
            }
            // A structure can load through redstone in any phase.
            if (spawners && e.kind == TraceKind::editor_update) editors[{level, e.pos}] = true;
            if (spawners && e.kind == TraceKind::trial_update && e.key.phase == Phase::block_entities)
                trials[{level, e.pos}] = true;
            if (spawners && e.kind == TraceKind::conduit_target && e.key.phase == Phase::block_entities)
                conduits[{level, e.pos}] = true;
            if (spawners && e.kind == TraceKind::campfire_slot && e.key.phase == Phase::block_entities)
                campfires[{level, e.pos}] = true;
            if (spawners && e.kind == TraceKind::spawner_reset && !e.b) remember(i);
            if (e.kind == TraceKind::block_changed) {
                if (!cages.empty()) cages.erase({level, e.pos});
                if (!bites.empty()) bites.erase({level, e.pos});
                if (i && e.key.phase == Phase::entities && bundle_.rules->id == portal_rules &&
                    config_.chunk_projection == ChunkProjection::current) {
                    // A bite destroys the original state immediately before
                    // writing this cell in the sheep's own turn. Other 2001
                    // effects (portals, platforms) have no such ownership.
                    const auto& prior = events[i - 1];
                    if (prior.kind == TraceKind::level_event && prior.a == 2001 && prior.b == e.a &&
                        prior.key.phase == e.key.phase && prior.key.root == e.key.root &&
                        prior.dimension == level && prior.pos == e.pos) {
                        const auto animal = engine.entity(level, {e.key.root});
                        if (animal && animal->kind == gameplay::EntityKind::sheep) bites[{level, e.pos}] = e.b;
                    }
                }
                if (e.key.phase == Phase::block_entities && moving(e.a) && !moving(e.b)) writes[{level, e.pos}] = {{}, e.b};
                else writes.erase({level, e.pos});
            }
            ++i;
        }
        if (!pistons.empty() && !players_.empty()) short_pulses(engine, pistons);
    }
    const auto send = [&](std::optional<std::size_t> action, const std::vector<ConnId>& ids, const protocol::Writer& packet) {
        auto frame = out.share(packet.bytes());
        if (action) pistons[*action].after.emplace_back(ids, std::move(frame));
        else out.send(ids, frame);
    };
    // One fill can exceed the per-peer frame limit even though all its
    // changes fit in a few section packets. Keep the ordered single-block
    // stream for small ticks. G12 gives each position's final state once.
    using Section = std::tuple<std::optional<std::size_t>, std::optional<std::size_t>, std::optional<std::uint64_t>, ChunkKey, std::int32_t>;
    std::map<Section, std::vector<const runtime::ChangeFeed::Block*>> sections;
    const auto& changed = engine.changes().blocks;
    std::vector<runtime::ChangeFeed::Block> corrected;
    if (prefix_ && !prefix_->blocks.empty()) {
        // An edit undone later in the same tick can have no net delta
        // even though frozen viewers have seen the intermediate state.
        std::set<ignition::Position> seen;
        for (const auto& edit : changed)
            if (prefix_->blocks.contains({edit.level, edit.pos})) seen.emplace(edit.level, edit.pos);
        for (const auto& [key, cell] : prefix_->blocks) {
            if (seen.contains(key)) continue;
            const auto final = engine.block(cell.level, cell.pos);
            if (!final || *final == cell.state) continue;
            if (corrected.empty()) corrected = changed;
            corrected.push_back({cell.level, cell.pos, *final});
        }
    }
    const auto& blocks = corrected.empty() ? changed : corrected;
    // A direct use that replaces a bucket sends the new inventory
    // to its owner before the changed cell. Only the final writer of a
    // cell can claim its delta, even if another root restores its value.
    std::map<ignition::Position, ConnId> replacements;
    std::map<ignition::Position, std::uint64_t> fish_water;
    if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current &&
        !blocks.empty() && std::ranges::any_of(actions_, [](const auto& entry) {
            return entry.second.hand && !entry.second.dropped;
        })) {
        auto events = std::span{engine.events()};
        while (!events.empty()) {
            const auto root = event_root(events);
            const auto& first = root.front();
            const Action* use{};
            const Player* owner{};
            if (first.key.phase == Phase::commands && first.kind == TraceKind::command_applied) {
                const auto action = actions_.find(first.a);
                if (action != actions_.end() && action->second.hand && !action->second.dropped) {
                    use = &action->second;
                    owner = find(use->id);
                    if (owner && (owner->dimension != first.dimension || !projects(first.dimension))) owner = nullptr;
                }
            }
            const auto release = std::ranges::find(root, TraceKind::fish_released, &TraceRecord::kind);
            const TraceRecord* fluid{};
            const TraceRecord* exchange{};
            bool replaced{};
            for (const auto& entry : root) {
                if (entry.kind == TraceKind::container_use) exchange = &entry;
                if (entry.kind == TraceKind::block_changed) {
                    const ignition::Position cell{entry.dimension, entry.pos};
                    replacements.erase(cell);
                    fish_water.erase(cell);
                    if (release != root.end() && release->dimension == entry.dimension && release->pos == entry.pos)
                        fish_water.emplace(cell, entry.b);
                    if (!owner || entry.dimension != first.dimension) continue;
                    constexpr auto source = gameplay::blocks::water_source().raw();
                    if ((exchange && exchange->pos == entry.pos) || entry.a == source || entry.b == source)
                        fluid = &entry;
                    else if (fluid && fluid->pos == entry.pos) fluid = nullptr;
                } else if (owner && entry.kind == TraceKind::player_slot_changed &&
                           entry.a == owner->key().hi && entry.b == owner->key().lo &&
                           entry.c >> 48 == *use->hand) {
                    replaced = true;
                }
            }
            if (fluid && replaced)
                replacements.emplace(ignition::Position{fluid->dimension, fluid->pos}, owner->id);
            events = events.subspan(root.size());
        }
    }
    constexpr auto section_volume = 16 * 16 * 16;
    std::optional<ChunkKey> last_column;
    bool skip_column = false;
    protocol::Writer packet;
    for (const auto& change : blocks) {
        if (!projects(change.level)) continue;
        const ignition::Position at{change.level, change.pos};
        if (prefix_) {
            const auto sent = prefix_->blocks.find(at);
            if (sent != prefix_->blocks.end() && sent->second.state == change.state) continue;
        }
        // Newly delivered chunks already contain their final state. Leave
        // deferred grazing and the grouping threshold for other chunks alone.
        if (blocks.size() >= section_volume && bites.empty()) {
            const ChunkKey column{change.level, chunk_of(change.pos)};
            if (last_column != column) {
                last_column = column;
                skip_column = old(column).empty();
            }
            if (skip_column) continue;
        }
        if (spawners && gameplay::editor_cell::kind(change.state) != gameplay::editor_cell::Kind::none) editors[at] = false;
        if (spawners && gameplay::brushable(change.state)) excavations[at] = false;
        if (spawners && gameplay::trial_cell::block(change.state)) trials[at] = false;
        if (spawners && gameplay::conduit::block(change.state)) conduits[at] = false;
        if (spawners && gameplay::is_sign(change.state)) signs[at] = false;
        if (spawners && gameplay::is_banner(change.state)) banners.insert(at);
        if (spawners && gameplay::is_campfire(change.state)) campfires[at] = false;
        if (!interactions.empty() && interactions.contains(at)) continue;
        if (!cages.empty() && cages.contains(at)) continue;
        if (!bites.empty()) {
            const auto bite = bites.find(at);
            if (bite != bites.end() && bite->second == change.state.raw()) {
                const ChunkKey key{change.level, chunk_of(change.pos)};
                auto [pending, first] = pastures_.try_emplace({key, change.pos.y >> 4});
                if (first) pending->second.viewers = old(key);
                if (!pending->second.viewers.empty()) pending->second.cells.push_back(change);
                continue;
            }
        }
        std::optional<std::size_t> action;
        const auto it = writes.find(at);
        const bool affected = it != writes.end() && it->second.state == change.state.raw();
        if (affected) {
            action = it->second.action;
            if (action && change.state.is(gameplay::BlockType::moving_piston)) continue;
        }
        std::optional<std::size_t> flame;
        if (!affected && !groups.writes.empty()) {
            const auto hit = groups.writes.find(at);
            if (hit != groups.writes.end() && hit->second.state == change.state.raw()) flame = hit->second.root;
        }
        if (blocks.size() >= section_volume || (affected && !action) || flame) {
            sections[{action, flame, {}, {change.level, chunk_of(change.pos)}, change.pos.y >> 4}].push_back(&change);
            continue;
        }
        const auto& ids = old({change.level, chunk_of(change.pos)});
        if (ids.empty()) continue;
        packet.clear();
        wire_.block_update(packet, wire_pos(change.pos), palette().wire(change.state));
        // Both the bucket user and observers see a fish appear before the water.
        const auto release = fish_water.find(at);
        if (!action && release != fish_water.end() && release->second == change.state.raw()) {
            auto frame = out.share(packet.bytes());
            for (auto id : ids) buckets.emplace_back(id, frame);
            continue;
        }
        if (!action && !replacements.empty()) {
            const auto it = replacements.find(at);
            if (it != replacements.end() && std::ranges::binary_search(ids, it->second)) {
                auto others = ids;
                std::erase(others, it->second);
                auto frame = out.share(packet.bytes());
                if (!others.empty()) out.send(others, frame);
                buckets.emplace_back(it->second, std::move(frame));
                continue;
            }
        }
        send(action, ids, packet);
    }
    // A previously open End portal can be broken and recreated in the
    // same command. Such cells are absent from the net change feed. The
    // destruction record and both writes must still belong to this root.
    std::vector<runtime::ChangeFeed::Block> recreated;
    for (const auto& [at, write] : groups.writes) {
        const auto& [level, pos] = at;
        if (!write.reopened || std::ranges::binary_search(blocks, at, {},
                [](const auto& b) { return std::pair{b.level, b.pos}; })) continue;
        const auto state = engine.block(level, pos);
        if (state && state->raw() == write.state) recreated.push_back({level, pos, *state});
    }
    for (const auto& cell : recreated) {
        const auto root = groups.writes.at({cell.level, cell.pos}).root;
        sections[{{}, root, {}, {cell.level, chunk_of(cell.pos)}, cell.pos.y >> 4}].push_back(&cell);
    }
    for (const auto& [at, update] : interactions) {
        const auto& [level, pos] = at;
        sections[{std::nullopt, {}, update.root, {level, chunk_of(pos)}, pos.y >> 4}].push_back(&update.block);
    }
    for (auto& [section, changes] : sections) {
        const auto& [action, flame, interaction, key, y] = section;
        const auto column = key.pos;
        const auto& ids = old(key);
        if (ids.empty()) continue;
        // Two or more arrivals in the same section share an update.
        if ((interaction || blocks.size() < section_volume) && changes.size() == 1) {
            const auto& change = *changes.front();
            out.send(ids, out.share(wire_.block_update(wire_pos(change.pos), palette().wire(change.state))));
            continue;
        }
        if (flame) order_section(changes, groups);
        if (interaction && changes.size() == 2) {
            if (!interactions.at({key.dimension, changes.front()->pos}).first) std::swap(changes.front(), changes.back());
            order_slots(changes);
        }
        send(action, ids, section_packet(wire_, palette(), column, y, changes));
    }
    // Persistent play updates the menu properties when the levels
    // change. The block entity packet accompanies placement and entry.
    if (avatars()) {
        // Target changes send the block followed by type 26. A change
        // in the core's ambient clock alone is invisible to clients.
        for (const auto& [cell, standalone] : excavations) {
            const auto& [level, at] = cell;
            if (!projects(level)) continue;
            const auto& ids = old({level, chunk_of(at)});
            if (ids.empty()) continue;
            const auto state = engine.block(level, at);
            const auto be = engine.block_entity(level, at);
            if (!state || !gameplay::brushable(*state) || !be || !*be || !(*be)->treasure) continue;
            if (standalone) out.send(ids, out.share(wire_.block_update(wire_pos(at), palette().wire(*state))));
            out.send(ids, out.share(wire_.block_entity_data(wire_pos(at), 40,
                data("a suspicious block", [&] { return excavation_data((*be)->treasure, wire_); }).value_or(protocol::nbt::Tag::compound()))));
        }
        for (const auto& [cell, standalone] : editors) {
            const auto& [level, at] = cell;
            if (!projects(level)) continue;
            const auto& ids = old({level, chunk_of(at)});
            if (ids.empty()) continue;
            const auto state = engine.block(level, at);
            const auto be = engine.block_entity(level, at);
            if (!state || !be || !*be || !gameplay::editor_cell::matches(*state, (*be)->editor)) continue;
            const auto& record = (*be)->editor;
            if (standalone) out.send(ids, out.share(wire_.block_update(wire_pos(at), palette().wire(*state))));
            out.send(ids, out.share(wire_.block_entity_data(wire_pos(at), server::editor_type(record),
                data("a structure or jigsaw block", [&] { return server::editor_data(record, wire_.protocol()); }))));
        }
        for (const auto& [cell, standalone] : trials) {
            const auto& [level, at] = cell;
            if (!projects(level)) continue;
            const auto& ids = old({level, chunk_of(at)});
            if (ids.empty()) continue;
            const auto state = engine.block(level, at);
            const auto be = engine.block_entity(level, at);
            if (!state || !gameplay::trial_cell::block(*state) || !be || !*be || !(*be)->trial) continue;
            if (standalone) out.send(ids, out.share(wire_.block_update(wire_pos(at), palette().wire(*state))));
            const auto& record = (*be)->trial;
            out.send(ids, out.share(wire_.block_entity_data(wire_pos(at), record.spawner() ? 43 : 44,
                                                           data("a trial block", [&] { return trial_data(record, *state, wire_); }))));
        }
        for (const auto& [cell, standalone] : conduits) {
            const auto& [level, at] = cell;
            if (!projects(level)) continue;
            const auto& ids = old({level, chunk_of(at)});
            if (ids.empty()) continue;
            const auto be = engine.block_entity(level, at);
            if (!be || !*be || !(*be)->conduit) continue;
            if (standalone) {
                const auto state = engine.block(level, at);
                if (!state || !gameplay::conduit::block(*state)) continue;
                out.send(ids, out.share(wire_.block_update(wire_pos(at), palette().wire(*state))));
            }
            out.send(ids, out.share(wire_.block_entity_data(wire_pos(at), 26,
                                                   data("a conduit", [&] { return server::conduit_data(*(*be)->conduit, wire_.protocol()); }))));
        }
        for (const auto& [level, at] : banners) {
            if (!projects(level)) continue;
            const auto& ids = old({level, chunk_of(at)});
            if (ids.empty()) continue;
            const auto be = engine.block_entity(level, at);
            if (be && *be)
                if (auto tag = data("a banner", [&] { return server::banners::data((*be)->saved, wire_.protocol()); }))
                    out.send(ids, out.share(wire_.block_entity_data(wire_pos(at), 20, *tag)));
        }
        for (const auto& [cell, standalone] : signs) {
            const auto& [level, at] = cell;
            if (!projects(level)) continue;
            const auto& ids = old({level, chunk_of(at)});
            if (ids.empty()) continue;
            const auto be = engine.block_entity(level, at);
            if (!be || !*be || !(*be)->sign) continue;
            const auto& record = *(*be)->sign;
            if (standalone) {
                const auto state = engine.block(level, at);
                if (!state || !gameplay::is_sign(*state)) continue;
                out.send(ids, out.share(wire_.block_update(wire_pos(at), palette().wire(*state))));
            }
            out.send(ids, out.share(wire_.block_entity_data(wire_pos(at), record.hanging ? 8 : 7,
                                                           data("a sign", [&] { return server::sign_data(record, wire_.protocol()); }))));
        }
        for (const auto& [cell, standalone] : campfires) {
            const auto& [level, at] = cell;
            if (!projects(level)) continue;
            const auto& ids = old({level, chunk_of(at)});
            if (ids.empty()) continue;
            const auto be = engine.block_entity(level, at);
            if (!be || !*be || !(*be)->campfire) continue;
            if (standalone) {
                const auto state = engine.block(level, at);
                if (!state || !gameplay::is_campfire(*state)) continue;
                out.send(ids, out.share(wire_.block_update(wire_pos(at), palette().wire(*state))));
            }
            if (auto tile = data("a campfire", [&] { return campfire_data((*be)->slots, wire_); }))
                out.send(ids, out.share(wire_.block_entity_data(wire_pos(at), 33, *tile)));
        }
        for (const auto& [level, at] : placed_pots) {
            if (!projects(level)) continue;
            const auto& ids = old({level, chunk_of(at)});
            if (ids.empty()) continue;
            const auto be = engine.block_entity(level, at);
            if (!be || !*be || !(*be)->pot_sherds) continue;
            if (auto tile = data("a decorated pot", [&] { return pot_data(**be, wire_); }))
                out.send(ids, out.share(wire_.block_entity_data(wire_pos(at), 41, *tile)));
        }
        if (engine.changes().block_entities.empty()) return;
        for (const auto& change : engine.changes().blocks) {
            if (!projects(change.level)) continue;
            const bool cage = spawners && gameplay::is_passive_spawner(change.state);
            const bool gateway = spawners && gameplay::gateway::block(change.state);
            if (!gateway && !cage && !change.state.is(gameplay::BlockType::beacon)) continue;
            if (cage && cages.contains({change.level, change.pos})) continue;
            const auto& ids = old({change.level, chunk_of(change.pos)});
            if (ids.empty()) continue;
            const auto entity = engine.block_entity(change.level, change.pos);
            if (!entity || !*entity) continue;
            if (gateway) {
                if (const auto& g = (*entity)->gateway)
                    out.send(ids, out.share(wire_.block_entity_data(wire_pos(change.pos), 22,
                                                                    data("a gateway", [&] { return server::gateway_data(*g, wire_.protocol()); }))));
            } else if (!cage) out.send(ids, beacon(change.pos, (*entity)->levels));
            else if (const auto& profile = (*entity)->spawner)
                out.send(ids, out.share(wire_.block_entity_data(wire_pos(change.pos), 9, data("a spawner", [&] { return spawner_data(*profile, (*entity)->plan); }))));
        }
        return;
    }
    for (const auto& [dimension, pos] : engine.changes().block_entities) {
        if (dimension != level) continue;
        const auto& ids = old({dimension, chunk_of(pos)});
        if (ids.empty()) continue;
        const auto entity = engine.block_entity(level, pos);
        if (entity && *entity && (*entity)->kind == gameplay::BlockType::beacon)
            out.send(ids, beacon(pos, (*entity)->levels));
    }
}

double Sessions::player_range(std::uint8_t radius) const {
    const double limit = config_.tracking_distance;
    if (config_.broadcast_range == 100) return limit;
    return std::min(limit * config_.broadcast_range / 100., 16. * radius);
}

void Sessions::participants(const ChunkWatchers::Changes& batch, net::Outbox& out) {
    for (const auto& [id, removed] : departed_) out.send(id, wire_.remove_entities(removed));
    departed_.clear();
    for (auto id : changed_world_) retire_waypoints(players_.at(id), true, out);
    changed_world_.clear();
    // Revisit only a changed camera's columns and the old and new
    // recipients of a moved player. No all-player pair scan.
    std::map<ConnId, std::set<ConnId>> pending;
    const auto introduce = [&](ConnId viewer, ChunkKey at) {
        if (auto it = cameras_.find(at); it != cameras_.end())
            pending[viewer].insert(it->second.begin(), it->second.end());
    };
    for (const auto& [column, ids] : batch.delivered)
        for (auto id : ids) introduce(id, column);
    const auto reconsider = [&](ConnId subject, bool moved) {
        const auto& player = players_.at(subject);
        const auto at = chunk_of(block_of(player.position));
        if (moved)
            for (auto id : view_.columns().watchers({player.dimension, at})) pending[id].insert(subject);
        const int radius = player.view_distance + 1;
        for (int x = -radius; x <= radius; ++x)
            for (int z = -radius; z <= radius; ++z) introduce(subject, {player.dimension, {at.x + x, at.z + z}});
        for (const auto& [other, _] : clients_.at(subject).others) pending[subject].insert(other);
    };
    for (auto id : resized_) if (!moved_.contains(id)) reconsider(id, false);
    resized_.clear();
    for (auto id : moved_) {
        reconsider(id, true);
        if (auto it = followers_.find(id); it != followers_.end())
            for (auto viewer : it->second) pending[viewer].insert(id);
    }
    for (auto id : batch.forgot)
        for (const auto& [subject, _] : clients_.at(id).others) pending[id].insert(subject);
    // Each body tells all its viewers the same, so it is encoded once.
    const auto steps = avatars() ? trail_updates() : std::map<ConnId, Trail::Update>{};
    for (const auto& [id, _] : steps)
        if (const auto it = followers_.find(id); it != followers_.end())
            for (auto viewer : it->second) pending[viewer].insert(id);
    const bool enabled = locator_enabled();
    std::vector<ConnId> changed;
    if (enabled) {
        for (auto id : listing_order_) {
            auto& locator = clients_.at(id).locator;
            if (!locator) continue;
            const auto& player = players_.at(id);
            locator->icon = waypoint_edit::styled(locator->settings, player.profile.name, scores_ ? &scores_->board() : nullptr);
            if (locator->previous != locator->state(player)) changed.push_back(id);
        }
    }
    decltype(moved_) deferred;
    for (const auto& [id, subjects] : pending) {
        auto& client = clients_.at(id);
        if (!client.initialized) continue;
        // The new body must receive its inventory and vitals before
        // tracking other players again.
        if (client.avatar && client.avatar->new_body) {
            deferred.insert(id);
            continue;
        }
        const auto& viewer = players_.at(id);
        const auto outside = [&](const Player& p, const Client& peer) {
            const auto dx = p.position.x - viewer.position.x, dz = p.position.z - viewer.position.z;
            const auto limit = player_range(viewer.view_distance);
            return p.dimension != viewer.dimension ||
                   (peer.avatar && peer.avatar->previous && peer.avatar->previous->awaiting_credits) ||
                   (client.avatar && client.avatar->previous && client.avatar->previous->awaiting_credits) ||
                   (peer.avatar && peer.avatar->dead_ticks == 20) ||
                   (client.avatar && client.avatar->dead_ticks == 20) ||
                   (p.profile.game_mode == 3 && viewer.profile.game_mode != 3) ||
                   dx * dx + dz * dz > limit * limit || !view_.columns().watching(id, {p.dimension, chunk_of(block_of(p.position))});
        };
        // A reused connection slot can reverse body and roster order. Send
        // only a prefix of this viewer's changes, leaving all body packets
        // in their old order. A camera change can reconcile the whole roster.
        if (client.locator && client.avatar && !client.camera) {
            for (auto subject : changed) {
                if (subject == id) {
                    if (client.locator->camera_changed(client.locator->state(viewer))) break;
                    continue;
                }
                if (!subjects.contains(subject) || !moved_.contains(subject) || !client.others.contains(subject)) break;
                const auto& peer = clients_.at(subject);
                const auto& p = players_.at(subject);
                if (peer.camera || !peer.avatar || peer.avatar->new_body || outside(p, peer) ||
                    !waypoint(viewer, *client.locator, p, out, true)) break;
            }
        }
        for (auto subject : subjects) {
            if (id == subject) continue;
            auto& p = players_.at(subject);
            auto it = client.others.find(subject);
            if (outside(p, clients_.at(subject))) {
                if (it != client.others.end()) {
                    out.send(id, wire_.remove_entities({it->second}));
                    followers_.at(subject).erase(id);
                    client.others.erase(it);
                }
                continue;
            }
            if (it == client.others.end()) {
                it = client.others.emplace(subject, avatars() ? p.number : view_.allocate(id)).first;
                followers_[subject].insert(id);
                if (client.pending_camera && client.pending_camera->subject == subject)
                    arrive_camera(viewer, p, it->second, out);
                const auto bundle = avatars() ? std::optional(protocol::Writer().varint(wire_.ids().id(
                    protocol::State::play, protocol::Bound::clientbound, "bundle_delimiter")).take()) : std::nullopt;
                if (bundle) out.send(id, *bundle);
                const auto& trail = clients_.at(subject).trail;
                const auto at = trail ? trail->base() : p.position;
                const auto yaw = trail ? trail->yaw() : p.yaw;
                out.send(id, wire_.spawn_entity(it->second, p.profile.uuid, tables_.entity_type("minecraft:player").value(),
                                                at, trail ? trail->pitch() : p.pitch, yaw, trail ? trail->head() : p.yaw, 0));
                if (bundle) avatar_observe(p, id, it->second, *bundle, out);
            } else if (!avatars() && moved_.contains(subject)) {
                out.send(id, wire_.entity_position(it->second, p.position, p.yaw, p.pitch, false));
                out.send(id, wire_.head_rotation(it->second, p.yaw));
            } else if (!avatars()) continue;
            if (avatars()) {
                if (const auto step = steps.find(subject); step != steps.end()) {
                    if (!step->second.move.empty()) out.send(id, step->second.move);
                    if (!step->second.head.empty()) out.send(id, step->second.head);
                }
                continue;
            }
            server::Wire::PlayerData data{};
            data.skin_parts = p.skin_parts;
            data.main_hand = p.main_hand;
            data.pose = p.sneaking ? 5 : 0;
            out.send(id, wire_.player_data(it->second, data));
        }
    }
    publish_waypoints(changed, enabled, out);
    moved_ = std::move(deferred);
}

// Players are told every second tick. The head follows the body a tick late.
std::map<net::ConnId, Trail::Update> Sessions::trail_updates() {
    std::map<net::ConnId, Trail::Update> result;
    for (auto& [id, client] : clients_) {
        const auto& p = players_.at(id);
        const bool grounded = client.avatar && client.avatar->previous && client.avatar->previous->on_ground;
        const float head = std::exchange(client.head, p.yaw);
        const bool riding = client.avatar && client.avatar->previous && client.avatar->previous->vehicle.value;
        const Trail::Pose pose{p.position, p.yaw, p.pitch, head, grounded, {}, riding};
        if (!client.trail) client.trail.emplace(pose);
        // Without viewers the next one starts at the present place.
        else if (const auto seen = followers_.find(id); seen == followers_.end() || seen->second.empty())
            client.trail->restart({p.position, p.yaw, p.pitch, p.yaw, grounded});
        auto update = client.trail->advance(wire_, p.number, pose, 2);
        if (!update.empty()) result.emplace(id, std::move(update));
    }
    return result;
}

server::WireStack Sessions::stack(const ItemStack& item) const {
    if (item.empty()) return {};
    if (const auto number = wire_item_number(tables_, item.item)) return {*number, item.count, item.damage, item.components};
    const auto name = mapping_.item_name(item.item);
    const std::logic_error error("an item without a number in this release");
    if (!wire_.tolerance() || !wire_.tolerance()(error, name)) throw error;
    return {}; // no client could show it
}

void Sessions::initial_inventory(const Player& p, Client& c, const gameplay::PlayerInventory& inventory,
                                 net::Outbox& out) {
    c.items = inventory.slots;
    c.cursor = inventory.cursor;
    c.dragging = inventory.drag_stage != 0;
    c.initialized = true;
    c.hidden_slots.clear();
    c.first_vitals = true;
    std::vector<server::WireStack> slots;
    slots.reserve(c.items.size());
    for (const auto& item : c.items) slots.push_back(stack(item));
    send_contents(p.id, c, 0, ++c.state, std::move(slots), stack(inventory.cursor), out);
}

void Sessions::first_vitals(const Player& p, Client& c, const gameplay::PlayerInventory& inventory,
                             const runtime::Engine&, net::Outbox& out) {
    out.send(p.id, wire_.set_experience(inventory.xp_progress, inventory.xp_level, inventory.xp_total));
    if (has_book()) c.advancements = books_.at(p.profile.uuid).done.size();
    c.first_vitals = false;
}

void Sessions::inventories(const runtime::Engine& engine, net::Outbox& out) {
    // Only the fingerprint of components fits in the ordered slot event.
    // Read authoritative inventory at most once per affected client.
    for (auto& [id, c] : clients_) try {
        if (has_book()) {
            const auto count = books_.at(players_.at(id).profile.uuid).done.size();
            // A completion refreshes experience. Taking an award back
            // only changes progress (progress/told).
            if (c.advancements < count) c.experience = true;
            c.advancements = count;
        }
        // A completed fruit waits one command verdict for its destination.
        // Publish the debit after the teleport, together with the hand.
        if (c.avatar && c.avatar->fruit) continue;
        const bool orb = std::exchange(c.collected_orb, false);
        if (!c.window && !c.resync && !c.experience && !c.health_after_slots &&
            !c.refresh_hands && c.hidden_slots.empty() && c.postponed.empty() && c.dirty.empty() && c.predictions.empty()) continue;
        const auto current = inventory_at(engine, players_.at(id).key());
        const gameplay::PlayerInventory empty{};
        const auto& inventory = current ? *current : empty;
        // Preserve the last stack visible in menu zero. Ordinary containers
        // mirror slots 9 through 44, whereas a lectern shows only its book.
        if (c.resync) c.hidden_slots.clear();
        else if (c.window && avatars()) {
            for (int slot : c.dirty)
                if (slot >= 5 && slot <= offhand_slot && (slot < 9 || slot == offhand_slot || c.window->menu == 17))
                    c.hidden_slots.try_emplace(slot, c.items[slot]);
        }
        c.items = inventory.slots;
        c.cursor = inventory.cursor;
        // Consume this display override exactly once. Neither the
        // inventory cache nor a respawn snapshot may retain it.
        const auto remainder = c.avatar ? std::exchange(c.avatar->death_remainder, {}) : std::nullopt;
        c.dragging = inventory.drag_stage != 0;
        c.refresh_hands = false;
        // The points left after mending are published before the repaired items.
        const auto experience = [&] {
            if (c.experience && (!inventory.avatar || !inventory.avatar->living.dead))
                out.send(id, wire_.set_experience(inventory.xp_progress, inventory.xp_level, inventory.xp_total));
        };
        if (orb) experience();
        // Each insertion made while closing a menu is a separate packet.
        // It uses the player's inventory numbering, independent of the
        // window number and its monotonically increasing state.
        for (auto packed : c.returned) {
            const auto slot = static_cast<int>(packed >> 48);
            const int number = slot == offhand_slot ? 40 : slot >= hotbar_first ? slot - hotbar_first :
                               slot >= 9 ? slot : 44 - slot;
            ItemStack then{static_cast<std::uint16_t>(packed >> 8), static_cast<std::uint8_t>(packed),
                           static_cast<std::uint16_t>(packed >> 24)};
            if (then.item == inventory.slots[slot].item) then.components = inventory.slots[slot].components;
            out.send(id, wire_.player_inventory(number, observed_stack(stack(then))));
            if (then.components.value_bytes() > observed_components) c.postponed.insert(slot);
        }
        c.returned.clear();
        const auto next = [&] { c.state = (c.state + 1) & 32767; return c.state; };
        if (c.resync) {
            std::vector<server::WireStack> slots;
            slots.reserve(player_slots);
            for (const auto& item : c.items) slots.push_back(stack(item));
            send_contents(id, c, 0, next(), std::move(slots), stack(inventory.cursor), out);
        }
        if (!c.window && inventory.merchant.read().open())
            open_merchant(players_.at(id), c, inventory, engine, out);
        const bool was_open = c.window.has_value();
        if (was_open) sync_window(players_.at(id), c, inventory, engine, out);
        if (!c.window && !c.resync) {
            // Large stacks held back by an earlier turn. A later value replaces them.
            auto held = std::exchange(c.postponed, {});
            // Each changed crafting input advances the result state id,
            // even if the result matches the prediction or is unchanged.
            for (std::size_t i = 0; i < c.grid_resends; ++i)
                if (!send_slot(id, c, 0, next(), 0, stack(c.items[0]), out)) c.postponed.insert(0);
            // A forced close publishes fresh pickups now. Hidden slots
            // wait for the close command to settle in the next turn.
            for (const auto& [slot, previous] : c.hidden_slots) {
                if (!was_open && previous != c.items[slot]) c.dirty.insert(slot);
                else c.dirty.erase(slot);
            }
            if (!was_open) c.hidden_slots.clear();
            c.dirty.merge(held);
            for (const auto& [slot, _] : c.predictions) c.dirty.insert(slot);
            if (c.grid_resends) c.dirty.erase(0);
            for (auto slot : c.dirty) {
                const auto& current = slot == player_slots ? inventory.cursor : c.items[slot];
                const auto correct = stack(remainder && slot == remainder->first && current.empty() ?
                                           remainder->second : current);
                // Retiring a body drops its grid and cursor after the menu
                // is gone. Keep our slot cache current but do not clear an
                // absent menu. Respawn sends the full replacement.
                if (c.avatar && c.avatar->dead_ticks == 20 && (slot < 5 || slot == player_slots) && !correct.count)
                    continue;
                const auto prediction = c.predictions.find(slot);
                if (prediction != c.predictions.end() && prediction->second == correct) continue;
                if (!send_slot(id, c, 0, slot == player_slots ? 0 : next(), slot, correct, out)) c.postponed.insert(slot);
            }
        }
        if (std::exchange(c.transfer_slot, false)) {
            out.send(id, wire_.set_held_slot(players_.at(id).held));
            if (std::exchange(c.portal_effect, false)) send_portal_effect(wire_, id, out);
        }
        if (c.avatar && c.avatar->respawn_attributes) {
            out.send(id, *c.avatar->respawn_attributes);
            c.avatar->respawn_attributes.reset();
        }
        if (c.health_after_slots) {
            const auto& [health, food, saturation] = *c.health;
            out.send(id, wire_.set_health(health, food, saturation));
            c.health_after_slots = false;
        }
        if (!c.highlights.empty()) sync_bundles(c);
        if (!orb) experience();
        c.grid_resends = 0;
        c.predictions.clear();
        c.dirty.clear();
        c.resync = c.experience = false;
    } catch (const std::exception& fault) {
        if (!recover(fault, "the inventory of a player")) throw;
        // Trying again in every turn would repeat the packets before the
        // fault. The next change or click sends the slots again.
        c.hidden_slots.clear();
        c.returned.clear();
        c.predictions.clear();
        c.dirty.clear();
        c.postponed.clear();
        c.grid_resends = 0;
        c.resync = c.experience = c.refresh_hands = c.health_after_slots = false;
        if (c.window && commands_.can_admit(1)) close_window(players_.at(id), out, true);
    }
}


void Sessions::publish_raids(const runtime::Engine& engine, net::Outbox& out) {
    using protocol::nbt::Tag;
    using protocol::nbt::TagType;
    const auto* state = engine.raids();
    const auto title = [&](unsigned label) {
        auto name = Tag::compound();
        name.set("translate", Tag::string(label == 3 ? "event.minecraft.raid.victory.full" :
                                         label == 4 ? "event.minecraft.raid.defeat.full" : "event.minecraft.raid"));
        if (label == 1 || label == 2) {
            auto tail = Tag::list(TagType::compound);
            auto separator = Tag::compound();
            separator.set("", Tag::string(" - "));
            tail.push(std::move(separator));
            auto count = Tag::compound();
            count.set("translate", Tag::string("event.minecraft.raid.raiders_remaining"));
            if (bundle_.protocol == 769) count.set("with", Tag::int_array({int(label)}));
            else count.set("with", Tag::list(TagType::int_)).push(Tag::int_(int(label)));
            tail.push(std::move(count));
            name.set("extra", std::move(tail));
        }
        return name;
    };
    for (auto& [id, client] : clients_) {
        const auto& player = players_.at(id);
        const auto& avatar = client.avatar;
        const auto end = player.dimension == DimensionId::the_end;
        const gameplay::Raid* closest{};
        auto best = 96.*96.;
        if (state && player.dimension != DimensionId::the_nether && avatar && avatar->previous &&
            !avatar->previous->living.dead && !avatar->previous->awaiting_credits && !client.awaiting_resume) {
            const auto p = block_of(player.position);
            for (const auto& r : state->levels[end].events) {
                if (!r.active || r.status == gameplay::RaidStatus::stopped) continue;
                const auto dx = double(r.center.x)-p.x, dy = double(r.center.y)-p.y, dz = double(r.center.z)-p.z;
                const auto d = dx*dx + dy*dy + dz*dz;
                if (d < best) { best = d; closest = &r; }
            }
        }
        const protocol::Uuid key{0x6372637472614964ULL,
            0x8000000000000000ULL | (std::uint64_t(end) << 32) | (closest ? std::uint32_t(closest->id) : 0)};
        if (client.raid_bar && (!closest || key != *client.raid_bar)) {
            out.send(id, wire_.boss_remove(*client.raid_bar));
            client.raid_bar.reset();
        }
        if (!closest) continue;
        const auto& r = *closest;
        float live{};
        for (const auto& m : r.members) live += m.health;
        const unsigned label = r.status == gameplay::RaidStatus::victory ? 3 :
                               r.status == gameplay::RaidStatus::loss ? 4 :
                               r.members.size() <= 2 ? static_cast<unsigned>(r.members.size()) : 0;
        const auto progress = r.cooldown ? (300 - r.cooldown) / 300.f :
                              r.total > 0.f ? std::clamp(live / r.total, 0.f, 1.f) : 0.f;
        if (!client.raid_bar) {
            out.send(id, wire_.boss_add(key, title(label), progress, server::Wire::BossColor::red,
                                        server::Wire::BossOverlay::notched_10, {}));
            client.raid_bar = key;
        } else {
            if (client.raid_label != label) out.send(id, wire_.boss_name(key, title(label)));
            if (client.raid_progress != progress) out.send(id, wire_.boss_progress(key, progress));
        }
        client.raid_label = label;
        client.raid_progress = progress;
    }
}

void Sessions::publish_dragon(const runtime::Engine& engine, net::Outbox& out) {
    const auto status = engine.dragon_bar();
    for (auto& [id, client] : clients_) {
        const auto& player = players_.at(id);
        const auto& avatar = client.avatar;
        bool visible = status && player.dimension == DimensionId::the_end && avatar && avatar->previous &&
                       !avatar->previous->living.dead && !avatar->previous->awaiting_credits && !client.awaiting_resume;
        if (visible && (!client.dragon_bar || status->sample_audience)) {
            const auto [x, y, z] = player.position;
            visible = avatar->previous->game_mode != 3 && x*x + (y-128)*(y-128) + z*z <= 192*192;
        }
        // The bar and the tracked entity have distinct identities. Its
        // lifetime is the audience's, independent of view-distance culling.
        const protocol::Uuid key = status ? protocol::Uuid{status->identity.high ^ 0x5fb7d1a200000000ULL,
                                                            status->identity.low ^ 0x00006d7b7ec933d4ULL}
                                          : protocol::Uuid{};
        if (client.dragon_bar && (!visible || *client.dragon_bar != key)) {
            out.send(id, wire_.boss_remove(*client.dragon_bar));
            client.dragon_bar.reset();
        }
        if (!visible) continue;
        if (!client.dragon_bar) {
            auto name = protocol::nbt::Tag::compound();
            name.set("translate", protocol::nbt::Tag::string("entity.minecraft.ender_dragon"));
            out.send(id, wire_.boss_add(key, name, status->progress, server::Wire::BossColor::pink,
                                        server::Wire::BossOverlay::progress, {false, true, true}));
            client.dragon_bar = key;
        } else if (client.dragon_progress != status->progress) {
            out.send(id, wire_.boss_progress(key, status->progress));
        }
        client.dragon_progress = status->progress;
    }
}

void Sessions::answer_editor(net::ConnId id, contracts::editor::Answer answer, const std::string& name, net::Outbox& out) {
    using contracts::editor::Answer;
    std::string_view key;
    switch (answer) {
    case Answer::none: return;
    case Answer::invalid_name: key = "invalid_structure_name"; break;
    case Answer::save_success: key = "save_success"; break;
    case Answer::save_failure: key = "save_failure"; break;
    case Answer::load_success: key = "load_success"; break;
    case Answer::load_prepare: key = "load_prepare"; break;
    case Answer::load_missing: key = "load_not_found"; break;
    case Answer::scan_success: key = "size_success"; break;
    case Answer::scan_failure: key = "size_failure"; break;
    }
    if (!players_.contains(id)) return;
    out.send(id, wire_.system_chat(command_feedback::translated("structure_block." + std::string(key),
        answer == Answer::scan_failure ? protocol::nbt::Tag{} : command_feedback::strings({name}))));
}

void Sessions::publish_messages(const runtime::BlockEffects& commands, net::Outbox& out) {
    for (const auto& message : commands.messages) {
        const auto deliver = [&](net::ConnId id) {
            if (!message.minimal.empty() && players_.at(id).chat_visibility != 0) return;
            const auto& payload = message.minimal.empty() || view_.columns().standard_registry(id)
                ? message.packet : message.minimal;
            out.send(id, payload);
        };
        if (message.broadcast) {
            for (const auto& [id, p] : players_)
                if ((!message.operators || permission(p) >= 1) && p.key() != message.except) deliver(id);
        } else {
            for (const auto key : message.audience)
                if (const auto peer = online_.find({key.hi, key.lo}); peer != online_.end()) deliver(peer->second);
        }
    }
}

void Sessions::prefix_shown() {
    prefix_->pending = false;
    prefix_->notices.clear();
    prefix_->verdicts.clear();
    prefix_->snapshot.changed.clear();
    prefix_->updates.clear();
}

// What the clients of a group wait for, when its notices did not end it.
void Sessions::settle_prefix() {
    for (const auto& verdict : prefix_->verdicts) settle(verdict);
}

void Sessions::publish(const runtime::Engine& engine, net::Outbox& out, const Observe& observe) {
    if (!config_.presentation_fault) return present(engine, out, observe);
    recovery::Bundles bundles(out, protocol::Writer().varint(wire_.ids().id(
        protocol::State::play, protocol::Bound::clientbound, "bundle_delimiter")).take());
    bundles_ = &bundles;
    const auto done = std::unique_ptr<recovery::Bundles*, void (*)(recovery::Bundles**)>(
        &bundles_, [](recovery::Bundles** current) { *current = nullptr; });
    const bool standing = published_ == engine.time();
    try {
        present(recovery::Reads(engine), bundles, observe);
    } catch (const recovery::EngineFailure& failure) {
        std::rethrow_exception(failure.cause);
    } catch (const std::exception& fault) {
        // The world stands still. The next publication shows the state after
        // the group of commands that failed here, if there was one.
        if (!standing || !recover(fault, "a frozen publication")) throw;
        for (const auto& [id, _] : clients_) stale(id);
        if (prefix_) {
            // The changes of this group may have been taken but not sent.
            stale_blocks(engine);
            settle_prefix();
            prefix_shown();
        }
        end_turn();
    }
}

void Sessions::present(const runtime::Engine& engine, net::Outbox& out, const Observe& observe) {
    const bool advanced = published_ != engine.time();
    const bool paused = ticking_.frozen && (!ticking_.steps || (advanced && ticking_.steps == 1));
    if (advanced && prefix_) {
        if (prefix_->pending || engine.time() != prefix_->target || engine.events().size() < prefix_->records ||
            engine.events()[prefix_->records - 1] != prefix_->last) {
            const std::logic_error error("incomplete frozen command publication");
            if (!recover(error, "the end of a freeze", engine.events(), 0)) throw error;
            // The turn begins with the records of the freeze, shown or not.
            for (const auto& [id, _] : clients_) stale(id);
            stale_blocks(engine);
            prefix_->records = std::min(prefix_->records, engine.events().size());
            if (!prefix_->records) prefix_.reset();
        }
    }
    if (scores_) publish_hud(engine, out, advanced);
    if (advanced && bundle_.rules && bundle_.rules->id == portal_rules)
        if (const auto home = engine.globals().world_spawn) publish_world_spawn(*home, out);
    if (advanced) {
        const auto& commands = engine.block_effects();
        if (const auto& marks = commands.forced) {
            next_ticket_ = std::max(next_ticket_, marks->next);
            forced_ = marks->columns;
            for (std::size_t i = 0; i < marks->save.size(); ++i)
                if (marks->save[i]) save_forced_chunks_[i] = *marks->save[i];
        }
        for (const auto& rule : commands.rules) {
            gameplay::set_game_rule(bundle_, game_rules_, rule);
            announce_rule(rule, out);
        }
        if (!commands.rules.empty() && config_.use_spawn_radius)
            spawn_radius_ = gameplay::game_rule_value(bundle_, game_rules_, "spawnRadius");
        if (commands.difficulty && difficulty_ != commands.difficulty) {
            difficulty_ = commands.difficulty;
            broadcast(difficulty_packet(), out);
        }
        // The clients have the packets already. The time that passed since then still counts.
        if (commands.border) {
            border_ = *commands.border;
            if (border_due_) border_.advance(border_due_);
        }
        for (const auto& mode : commands.modes) {
            const auto peer = online_.find({mode.player.hi, mode.player.lo});
            if (peer == online_.end()) continue;
            auto& p = players_.at(peer->second);
            if (p.profile.game_mode != mode.mode) publish_mode(p, mode.mode, out);
        }
        publish_messages(commands, out);
    }
    if (advanced) {
        payload_ = 0;
        admitted_spawn_.reset();
        offers_.clear();
        // Keep this watermark across frozen publishes. A prefix can move
        // out of the queue without becoming visible in the read engine.
        settled_admission_ = commands_.next_admission();
        weather(engine, out);
        dig_stages(engine, out);
        read_wounds(engine);
        if (avatars()) {
            update_avatars(engine, out);
            carry_riders(engine, out);
        } else {
            for (auto& [id, c] : clients_) {
                if (!c.first_vitals) continue;
                const auto& p = players_.at(id);
                if (has_book()) book_tick(p, c, out, engine);
                out.send(id, wire_.set_health(20, 20, 5));
                first_vitals(p, c, engine.player(p.key()).value_or(gameplay::PlayerInventory{}), engine, out);
            }
        }
    }
    if (!advanced && paused && prefix_ && prefix_->pending) {
        std::vector<ConnId> lost;
        for (const auto& [key, pose] : prefix_->riders) {
            const auto peer = online_.find({key.hi, key.lo});
            if (peer == online_.end() || pose.living.dead || pose.awaiting_credits) continue;
            auto& player = players_.at(peer->second);
            if (player.dimension != pose.dimension) continue;
            auto& previous = AvatarView::of(clients_.at(player.id).avatar).previous;
            const bool switched = previous ? previous->vehicle != pose.vehicle : pose.vehicle.value != 0;
            if (!switched && !pose.vehicle.value) continue;
            if (!rider_camera(player, pose, switched, out, engine)) {
                lost.push_back(player.id); // as in a running world
                continue;
            }
            // Do not consume unrelated avatar deltas before their notices.
            if (previous) {
                previous->vehicle = pose.vehicle;
                previous->position = pose.position;
                previous->yaw = pose.yaw;
                previous->pitch = pose.pitch;
            } else previous = pose;
        }
        expel(lost, out);
    }
    if (advanced || paused) {
        for (auto& [id, client] : clients_) {
            auto& a = client.avatar;
            if (a && a->use && a->use->crossbow) crossbow_turn(players_.at(id), *a, out);
        }
    }
    PickupRemovals after_slots;
    std::vector<EntityView::ShotUpdate> volley;
    std::vector<PistonAction> pistons;
    CageUpdates cages;
    BucketUpdates buckets;
    std::vector<EntityView::BirthUpdate> released;
    const EntityView::Shooter shooter = [&](ConnId viewer, PlayerKey key) -> std::optional<std::int32_t> {
        const auto source = online_.find({key.hi, key.lo});
        if (source == online_.end()) return {};
        if (source->second == viewer) return players_.at(viewer).number;
        const auto& visible = clients_.at(viewer).others;
        if (const auto it = visible.find(source->second); it != visible.end()) return it->second;
        return {};
    };
    const auto glide_feedback = [&](ConnId id, AvatarView& a) {
        if (a.glide_replies.empty()) return;
        const auto send = [&](const server::Wire::PlayerData& data) {
            const auto packet = wire_.player_data(players_.at(id).number, data);
            out.send(id, packet);
            if (const auto seen = followers_.find(id); seen != followers_.end())
                for (auto viewer : seen->second) out.send(viewer, packet);
        };
        for (const auto& reply : a.glide_replies) {
            server::Wire::PlayerData flags;
            flags.flags = static_cast<std::uint8_t>((a.data.flags.value_or(0) & ~0x80) | (reply.active ? 0x80 : 0));
            send(flags);
            if (reply.pose) {
                server::Wire::PlayerData pose;
                pose.pose = a.data.pose;
                send(pose);
            }
        }
        a.glide_replies.clear();
    };
    dusted_.clear();
    view_.publish(engine, out, [&](const auto& batch) {
        try {
            // An editor opens, and a sign sounds, while the use runs. The tile
            // follows with the block changes at the end of the tick.
            if (advanced && bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                const auto& events = engine.events();
                for (std::size_t i = prefix_ ? prefix_->records : 0;
                     i < events.size() && events[i].key.phase == Phase::commands; ++i)
                    if (events[i].kind == TraceKind::sign_open || events[i].kind == TraceKind::sign_action)
                        play_sign(events[i], out);
            }
            blocks(engine, out, batch, pistons, cages, buckets);
            participants(batch, out);
        } catch (const std::exception& fault) {
            if (!recover(fault, "the blocks of a turn")) throw;
            stale_blocks(engine);
        }
    }, [&] {
        if (!advanced) {
            if (prefix_ && prefix_->pending) {
                std::size_t staged{};
                std::vector<EntityView::BirthUpdate> items;
                bool lost = false;
                for (const auto& notice : prefix_->notices) try {
                    if (const auto* animal = std::get_if<AnimalNotice>(&notice)) {
                        if (animal->dyer) dye_sound({level, animal->target}, *animal->dyer, out, staged);
                        else view_.love_started({level, animal->target}, out, staged);
                    } else if (const auto* ignite = std::get_if<IgniteNotice>(&notice)) {
                        creeper_ignition(*ignite, out, staged);
                    } else if (const auto* fish = std::get_if<FishNotice>(&notice)) {
                        frozen_fish(*fish, out, items, released);
                    } else if (const auto* rod = std::get_if<RodNotice>(&notice)) {
                        frozen_rod(*rod, shooter, out, items, staged);
                    } else if (const auto* shot = std::get_if<CrossbowNotice>(&notice)) {
                        frozen_crossbow(*shot, shooter, out, volley);
                    } else if (const auto* spear = std::get_if<TridentNotice>(&notice)) {
                        frozen_trident(*spear, shooter, out);
                    } else if (const auto* glide = std::get_if<GlideNotice>(&notice)) {
                        const auto actor = online_.find({glide->actor.hi, glide->actor.lo});
                        if (actor != online_.end() && players_.at(actor->second).dimension == glide->dimension) {
                            auto& avatar = clients_.at(actor->second).avatar;
                            if (avatar) avatar->glide_replies.push_back({glide->active});
                        }
                    } else if (const auto* turn = std::get_if<FrozenAvatarNotice>(&notice)) {
                        frozen_avatar(*turn, engine, shooter, out);
                        const auto owner = online_.find({turn->player.hi, turn->player.lo});
                        if (owner != online_.end()) {
                            auto& avatar = clients_.at(owner->second).avatar;
                            if (avatar) glide_feedback(owner->second, *avatar);
                        }
                    } else if (const auto* cart = std::get_if<MenuNotice>(&notice)) {
                        frozen_menu(*cart, engine, out, items, staged);
                    } else if (const auto* interaction = std::get_if<BlockUseNotice>(&notice)) {
                        frozen_block_use(*interaction, engine, out, items);
                    } else if (const auto* hand = std::get_if<RocketNotice>(&notice)) {
                        const auto action = actions_.extract(hand->admission);
                        std::vector<EntityView::BirthUpdate> boosts;
                        if (hand->target) {
                            const auto& entity = prefix_->snapshot.spawned.at(*hand->target);
                            view_.announce(hand->target->first, entity, out, true,
                                           entity.rocket().attached ? &boosts : &items, nullptr, shooter);
                        }
                        if (!action.empty() && find(action.mapped().id)) {
                            const auto owner = action.mapped().id;
                            auto& client = clients_.at(owner);
                            if (!hand->target) client.resync = true;
                            if (client.pending_hands && client.pending_hands->through == hand->admission) {
                                client.pending_hands.reset();
                                client.refresh_hands = true;
                            }
                            if (client.avatar) {
                                auto timer = client.avatar->cooldowns.resolve(hand->admission);
                                if (hand->target && timer) client.avatar->cooldowns.start(owner, std::move(*timer), wire_, out);
                            }
                            // A boost reports the full menu between the birth and
                            // the repeated rocket metadata. If another operation
                            // changed that image, let normal slot sync resolve it.
                            if (hand->target && hand->boost_debit && action.mapped().hand == hand->boost_debit &&
                                !action.mapped().using_other_hand && client.initialized && !client.resync &&
                                !client.window && client.hidden_slots.empty() && client.predictions.empty() &&
                                client.dirty.size() == 1 && client.dirty.contains(*hand->boost_debit)) {
                                const auto slot = *hand->boost_debit;
                                const auto& launch = prefix_->snapshot.spawned.at(*hand->target).rocket();
                                const auto spent = prefix_->slots.find({launch.owner, slot});
                                auto rest = launch.projectile;
                                if (!--rest.count) rest = {};
                                if (spent != prefix_->slots.end() && spent->second == rest &&
                                    launch.owner == players_.at(owner).key() && client.items[slot] == launch.projectile) {
                                    client.items[slot] = std::move(rest);
                                    client.dirty.erase(slot);
                                    hand_window(owner, client, out);
                                }
                            }
                            for (const auto pos : action.mapped().correct) correct(engine, out, owner, pos);
                        }
                        view_.finish_births(boosts, out);
                    } else {
                        const auto& drop = std::get<BundleNotice>(notice);
                        bundle_feedback(drop.feedback, false, out);
                        view_.announce(level, prefix_->snapshot.spawned.at(drop.target), out, true, &items);
                        bundle_feedback(drop.feedback, true, out);
                    }
                } catch (const std::exception& e) {
                    if (!recover(e, "a frozen action")) throw;
                    for (const auto& [id, _] : clients_) stale(id);
                    lost = true;
                }
                if (lost) settle_prefix();
                view_.finish_births(items, out);
                frozen_vitals(out);
            }
            refresh_stale(out);
            late_replies(out);
            return;
        }
        ordered(engine, out, observe, after_slots, pistons, cages, shooter, volley, released);
        refresh_stale(out);
        if (paused && !pastures_.empty()) publish_pastures(engine, out);
        // The arm animation follows the interaction it accompanies, and
        // precedes the next velocity update regardless of client order.
        if (avatars()) {
            for (const auto& [id, client] : clients_) {
                if (!client.avatar) continue;
                auto& a = *client.avatar;
                glide_feedback(id, a);
                for (const auto& packet : a.after_attack) out.send(id, packet);
                a.after_attack.clear();
                // A rejected attack produces no strike. Its animation
                // remains visible even though nothing was hit.
                a.attack_admission.reset();
                if (a.swings.empty()) continue;
                const auto number = players_.at(id).number;
                if (const auto seen = followers_.find(id); seen != followers_.end())
                    for (const auto& [_, hands] : a.swings)
                        for (auto hand : hands)
                            for (auto viewer : seen->second) out.send(viewer, wire_.animate(number, hand));
                a.swings.clear();
            }
        }
        if (avatars()) {
            for (auto& [id, client] : clients_)
                if (client.avatar && (client.avatar->impulse || client.avatar->pending_hit()))
                    avatar_velocity(players_.at(id), out);
            // The sprint flag ends after the knockback impulse.
            for (const auto& [id, client] : clients_) {
                if (!client.avatar) continue;
                auto& a = *client.avatar;
                const auto number = players_.at(id).number;
                const auto seen = followers_.find(id);
                a.effects_before_attack.reset();
                const auto flags = a.data.flags.value_or(0);
                const auto next = (flags & ~9) | (client.sprinting ? 8 : 0) | (a.burning ? 1 : 0);
                if (next != flags) {
                    server::Wire::PlayerData metadata{};
                    metadata.flags = a.data.flags = static_cast<std::uint8_t>(next);
                    const auto packet = wire_.player_data(number, metadata);
                    out.send(id, packet);
                    if (seen != followers_.end())
                        for (auto viewer : seen->second) out.send(viewer, packet);
                }
                if (a.hurt_velocity) avatar_velocity(players_.at(id), out);
                if (const auto release = client.avatar->released; release && !client.avatar->fruit) {
                    client.avatar->released.reset();
                    server::Wire::PlayerData data{};
                    data.living = *release;
                    const auto packet = wire_.player_data(players_.at(id).number, data);
                    out.send(id, packet);
                    if (const auto it = followers_.find(id); it != followers_.end())
                        for (const auto viewer : it->second)
                            if (!client.avatar->observed.contains(viewer)) out.send(viewer, packet);
                }
            }
        }
        if (avatars() && bundle_.rules->id == portal_rules) {
            publish_dragon(engine, out);
            publish_raids(engine, out);
        }
        published_ = engine.time();
    }, paused, shooter, !advanced && prefix_ ? &prefix_->snapshot : nullptr);
    if (prefix_) {
        if (advanced) prefix_.reset();
        else prefix_shown();
    }
    inventories(engine, out);
    // The shot bundles precede the empty weapon, then tracking repeats
    // the initial movement and metadata in launch order.
    for (auto& shot : volley) {
        if (shot.rockets.empty()) view_.finish_shot(shot.target, out);
        else view_.finish_births(shot.rockets, out);
    }
    for (const auto& [actor, frame] : buckets) out.send(actor, frame);
    view_.finish_births(released, out);
    if (advanced && !player_notices_.empty()) player_receipts(engine, out, true);
    publish_transmitters(engine, out);
    // The old entity number belongs to this connection generation. A
    // replacement can already have been announced under a fresh number.
    for (auto [id, number] : after_slots) out.send(id, wire_.remove_entities({number}));
    if (advanced) {
        if (has_book()) {
            // A frozen prefix belongs to this final tick too. Read the full
            // sequence only at settlement, independently of slot delivery.
            for (const auto& fact : engine.criteria()) {
                const auto it = online_.find({fact.player.hi, fact.player.lo});
                if (it != online_.end()) clients_.at(it->second).criteria.push_back(fact);
            }
            for (auto& [id, c] : clients_) try {
                book_tick(players_.at(id), c, out, engine);
            } catch (const std::exception& fault) {
                if (!tolerate(fault, "a recipe book", "The progress of this turn is not shown.")) throw;
                c.used.clear();
                c.criteria.clear();
            }
        }
        maps(engine, out);
        if (avatars()) follow(engine, out);
    }
    for (auto& [id, c] : clients_) {
        if (std::exchange(c.dismount, false)) send_position(players_.at(id), out);
        if ((advanced || paused) && c.avatar && std::exchange(c.avatar->hand_dirty, false) && !advanced)
            frozen_hand(players_.at(id), *c.avatar, out);
        // A normal sequence acknowledges earlier actions in this publication.
        // Keep existing per-action replies for earlier rules and recordings.
        auto receipts = std::span<const std::int32_t>{c.acknowledgements};
        if (receipts.size() > 1 && avatars() && config_.chunk_projection == ChunkProjection::current) {
            const auto [low, high] = std::ranges::minmax_element(receipts);
            if (*low >= 0) receipts = std::span{high, std::size_t{1}};
        }
        for (auto sequence : receipts) out.send(id, wire_.block_changed_ack(sequence));
        c.acknowledgements.clear();
        // A frozen world still runs player updates. Count the launch
        // itself. Report expiry after any acknowledgements on this turn.
        if ((advanced || paused) && c.avatar) {
            auto& a = *c.avatar;
            if (a.use && a.use->timed() && !a.use->crossbow && a.use->left > 0 && !--a.use->left) {
                if (a.use->trident() || a.use->brush()) a.release_hand();
                else finish_timed_use(players_.at(id), true, out);
            }
            a.cooldowns.advance(id, wire_, out);
        }
        if ((advanced || paused) && c.avatar)
            if (const auto duration = c.avatar->combat.advance()) out.send(id, wire_.combat_end(*duration));
        if (avatars()) avatar_finish(players_.at(id), out);
    }
    late_replies(out);
    end_turn();
}

} // namespace circuit::view
