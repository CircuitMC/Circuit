// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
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

void Sessions::blocks(const runtime::Engine& engine, net::Outbox& out, const ChunkWatchers::Changes& batch,
                      std::vector<PistonAction>& pistons) {
    ignition::Groups groups;
    InteractionUpdates interactions;
    predictions(engine, out, batch, interactions, groups);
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
    if (published_ == engine.time()) return;
    // Newly introduced columns already contain the final blocks and have
    // just received any separately encoded beacon data.
    const auto old = [&](ChunkKey column) {
        auto ids = view_.columns().watchers(column);
        if (auto sent = batch.delivered.find(column); sent != batch.delivered.end())
            std::erase_if(ids, [&](auto id) { return sent->second.contains(id); });
        return ids;
    };
    // Keep only the last writer of each affected cell. The ordered event
    // stream survives even when the initial and final blocks are identical.
    std::map<ignition::Position, PistonWrite> writes;
    if (avatars()) {
        const std::span events{engine.events()};
        const auto begin = std::ranges::lower_bound(events, std::pair{std::uint8_t{0}, Phase::block_events}, {},
            [](const auto& e) { return std::pair{e.key.level, e.key.phase}; });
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
            if (e.kind == TraceKind::block_changed) {
                if (e.key.phase == Phase::block_entities && moving(e.a) && !moving(e.b)) writes[{level, e.pos}] = {{}, e.b};
                else writes.erase({level, e.pos});
            }
            ++i;
        }
        if (!pistons.empty() && !players_.empty()) short_pulses(engine, pistons);
    }
    const auto send = [&](std::optional<std::size_t> action, std::vector<ConnId> ids, const protocol::Writer& packet) {
        auto frame = out.share(packet.bytes());
        if (action) pistons[*action].after.emplace_back(std::move(ids), std::move(frame));
        else out.send(ids, frame);
    };
    // One fill can exceed the per-peer frame limit even though all its
    // changes fit in a few section packets. Keep the ordered single-block
    // stream for small ticks. G12 gives each position's final state once.
    using Section = std::tuple<std::optional<std::size_t>, std::optional<std::size_t>, std::optional<std::uint64_t>, ChunkKey, std::int32_t>;
    std::map<Section, std::vector<const runtime::ChangeFeed::Block*>> sections;
    const auto& blocks = engine.changes().blocks;
    constexpr auto section_volume = 16 * 16 * 16;
    for (const auto& change : blocks) {
        if (!projects(change.level)) continue;
        const ignition::Position at{change.level, change.pos};
        if (!interactions.empty() && interactions.contains(at)) continue;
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
        auto ids = old({change.level, chunk_of(change.pos)});
        if (ids.empty()) continue;
        protocol::Writer packet;
        wire_.block_update(packet, wire_pos(change.pos), palette().wire(change.state));
        send(action, std::move(ids), packet);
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
        auto ids = old(key);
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
        // Signed section coordinates use 22, 22 and 20 bits in XZY order.
        const auto packed = ((std::uint64_t(column.x) & 0x3fffff) << 42) |
                            ((std::uint64_t(column.z) & 0x3fffff) << 20) | (y & 0xfffff);
        protocol::Writer packet;
        packet.varint(wire_.ids().id(protocol::State::play, protocol::Bound::clientbound, "section_blocks_update"))
              .i64(std::bit_cast<std::int64_t>(packed)).varint(static_cast<std::int32_t>(changes.size()));
        for (const auto* change : changes) {
            const auto local = local_cell(change->pos);
            packet.varlong((std::int64_t{palette().wire(change->state)} << 12) | local);
        }
        send(action, std::move(ids), packet);
    }
    // Persistent play updates the menu properties when the levels
    // change. The block entity packet accompanies placement and entry.
    if (avatars()) {
        if (engine.changes().block_entities.empty()) return;
        for (const auto& change : engine.changes().blocks) {
            if (!projects(change.level) || !change.state.is(gameplay::BlockType::beacon)) continue;
            const auto ids = old({change.level, chunk_of(change.pos)});
            if (ids.empty()) continue;
            const auto entity = engine.block_entity(change.level, change.pos);
            if (entity && *entity) out.send(ids, beacon(change.pos, (*entity)->levels));
        }
        return;
    }
    for (const auto& [dimension, pos] : engine.changes().block_entities) {
        if (dimension != level) continue;
        const auto ids = old({dimension, chunk_of(pos)});
        if (ids.empty()) continue;
        const auto entity = engine.block_entity(level, pos);
        if (entity && *entity && (*entity)->kind == gameplay::BlockType::beacon)
            out.send(ids, beacon(pos, (*entity)->levels));
    }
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
    for (auto subject : moved_) {
        const auto& player = players_.at(subject);
        const auto at = chunk_of(block_of(player.position));
        for (auto id : view_.columns().watchers({player.dimension, at})) pending[id].insert(subject);
        const int radius = player.view_distance + 1;
        for (int x = -radius; x <= radius; ++x)
            for (int z = -radius; z <= radius; ++z) introduce(subject, {player.dimension, {at.x + x, at.z + z}});
    }
    for (auto id : moved_) {
        if (auto it = followers_.find(id); it != followers_.end())
            for (auto viewer : it->second) pending[viewer].insert(id);
        for (const auto& [subject, _] : clients_.at(id).others) pending[id].insert(subject);
    }
    for (auto id : batch.forgot)
        for (const auto& [subject, _] : clients_.at(id).others) pending[id].insert(subject);
    const bool enabled = locator_enabled();
    std::vector<ConnId> changed;
    if (enabled) {
        for (auto id : listing_order_) {
            const auto& locator = clients_.at(id).locator;
            if (locator && locator->previous != locator->state(players_.at(id))) changed.push_back(id);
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
            const double limit = config_.tracking_distance;
            return p.dimension != viewer.dimension || (peer.avatar && peer.avatar->dead_ticks == 20) ||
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
                out.send(id, wire_.spawn_entity(it->second, p.profile.uuid, tables_.entity_type("minecraft:player").value(),
                                                p.position, p.pitch, p.yaw, p.yaw, 0));
                if (avatars()) avatar_observe(p, id, it->second, out);
            } else if (moved_.contains(subject)) {
                out.send(id, wire_.entity_position(it->second, p.position, p.yaw, p.pitch, false));
                out.send(id, wire_.head_rotation(it->second, p.yaw));
            } else continue;
            if (avatars()) continue;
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

server::WireStack Sessions::stack(const ItemStack& item) const {
    if (item.empty()) return {};
    return {tables_.item_id(mapping_.item_name(item.item)).value(), item.count, item.damage, item.components};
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
    for (const auto& item : c.items) slots.push_back(stack(item));
    out.send(p.id, wire_.container_content(0, ++c.state, slots, stack(inventory.cursor)));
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
    for (auto& [id, c] : clients_) {
        if (has_book()) {
            const auto count = books_.at(players_.at(id).profile.uuid).done.size();
            if (c.advancements != count) c.experience = true;
            c.advancements = count;
        }
        // A completed fruit waits one command verdict for its destination.
        // Publish the debit after the teleport, together with the hand.
        if (c.avatar && c.avatar->fruit) continue;
        const bool orb = std::exchange(c.collected_orb, false);
        if (!c.window && !c.resync && !c.experience && !c.health_after_slots &&
            !c.refresh_hands && c.hidden_slots.empty() && c.dirty.empty() && c.predictions.empty()) continue;
        const auto current = inventory_at(engine, players_.at(id).key());
        const gameplay::PlayerInventory empty{};
        const auto& inventory = current ? *current : empty;
        // Preserve the last stack visible in menu zero. Ordinary containers
        // mirror slots 9 through 44, whereas a lectern shows only its book.
        if (c.resync) c.hidden_slots.clear();
        else if (c.window && avatars()) {
            for (int slot : c.dirty)
                if (slot == offhand_slot || (c.window->menu == 17 && slot >= 9 && slot < offhand_slot))
                    c.hidden_slots.try_emplace(slot, c.items[slot]);
        }
        c.items = inventory.slots;
        c.cursor = inventory.cursor;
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
            out.send(id, wire_.player_inventory(number, stack(then)));
        }
        c.returned.clear();
        const auto next = [&] { c.state = (c.state + 1) & 32767; return c.state; };
        if (c.resync) {
            std::vector<server::WireStack> slots;
            slots.reserve(player_slots);
            for (const auto& item : c.items) slots.push_back(stack(item));
            out.send(id, wire_.container_content(0, next(), slots, stack(inventory.cursor)));
        }
        if (c.window) sync_window(players_.at(id), c, inventory, engine, out);
        else if (!c.resync) {
            // Each changed crafting input advances the result state id,
            // even if the result matches the prediction or is unchanged.
            for (std::size_t i = 0; i < c.grid_resends; ++i)
                out.send(id, wire_.container_slot(0, next(), 0, stack(c.items[0])));
            for (const auto& [slot, previous] : c.hidden_slots) {
                if (previous != c.items[slot]) c.dirty.insert(slot);
                else c.dirty.erase(slot);
            }
            c.hidden_slots.clear();
            for (const auto& [slot, _] : c.predictions) c.dirty.insert(slot);
            if (c.grid_resends) c.dirty.erase(0);
            for (auto slot : c.dirty) {
                const auto correct = stack(slot == player_slots ? inventory.cursor : c.items[slot]);
                // Retiring a body drops its grid and cursor after the menu
                // is gone. Keep our slot cache current but do not clear an
                // absent menu. Respawn sends the full replacement.
                if (c.avatar && c.avatar->dead_ticks == 20 && (slot < 5 || slot == player_slots) && !correct.count)
                    continue;
                const auto prediction = c.predictions.find(slot);
                if (prediction != c.predictions.end() && prediction->second == correct) continue;
                if (slot == player_slots) out.send(id, wire_.cursor_item(correct));
                else out.send(id, wire_.container_slot(0, next(), static_cast<std::int16_t>(slot), correct));
            }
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
        if (!orb) experience();
        c.grid_resends = 0;
        c.predictions.clear();
        c.dirty.clear();
        c.resync = c.experience = false;
    }
}

void Sessions::publish(const runtime::Engine& engine, net::Outbox& out, const Observe& observe) {
    const bool advanced = published_ != engine.time();
    if (advanced && prefix_) {
        if (prefix_->pending || engine.time() != prefix_->target || engine.events().size() < prefix_->records ||
            engine.events()[prefix_->records - 1] != prefix_->last)
            throw std::logic_error("incomplete frozen command publication");
    }
    if (scores_) publish_hud(engine, out, advanced);
    if (advanced) {
        // Keep this watermark across frozen publishes. A prefix can move
        // out of the queue without becoming visible in the read engine.
        settled_admission_ = commands_.next_admission();
        weather(engine, out);
        if (avatars()) update_avatars(engine, out);
        else {
            for (auto& [id, c] : clients_) {
                if (!c.first_vitals) continue;
                const auto& p = players_.at(id);
                if (has_book()) book_tick(p, c, out, engine);
                out.send(id, wire_.set_health(20, 20, 5));
                first_vitals(p, c, engine.player(p.key()).value_or(gameplay::PlayerInventory{}), engine, out);
            }
        }
    }
    PickupRemovals after_slots;
    std::vector<PistonAction> pistons;
    view_.publish(engine, out, [&](const auto& batch) {
        blocks(engine, out, batch, pistons);
        participants(batch, out);
    }, [&] {
        if (!advanced) {
            if (prefix_ && prefix_->pending) {
                std::size_t staged{};
                for (auto animal : prefix_->love_started)
                    view_.love_started({level, animal}, out, staged);
            }
            return;
        }
        ordered(engine, out, observe, after_slots, pistons);
        // The arm animation follows the interaction it accompanies, and
        // precedes the next velocity update regardless of client order.
        if (avatars()) {
            for (const auto& [id, client] : clients_) {
                if (!client.avatar) continue;
                auto& a = *client.avatar;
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
                if (client.avatar && client.avatar->impulse) avatar_velocity(players_.at(id), out);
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
        published_ = engine.time();
    });
    if (prefix_) {
        if (advanced) prefix_.reset();
        else {
            prefix_->pending = false;
            prefix_->love_started.clear();
        }
    }
    inventories(engine, out);
    // The old entity number belongs to this connection generation. A
    // replacement can already have been announced under a fresh number.
    for (auto [id, number] : after_slots) out.send(id, wire_.remove_entities({number}));
    if (advanced) {
        if (has_book())
            for (auto& [id, c] : clients_) book_tick(players_.at(id), c, out, engine);
        maps(engine, out);
        if (avatars()) follow(engine, out);
    }
    for (auto& [id, c] : clients_) {
        // A normal sequence acknowledges earlier actions in this publication.
        // Keep existing per-action replies for earlier rules and recordings.
        auto receipts = std::span<const std::int32_t>{c.acknowledgements};
        if (receipts.size() > 1 && avatars() && config_.chunk_projection == ChunkProjection::current) {
            const auto [low, high] = std::ranges::minmax_element(receipts);
            if (*low >= 0) receipts = std::span{high, std::size_t{1}};
        }
        for (auto sequence : receipts) out.send(id, wire_.block_changed_ack(sequence));
        c.acknowledgements.clear();
        if (avatars()) avatar_finish(players_.at(id), out);
    }
}

} // namespace circuit::view
