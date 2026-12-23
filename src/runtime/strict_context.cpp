// SPDX-License-Identifier: AGPL-3.0-only
#include "strict_world.hpp"
#include <circuit/gameplay/biome_zoom.hpp>
#include <algorithm>
#include "../gameplay/player_travel.hpp"
#include <circuit/gameplay/rules.hpp>

#ifdef CIRCUIT_BENCH_RESOURCES
#include "../../tools/bench/resources.hpp"
#endif

namespace circuit::runtime::detail {
namespace {

template<class Map>
auto lookup(Map& map, const typename Map::key_type& key) {
    const auto it = map.find(key);
    return it == map.end() ? nullptr : &it->second;
}

ChunkPos owner(const Entity& entity) { return chunk_of(block_of(entity.position)); }

} // namespace

Entity* StrictLevel::find(EntityId id) const {
    const auto it = by_id.find(id);
    if (it == by_id.end() || it->second->returns || !store.generation(owner(*it->second))) return nullptr;
    return it->second;
}

BlockEntity* StrictLevel::find(BlockPos pos) {
    if (!store.generation(chunk_of(pos))) return nullptr;
    if (auto* data = store.payload(chunk_of(pos)))
        for (const auto& [at, be] : data->block_entities)
            if (at == pos) return be.get();
    return nullptr;
}

void StrictWorld::root(Phase next, std::uint64_t index) {
    phase = next;
    phase_level = dimension();
    root_index = index;
    sequence = 0;
    updater().reset();
}

Tick StrictWorld::now() const {
    // A command issued between ticks still sees the preceding clock.
    return header.time - (phase == Phase::commands);
}

std::uint32_t StrictWorld::record(contracts::TraceKind kind, BlockPos pos, std::uint64_t a, std::uint64_t b, std::uint64_t c) {
    // Hidden records still consume their sequence numbers, including
    // those used by later rule operations in the same root.
    if (!full_trace && !visible(kind)) return sequence++;
    // An entity can transfer into an earlier level during this root.
    // Rank the work by the source phase and address its actual receiver.
    const auto rank = phase == Phase::commands ? std::uint8_t{} : static_cast<std::uint8_t>(phase_level);
    records.push_back({{header.time, phase, root_index, sequence, rank}, kind, pos, a, b, c, dimension()});
    return sequence++;
}

std::string_view StrictWorld::biome_at(BlockPos pos) const {
    if (!contracts::within_border(pos) || !world().contains_y(pos.y)) return {};
    const auto q = gameplay::biome_zoom::sample(biome_seed, pos);
    const ChunkPos chunk{q.x >> 2, q.z >> 2};
    const auto y = std::clamp(q.y - world().min_y / 4, 0, world().height / 4 - 1);
    const auto index = static_cast<std::size_t>(16 * y + 4 * (q.z & 3) + (q.x & 3));
#ifdef CIRCUIT_BENCH_RESOURCES
    if (auto* r = bench::Resources::active) r->request({dimension(), chunk}, r->reads);
#endif
    // The selected quart can belong to a neighboring column. Inspect
    // its saved palette even when its block payload is not ticking.
    if (const auto* saved = active().store.record(chunk); saved && saved->biomes) {
        const auto cells = saved->biomes.cells();
        return saved->biomes.palette()[cells.empty() ? 0 : cells[index]];
    }
    if (dimension() == DimensionId::the_nether) return "minecraft:nether_wastes";
    if (dimension() == DimensionId::the_end) return "minecraft:the_end";
    if (!spatial || !spatial->biomes()) return flat_biome;
    if (!contracts::within_border(BlockPos{chunk.x * 16, 0, chunk.z * 16})) return {};
    const auto& source = spatial->biomes();
    return source->palette()[source->column(chunk)[index]];
}

BlockState StrictWorld::load_block(BlockPos pos) {
#ifdef CIRCUIT_BENCH_RESOURCES
    if (auto* r = bench::Resources::active) r->request({dimension(), contracts::chunk_of(pos)}, r->reads);
#endif
    const auto view = active().store.section(pos);
    if (!view) return BlockState::unloaded_sentinel();
    point_cursor(pos, *view);
    return view->at(contracts::section_local_index(pos));
}

void StrictWorld::write_block(BlockPos pos, BlockState state) {
#ifdef CIRCUIT_BENCH_RESOURCES
    if (auto* r = bench::Resources::active) r->request({dimension(), contracts::chunk_of(pos)}, r->writes);
#endif
    const auto before = block(pos);
    if (before.is_unloaded()) throw std::logic_error("strict: write to unloaded block");
    active().store.write(pos, state, [this] { drop_cursor(); });
    if (live_columns && phase == Phase::commands) {
        auto& writes = active().command_writes;
        const auto column = contracts::chunk_of(pos);
        if (writes.empty() || writes.back() != column) writes.push_back(column);
    }
}

std::int32_t StrictWorld::game_rule(std::string_view name) {
    return gameplay::game_rule_value(bundle(), header.game_rules, name);
}

std::uint8_t StrictWorld::light(BlockPos pos) {
    const auto [block, sky] = sample(dimension(), pos);
    return std::max(block, sky);
}
std::uint8_t StrictWorld::sky_light(BlockPos pos) { return sample(dimension(), pos).second; }
std::uint8_t StrictWorld::block_light(BlockPos pos) { return sample(dimension(), pos).first; }

bool StrictWorld::player_near(ChunkPos chunk) { return gameplay::player_near(active().players, chunk); }

std::optional<Presence> StrictWorld::nearest_player(contracts::Vec3 pos, double range) {
    return gameplay::nearest_player(active().players, pos, range);
}

std::optional<Presence> StrictWorld::presence_of(PlayerKey key) {
    if (const auto* p = lookup(active().players, key)) return *p;
    return std::nullopt;
}

bool StrictWorld::section_ticks_randomly(ChunkPos chunk, std::int32_t section) {
    return active().store.ticks_randomly(chunk_origin(chunk, world().min_y + section * 16));
}

std::optional<contracts::Generation> StrictWorld::chunk_generation(ChunkPos chunk) {
    return active().store.generation(chunk);
}

bool StrictLevel::pending(TickList list, BlockPos pos, BlockType type, std::uint32_t target) const {
    if (list == TickList::block && type != BlockType::other) return scheduled.contains({list, pos, type, 0});
    // A historical key has no recorded species. It occupies this position
    // until drained. Never infer its original block from the current state.
    const auto first = scheduled.lower_bound({list, pos, type, 0});
    if (first == scheduled.end()) return false;
    const auto& [kind, at, block, id] = *first;
    if (kind != list || at != pos || block != type) return false;
    return !target || !id || id == target || (id < target && scheduled.contains({list, pos, type, target}));
}

std::uint32_t StrictWorld::tick_target(TickList list, BlockPos pos, BlockType& type) {
    if (bundle().rules->id != contracts::portal_rules) return 0;
    if (list == TickList::fluid && identities) {
        const auto key = gameplay::fluid_ticks::target(block(pos));
        if (key) type = gameplay::fluid_ticks::is_water(key) ? BlockType::water : BlockType::other;
        return key;
    }
    return list == TickList::block && type == BlockType::other ? gameplay::registry_tick_target(block(pos)) : 0;
}

bool StrictWorld::has_tick(TickList list, BlockPos pos, BlockType type) {
    const auto original = type;
    const auto target = tick_target(list, pos, type);
    return (type != original && active().scheduled.contains({list, pos, original, 0})) ||
           active().pending(list, pos, type, target) ||
           (list == TickList::block && active().drained.contains({pos, type}));
}

void StrictWorld::add_tick(TickList list, BlockPos pos, BlockType type, Tick due, std::int8_t priority, std::uint32_t) {
    auto& lv = active();
    if (lv.next_tick == UINT64_MAX) throw std::overflow_error("strict: sub-order exhausted");
    const auto target = tick_target(list, pos, type);
    lv.store.schedule(list, {pos, type, due, priority, lv.next_tick++, target});
    lv.scheduled.emplace(list, pos, type, target);
}

std::size_t StrictWorld::torch_turn_offs(BlockPos pos, Tick since, bool add) {
    auto& history = active().store.ensure_payload(chunk_of(pos)).turn_offs;
    return gameplay::count_turn_offs(history, pos, since, add, now());
}

void StrictWorld::add_block_event(const BlockEvent& event, std::uint32_t) {
    auto& lv = active();
    lv.events.push_back(event);
    lv.queued.insert(event);
}

BlockEntity* StrictWorld::block_entity(BlockPos pos) {
    auto* result = active().find(pos);
    if (result) active().store.touch(chunk_of(pos));
    return result;
}

Entity* StrictWorld::entity(EntityId id) {
    auto* result = active().find(id);
    if (result) active().store.touch(owner(*result));
    return result;
}

void StrictWorld::create_block_entity(BlockPos pos, BlockType kind) {
    auto& lv = active();
    if (lv.next_block_entity == UINT64_MAX) throw std::overflow_error("strict: block entity order exhausted");
    remove_block_entity(pos);
    auto& entries = lv.store.ensure_payload(chunk_of(pos)).block_entities;
    BlockEntity be{kind, lv.next_block_entity++, std::vector<contracts::ItemStack>(gameplay::container_size(kind)),
                   BlockEntity::initial_cooldown(kind, bundle())};
    entries.emplace_back(pos, std::make_unique<BlockEntity>(std::move(be)));
    lv.update_activity(chunk_of(pos));
}

void StrictWorld::remove_block_entity(BlockPos pos) {
    auto& lv = active();
    const auto c = chunk_of(pos);
    if (auto* data = lv.store.payload(c)) {
        const auto it = std::ranges::find(data->block_entities, pos, [](const auto& entry) { return entry.first; });
        if (it == data->block_entities.end()) return;
        lv.store.touch(c);
        data->block_entities.erase(it);
        lv.update_activity(c);
    }
}

std::vector<EntityId> StrictWorld::entities_in_cell(BlockPos cell) {
    std::vector<EntityId> result;
    auto& store = active().store;
    if (store.generation(chunk_of(cell)))
        if (auto* data = store.payload(chunk_of(cell)))
            for (const auto& e : data->entities)
                if (!e->returns && block_of(e->position) == cell) result.push_back(e->id);
    std::ranges::sort(result);
    return result;
}

std::vector<EntityId> StrictWorld::entities_in_cells(BlockPos low, BlockPos high) {
    if (low == high) return entities_in_cell(low);
    auto& lv = active();
    std::vector<EntityId> result;
    const auto collect = [&](const Entity& e) {
        const auto p = block_of(e.position);
        if (p.x < low.x || p.x > high.x || p.y < low.y || p.y > high.y || p.z < low.z || p.z > high.z) return;
        if (!e.returns) result.push_back(e.id);
    };
    // A column holds the entities above and below it. Look into those the
    // box covers, unless it covers more columns than there are entities.
    const auto from = chunk_of(low), to = chunk_of(high);
    const auto width = std::int64_t{to.x} - from.x + 1, depth = std::int64_t{to.z} - from.z + 1;
    if (width <= 0 || depth <= 0) return result;
    if (width * depth <= static_cast<std::int64_t>(lv.by_id.size())) {
        for (int x = from.x; x <= to.x; ++x)
            for (int z = from.z; z <= to.z; ++z)
                if (lv.store.generation({x, z}))
                    if (const auto* data = lv.store.payload({x, z}))
                        for (const auto& e : data->entities) collect(*e);
    } else {
        for (const auto& [id, e] : lv.by_id)
            if (lv.store.generation(owner(*e))) collect(*e);
    }
    std::ranges::sort(result);
    return result;
}

EntityId StrictWorld::spawn_entity(const Entity& prototype) {
    if (header.next_entity_id == UINT64_MAX) throw std::overflow_error("strict: entity ids exhausted");
    auto& lv = active();
    const auto c = owner(prototype);
    auto& entries = lv.store.entities(c);
    auto& e = *entries.emplace_back(std::make_unique<Entity>(prototype));
    e.assign_spawn_id({header.next_entity_id});
    if (identities) e.uuid = identities->birth(e.id);
    appearances.emplace(std::pair{dimension(), e.id}, e);
    ++header.next_entity_id;
    lv.by_id.emplace(e.id, &e);
    if (e.kind == gameplay::EntityKind::ender_pearl) lv.pearls.insert(e.id);
    lv.update_activity(c);
    return e.id;
}

void StrictWorld::relocate_entity(EntityId id, contracts::Vec3 position) {
    auto& lv = active();
    auto* e = lv.by_id.at(id);
    const auto from = owner(*e);
    const auto to = chunk_of(block_of(position));
    if (!lv.store.generation(to)) throw std::logic_error("strict: relocation into unloaded column");
    if (from != to) {
        auto& src = lv.store.ensure_payload(from).entities;
        auto& dst = lv.store.ensure_payload(to).entities;
        const auto it = std::ranges::find(src, e, [](const auto& entry) { return entry.get(); });
        if (it == src.end()) throw std::logic_error("strict: inconsistent entity index");
        dst.push_back(std::move(*it));
        src.erase(it);
        lv.update_activity(from);
        lv.update_activity(to);
    }
    lv.store.touch(to);
    e->position = position;
}

void StrictWorld::remove_entity(EntityId id) {
    detach_entity(id, true);
}

void StrictWorld::detach_entity(EntityId id, bool release_uuid) {
    auto& lv = active();
    auto node = lv.by_id.extract(id);
    if (!node) return;
    if (identities && release_uuid) identities->remove(node.mapped()->uuid);
    if (node.mapped()->kind == gameplay::EntityKind::ender_pearl) lv.pearls.erase(id);
    const auto c = owner(*node.mapped());
    auto& entries = lv.store.entities(c);
    std::erase_if(entries, [id](const auto& e) { return e->id == id; });
    lv.update_activity(c);
}

const PlayerInventory* StrictWorld::peek_player(PlayerKey key) { return inventories.find(key); }

PlayerInventory& StrictWorld::player(PlayerKey key) {
    PlayerInventory fresh;
    fresh.player = key;
    return inventories.obtain(key, std::move(fresh));
}

const MapData* StrictWorld::peek_map(std::int32_t id) { return maps.find(id); }

MapData* StrictWorld::map(std::int32_t id) {
    if (phase != Phase::commands) throw std::logic_error("strict: map edit outside commands");
    return maps.edit(id);
}

std::vector<std::int32_t> StrictWorld::map_ids() {
    if (phase != Phase::commands) throw std::logic_error("strict: map enumeration outside commands");
    std::vector<std::int32_t> ids;
    for (const auto& [id, data] : maps) ids.push_back(id);
    return ids;
}

std::int32_t StrictWorld::add_map(MapData data) {
    if (header.last_map_id == INT32_MAX) throw std::overflow_error("strict: map ids exhausted");
    data.id = ++header.last_map_id;
    const auto id = data.id;
    (void)maps.obtain(id, std::move(data));
    return header.last_map_id;
}

std::int32_t StrictWorld::player_pose(PlayerKey key) const {
    return pending ? pending->poses.get(key).pose.id() : 0;
}

std::optional<std::uint8_t> StrictWorld::raised_shield(PlayerKey key) const {
    return pending ? pending->poses.get(key).guard : std::nullopt;
}

bool StrictWorld::land_pearl(PlayerKey key, contracts::Vec3 to, EntityId id) {
    const auto source = gameplay::detail::pearl_source(*this, key, to, id);
    if (!source) return false;
    const auto dest = dimension();
    auto& old = level(*source);
    auto& next = active();
    auto it = old.players.find(key);
    if (it == old.players.end()) return false;
    if (*source != dest) {
        enter(*source);
        gameplay::detail::leave_for_pearl(*this, key);
        enter(dest);
        auto player = old.players.extract(it);
        auto moved = next.players.insert(std::move(player));
        if (!moved.inserted) throw std::logic_error("strict: duplicate pearl arrival");
        it = moved.position;
        old.random_order.reset();
    }
    it->second.position = to;
    next.random_order.reset();
    next.last_active = header.time;
    gameplay::detail::arrive_by_pearl(*this, key, to, id);
    return true;
}

void StrictWorld::remove_dead_player(PlayerKey key) {
    if (active().players.erase(key)) active().random_order.reset();
    if (pending) {
        pending->poses.forget(key);
        pending->hands.erase(key);
        pending->ignitions.erase(key);
    }
}

std::vector<Presence> StrictWorld::presences() {
    std::vector<Presence> players;
    for (const auto& [key, p] : active().players) players.push_back(p);
    return players;
}

std::optional<std::int32_t> StrictWorld::column_top(std::int32_t x, std::int32_t z) {
    const BlockPos base{x, world().min_y, z};
    if (!gameplay::in_world(world(), base) || !chunk_generation(chunk_of(base))) return std::nullopt;
    for (int y = base.y + world().height - 1; y >= base.y; --y)
        if (!block({x, y, z}).is_air()) return y;
    return base.y - 1;
}

gameplay::RandomSequence& StrictWorld::random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) {
    auto& streams = active().sequences;
    auto it = streams.find(id);
    if (it == streams.end())
        it = streams.emplace(id, gameplay::RandomSequence::create(sequence_seed, hash, header.sequence_settings)).first;
    return it->second;
}

} // namespace circuit::runtime::detail
