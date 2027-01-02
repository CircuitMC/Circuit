// SPDX-License-Identifier: AGPL-3.0-only
#include "../gameplay/boat.hpp"
#include "../gameplay/column_access.hpp"
#include "../gameplay/wall_mount.hpp"
#include "../gameplay/section_place.hpp"
#include "strict_world.hpp"
#include "../gameplay/body_candidates.hpp"
#include "../gameplay/village_site.hpp"
#include "../gameplay/monster_spawn.hpp"
#include <circuit/gameplay/biome_zoom.hpp>
#include <algorithm>
#include <iterator>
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

Entity* StrictLevel::resolve(EntityId id) const {
    const auto it = by_id.find(id);
    if (it == by_id.end() || it->second->returns || !store.generation(owner(*it->second))) return nullptr;
    // Dense IDs share a direct index. Size it by population, even after
    // restoring sparse IDs, and fall back to by_id on a collision.
    constexpr std::size_t limit = 65536;
    if (present.size() < by_id.size() && present.size() < limit)
        present.assign(std::bit_ceil(std::min(limit, by_id.size())), nullptr);
    present[id.value & (present.size() - 1)] = it->second;
    return it->second;
}

BlockEntity* StrictLevel::find(BlockPos pos) {
    if (!store.generation(chunk_of(pos))) return nullptr;
    auto* data = store.payload(chunk_of(pos));
    if (!data) return nullptr;
    // Build on first use, including after terrain generation or restore.
    if (!data->by_position && data->block_entities.size() >= 16) {
        auto index = std::make_unique<ColumnStore::Payload::BlockIndex>();
        index->reserve(data->block_entities.size());
        for (const auto& [at, be] : data->block_entities) index->emplace(at, be.get());
        data->by_position = std::move(index);
    }
    if (data->by_position) {
        const auto it = data->by_position->find(pos);
        return it == data->by_position->end() ? nullptr : it->second;
    }
    for (const auto& [at, be] : data->block_entities)
        if (at == pos) return be.get();
    return nullptr;
}

std::vector<BlockPos> StrictWorld::vibration_listeners(BlockPos at) {
    std::vector<BlockPos> out;
    const auto center = chunk_of(at);
    auto& store = active().store;
    for (int x = center.x - 1; x <= center.x + 1; ++x)
        for (int z = center.z - 1; z <= center.z + 1; ++z) {
            const ChunkPos column{x, z};
            if (!store.generation(column)) continue;
            const auto* data = store.payload(column);
            if (!data) continue;
            for (const auto& [p, block] : data->block_entities) {
                if (!block->sensor && !block->shrieker && !block->catalyst) continue;
                if (std::abs(std::int64_t(p.y) - at.y) <= 16 && std::abs(std::int64_t(p.x) - at.x) <= 16 &&
                    std::abs(std::int64_t(p.z) - at.z) <= 16) out.push_back(p);
            }
        }
    std::ranges::sort(out);
    return out;
}

std::vector<BlockPos> StrictWorld::editor_cells(BlockPos low, BlockPos high) {
    std::vector<BlockPos> out;
    auto& store = active().store;
    const auto first = chunk_of(low), last = chunk_of(high);
    for (int x = first.x; x <= last.x; ++x)
        for (int z = first.z; z <= last.z; ++z) {
            const ChunkPos column{x, z};
            const auto* data = store.generation(column) ? store.payload(column) : nullptr;
            if (!data) continue;
            for (const auto& [p, block] : data->block_entities)
                if (block->editor && p.x >= low.x && p.x <= high.x && p.y >= low.y && p.y <= high.y && p.z >= low.z && p.z <= high.z)
                    out.push_back(p);
        }
    std::ranges::sort(out);
    return out;
}

void StrictWorld::root(Phase next, std::uint64_t index) {
    phase = next;
    phase_level = dimension();
    root_index = index;
    sequence = 0;
    if (next == Phase::chunks) start_unit(unit::LevelStage{index});
    else end_units();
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

void StrictWorld::attach_equipment(contracts::DispensedEquipment worn) {
    fitted.emplace(records.back().key, std::move(worn));
}
void StrictWorld::attach_loot(contracts::ItemStack item) {
    granted.emplace(records.back().key, std::move(item));
}

void StrictWorld::attach_protection(gameplay::food::Protection activation) {
    protections.emplace(records.back().key, std::move(activation));
}

std::string_view StrictWorld::biome_at(BlockPos pos) const {
    return biome_at(dimension(), pos);
}

std::string_view StrictWorld::biome_at(DimensionId id, BlockPos pos) const {
    const auto& shape = bundle().shape(id);
    if (!contracts::within_border(pos) || !shape.contains_y(pos.y)) return {};
    const auto q = gameplay::biome_zoom::sample(biome_seed, pos);
    const ChunkPos chunk{q.x >> 2, q.z >> 2};
    const auto y = std::clamp(q.y - shape.min_y / 4, 0, shape.height / 4 - 1);
    const auto index = static_cast<std::size_t>(16 * y + 4 * (q.z & 3) + (q.x & 3));
#ifdef CIRCUIT_BENCH_RESOURCES
    if (auto* r = bench::Resources::active) r->request({id, chunk}, r->reads);
#endif
    // The selected quart can belong to a neighboring column. Inspect
    // its saved palette even when its block payload is not ticking.
    if (const auto* saved = level(id).store.record(chunk); saved && saved->biomes) {
        const auto cells = saved->biomes.cells();
        return saved->biomes.palette()[cells.empty() ? 0 : cells[index]];
    }
    const auto* profile = spatial ? spatial->select(id) : nullptr;
    if (!profile || !profile->biomes()) {
        if (id == DimensionId::the_nether) return "minecraft:nether_wastes";
        if (id == DimensionId::the_end) return "minecraft:the_end";
        return flat_biome;
    }
    if (!contracts::within_border(BlockPos{chunk.x * 16, 0, chunk.z * 16})) return {};
    const auto& source = profile->biomes();
    return source->palette()[source->cell(chunk, index)];
}

std::optional<gameplay::ColumnBiomes> StrictWorld::column_biomes(ChunkPos pos) const {
    const auto* saved = active().store.record(pos);
    if (!saved || saved->level == gameplay::ChunkLevel::unloaded) return {};
    if (saved->biomes) return saved->biomes;
    const auto level = dimension();
    const auto* profile = spatial ? spatial->select(level) : nullptr;
    // A flat world with animals is plains by definition: its generator
    // record has no place for another biome, and spawning relies on that.
    if (native_plains_habitat && !spatial && level == DimensionId::overworld) return {};
    const std::string single = level == DimensionId::the_nether ? "minecraft:nether_wastes" :
                               level == DimensionId::the_end ? "minecraft:the_end" : flat_biome;
    auto made = profile && profile->biomes()
        ? gameplay::ColumnBiomes::collect(level, profile->biomes()->palette(), profile->biomes()->column(pos))
        : gameplay::ColumnBiomes::collect(level, {&single, 1}, {});
    if (!made) return {};
    return std::move(*made);
}

void StrictWorld::replace_biomes(ChunkPos pos, gameplay::ColumnBiomes biomes) {
    active().store.set_biomes(pos, std::move(biomes));
}

BlockState StrictWorld::load_block(BlockPos pos) {
    const BlockPos section{pos.x >> 4, pos.y >> 4, pos.z >> 4};
    auto& lv = active();
    auto& entry = lv.recent_sections[(section.x & 1) << 2 | (section.y & 1) << 1 | (section.z & 1)];
    if (!entry.view.palette || entry.section != section) {
#ifdef CIRCUIT_BENCH_RESOURCES
        if (auto* r = bench::Resources::active) r->request({dimension(), contracts::chunk_of(pos)}, r->reads);
#endif
        const auto view = lv.store.section(pos);
        if (!view) return BlockState::unloaded_sentinel();
        entry = {section, *view};
    }
    point_cursor(pos, entry.view);
    return entry.view.at(contracts::section_local_index(pos));
}

void StrictWorld::write_block(BlockPos pos, BlockState state) {
#ifdef CIRCUIT_BENCH_RESOURCES
    if (auto* r = bench::Resources::active) r->request({dimension(), contracts::chunk_of(pos)}, r->writes);
#endif
    const auto before = block(pos);
    if (before.is_unloaded()) throw std::logic_error("strict: write to unloaded block");
    active().store.write(pos, state, [this] { drop_sections(); });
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
bool StrictWorld::spawn_light_ready(ChunkPos pos) const {
    const auto& source = light_source(dimension());
    const auto& lv = active();
    if (!lv.loaded.contains(pos)) return false;
    if (!lv.coverage_changed) return true;
    const auto previous = [&](ChunkPos p) { return source.loaded(p); };
    const auto loaded = [&](ChunkPos p) { return lv.loaded.contains(p); };
    return gameplay::spawning::has_spawn_light(pos, previous, loaded);
}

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

bool StrictWorld::section_may_hold(ChunkPos chunk, std::int32_t section, std::uint32_t first, std::uint32_t last) {
    return active().store.holds(chunk_origin(chunk, world().min_y + section * 16), first, last);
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
    if (result) {
        touching(*result);
        active().store.touch(owner(*result));
    }
    return result;
}

void StrictWorld::create_block_entity(BlockPos pos, BlockType kind) {
    auto& lv = active();
    if (lv.next_block_entity == UINT64_MAX) throw std::overflow_error("strict: block entity order exhausted");
    remove_block_entity(pos);
    auto& data = lv.store.ensure_payload(chunk_of(pos));
    BlockEntity be{kind, lv.next_block_entity++, std::vector<contracts::ItemStack>(gameplay::container_size(kind)),
                   BlockEntity::initial_cooldown(kind, bundle())};
    auto& entry = data.block_entities.emplace_back(pos, std::make_unique<BlockEntity>(std::move(be)));
    if (data.by_position) data.by_position->emplace(pos, entry.second.get());
    lv.block_order_stale = true;
    lv.update_activity(chunk_of(pos));
}

void StrictWorld::remove_block_entity(BlockPos pos) {
    auto& lv = active();
    const auto c = chunk_of(pos);
    if (auto* data = lv.store.payload(c)) {
        const auto it = std::ranges::find(data->block_entities, pos, [](const auto& entry) { return entry.first; });
        if (it == data->block_entities.end()) return;
        // A command or scheduled tick can remove a hopper before the
        // chunk stage replays its visit from the previous turn.
        const auto& be = *it->second;
        if (live_columns && phase < Phase::chunks && gameplay::ColumnAccess::ticked_hopper(be, previous.time) &&
            lv.block_entity_columns.contains(c))
            lv.hopper_visits.emplace_back(be.order, pos);
        lv.store.touch(c);
        if (data->by_position) data->by_position->erase(pos);
        data->block_entities.erase(it);
        lv.block_order_stale = true;
        lv.update_activity(c);
    }
}

void StrictLevel::index_body(const Entity& e, bool add) {
    if (add && gameplay::creature_size(e) > 1.f) scaled_bodies = true;
    if (!gameplay::detail::wide_kind(e, true)) return;
    auto& count = e.kind == gameplay::EntityKind::ender_dragon ? dragons : wide_bodies;
    if (add) ++count;
    else --count;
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

namespace {
// Stop when the visitor has enough matches. Callers needing entity order
// collect and sort the IDs before applying any effects.
template<class Visit>
void visit_cells(StrictLevel& lv, BlockPos low, BlockPos high, Visit visit) {
    // The cell of a body is within the bounds exactly when its position is
    // between the outer faces of the cells. A crowd asks this for every pair.
    const double west = low.x, east = high.x + 1., north = low.z, south = high.z + 1., floor = low.y, roof = high.y + 1.;
    const auto collect = [&](const Entity& e) {
        const auto& p = e.position;
        return p.x >= west && p.x < east && p.z >= north && p.z < south && p.y >= floor && p.y < roof && !e.returns && visit(e);
    };
    // A column holds the entities above and below it. Look into those the
    // box covers, unless it covers more columns than there are entities.
    const auto from = chunk_of(low), to = chunk_of(high);
    const auto width = std::int64_t{to.x} - from.x + 1, depth = std::int64_t{to.z} - from.z + 1;
    if (width <= 0 || depth <= 0) return;
    if (width * depth <= static_cast<std::int64_t>(lv.by_id.size())) {
        for (int x = from.x; x <= to.x; ++x)
            for (int z = from.z; z <= to.z; ++z)
                if (lv.store.generation({x, z}))
                    if (const auto* data = lv.store.payload({x, z}))
                        for (const auto& e : data->entities) if (collect(*e)) return;
    } else if (lv.loaded.size() < lv.by_id.size()) {
        // Population censuses cover the entire level. Include border
        // columns, but avoid probing the owner of every suspended entity.
        for (const auto& [pos, levels] : lv.loaded)
            if (pos.x >= from.x && pos.x <= to.x && pos.z >= from.z && pos.z <= to.z)
                if (const auto* data = lv.store.payload(pos))
                    for (const auto& e : data->entities) if (collect(*e)) return;
    } else {
        for (const auto& [id, e] : lv.by_id)
            if (lv.store.generation(owner(*e)) && collect(*e)) return;
    }
}
} // namespace

std::size_t StrictWorld::count_in_cells(BlockPos low, BlockPos high, std::size_t limit,
                                        const std::function<bool(const Entity&)>& matches) {
    if (!limit) return 0;
    std::size_t count{};
    visit_cells(active(), low, high, [&](const Entity& e) { return matches(e) && ++count == limit; });
    return count;
}

std::vector<EntityId> StrictWorld::entities_in_cells(BlockPos low, BlockPos high) {
    if (low == high) return entities_in_cell(low);
    std::vector<EntityId> result;
    visit_cells(active(), low, high, [&](const Entity& e) {
        result.push_back(e.id);
        return false;
    });
    std::ranges::sort(result);
    return result;
}

std::vector<EntityId> StrictWorld::warden_listeners(BlockPos low, BlockPos high) {
    return active().in_cells(active().wardens, low, high);
}

std::vector<EntityId> StrictWorld::villagers_in_cells(BlockPos low, BlockPos high) {
    return active().in_cells(active().villagers, low, high);
}

std::vector<EntityId> StrictLevel::in_cells(const std::set<EntityId>& ids, BlockPos low, BlockPos high) const {
    std::vector<EntityId> result;
    for (const auto id : ids) {
        const auto* e = find(id);
        if (!e) continue;
        const auto p = block_of(e->position);
        if (p.x >= low.x && p.x <= high.x && p.y >= low.y && p.y <= high.y && p.z >= low.z && p.z <= high.z)
            result.push_back(id);
    }
    return result;
}

std::vector<EntityId> StrictWorld::boats_in_cells(BlockPos low, BlockPos high) {
    std::vector<EntityId> result;
    const auto& level = active();
    if (level.boats.empty()) return result;
    const auto from = chunk_of(low), to = chunk_of(high);
    for (int x = from.x; x <= to.x; ++x)
        for (int z = from.z; z <= to.z; ++z)
            if (const auto it = level.boats.find({x, z}); it != level.boats.end())
                std::ranges::copy(level.in_cells(it->second, low, high), std::back_inserter(result));
    std::ranges::sort(result);
    return result;
}

void StrictLevel::drop_boat(ChunkPos pos, EntityId id) {
    const auto it = boats.find(pos);
    if (it != boats.end() && it->second.erase(id) && it->second.empty()) boats.erase(it);
}

const char* StrictLevel::enlist(const Entity& e) {
    if (auto* list = listed(e.kind)) list->insert(e.id);
    if (e.kind == gameplay::EntityKind::boat) boats[owner(e)].insert(e.id);
    if (e.kind == gameplay::EntityKind::ender_pearl) pearls.insert(e.id);
    if (e.kind == gameplay::EntityKind::fishing_bobber && !lines.emplace(e.fishing().owner, e.id).second)
        return "duplicate fishing line";
    if (gameplay::indexed_actor(e) && e.uuid != entity::Uuid{} && !shooters.emplace(e.uuid, e.id).second)
        return "duplicate shooter identity";
    return nullptr;
}

EntityId StrictWorld::spawn_entity(const Entity& prototype) {
    const auto id = enter_entity(prototype, false);
    born(id);
    return id;
}

EntityId StrictWorld::enter_entity(const Entity& prototype, bool returning) {
    if (header.next_entity_id == UINT64_MAX) throw std::overflow_error("strict: entity ids exhausted");
    auto& lv = active();
    const auto c = owner(prototype);
    auto& entries = lv.store.entities(c);
    auto& e = *entries.emplace_back(std::make_unique<Entity>(prototype));
    e.assign_spawn_id({header.next_entity_id});
    gameplay::detail::order_mob(lv.players, lv.section_occupants(), e, e.position, true);
    if (identities && !returning) e.uuid = identities->birth(e.id);
    appearances.emplace(std::pair{dimension(), e.id}, e);
    ++header.next_entity_id;
    lv.by_id.emplace(e.id, &e);
    if (const auto* taken = lv.enlist(e)) throw std::logic_error(std::string("strict: ") + taken);
    lv.index_body(e, true);
    lv.update_activity(c);
    return e.id;
}

void StrictWorld::relocate_entity(EntityId id, contracts::Vec3 position) {
    auto& lv = active();
    auto* e = lv.by_id.at(id);
    touching(*e);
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
        if (e->kind == gameplay::EntityKind::boat) {
            lv.drop_boat(from, id);
            lv.boats[to].insert(id);
        }
        lv.update_activity(from);
        lv.update_activity(to);
    }
    lv.store.touch(to);
    position.y = gameplay::entity_height(world(), position.y, e->rocket_ascent());
    gameplay::detail::order_mob(lv.players, lv.section_occupants(), *e, position);
    if (bundle().rules->id == contracts::portal_rules)
        gameplay::detail::change_section(*e, position, header.next_entity_id, header.time, section_turns);
    e->position = position;
}

void StrictWorld::remove_entity(EntityId id) {
    detach_entity(id, true);
}

void StrictWorld::detach_entity(EntityId id, bool release_uuid) {
    if (release_uuid) gameplay::detail::walls::removed(*this, id);
    gameplay::detail::boats::removed(*this, id);
    auto& lv = active();
    lv.forget_entity(id);
    auto node = lv.by_id.extract(id);
    if (!node) return;
    if (release_uuid) {
        const auto uuid = node.mapped()->uuid;
        if (identities) identities->remove(uuid);
        if (scoreboard.forget_entity(uuid)) {
            const auto preceding = score_updates.size() + boss_updates.size() +
                                   storage_updates.size() + placement_updates.size();
            score_releases.emplace_back(preceding, uuid);
        }
    }
    lv.index_body(*node.mapped(), false);
    if (auto* list = lv.listed(node.mapped()->kind)) list->erase(id);
    if (node.mapped()->kind == gameplay::EntityKind::boat) lv.drop_boat(owner(*node.mapped()), id);
    if (node.mapped()->kind == gameplay::EntityKind::ender_pearl) lv.pearls.erase(id);
    if (node.mapped()->kind == gameplay::EntityKind::fishing_bobber)
        lv.lines.erase(node.mapped()->fishing().owner);
    if (gameplay::indexed_actor(*node.mapped())) lv.shooters.erase(node.mapped()->uuid);
    const auto c = owner(*node.mapped());
    auto& entries = lv.store.entities(c);
    std::erase_if(entries, [id](const auto& e) { return e->id == id; });
    lv.update_activity(c);
}

const PlayerInventory* StrictWorld::peek_player(PlayerKey key) { return inventories.find(key); }

PlayerInventory& StrictWorld::player(PlayerKey key) {
    touching(key, inventories.find(key));
    PlayerInventory fresh;
    fresh.player = key;
    return inventories.obtain(key, std::move(fresh));
}

const MapData* StrictWorld::peek_map(std::int32_t id) { return maps.find(id); }

void StrictWorld::track_frame(std::int32_t id, gameplay::MapFrame frame, bool remove) {
    const auto* chart = maps.find(id);
    if (!chart || chart->dimension != dimension()) return;
    // A frame reports itself again and again. Borrow the map, which copies
    // it, only for a report that says something new.
    const auto at = std::ranges::find(chart->frames, frame.pos, &gameplay::MapFrame::pos);
    const bool known = at != chart->frames.end();
    if (remove ? !known : !chart->tracking_position || (known ? *at == frame : !chart->room_for_marker())) return;
    maps.edit(id)->track_frame(frame, remove);
}

MapData* StrictWorld::map(std::int32_t id) {
    if (phase != Phase::commands) throw std::logic_error("strict: map edit outside commands");
    return maps.edit(id);
}

std::vector<std::int32_t> StrictWorld::held_maps() {
    if (phase != Phase::commands) throw std::logic_error("strict: map enumeration outside commands");
    std::vector<std::int32_t> ids;
    for (const auto& [id, data] : maps)
        if (!data.holders.empty()) ids.push_back(id);
    return ids;
}

std::int32_t StrictWorld::add_map(MapData data) {
    if (header.last_map_id == INT32_MAX) throw std::overflow_error("strict: map ids exhausted");
    data.id = ++header.last_map_id;
    const auto id = data.id;
    (void)maps.obtain(id, std::move(data));
    return header.last_map_id;
}

gameplay::player::Stance StrictWorld::player_pose(PlayerKey key) const {
    return pending ? pending->poses.get(key).pose.id() : gameplay::player::Stance{};
}

std::optional<std::uint8_t> StrictWorld::raised_shield(PlayerKey key) const {
    return pending ? pending->poses.get(key).guard : std::nullopt;
}

void StrictWorld::disable_guard(PlayerKey key) {
    if (pending) pending->poses.disable_guard(key);
}

bool StrictWorld::transport_player(const contracts::PlayerTransport& move, DimensionId target) {
    if (!pending || block_effects.transports.size() >= 4096 ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(target))) return false;
    const auto* inv = peek_player(move.player);
    if (!inv || !inv->avatar) return false;
    const auto source = inv->avatar->dimension;
    auto& old = level(source);
    auto& next = level(target);
    auto player = old.players.find(move.player);
    if (player == old.players.end() || (source != target && next.players.contains(move.player))) return false;
    const auto from = player->second.position;
    const auto active_level = dimension();
    enter(source);
    const bool ok = gameplay::apply_transport(*this, move, target, pending->poses, pending->hands);
    enter(active_level);
    if (!ok) return false;
    if (move.mode == contracts::PlayerTransport::Mode::teleport) {
        if (source != target) {
            auto arrival = next.players.insert(old.players.extract(player));
            if (!arrival.inserted) throw std::logic_error("duplicate command arrival");
            player = arrival.position;
            old.random_order.reset();
        }
        gameplay::detail::move_presence(next.players, next.section_occupants(), player->second,
                                        move.position, source != target);
        next.random_order.reset();
        next.last_active = now();
    }
    block_effects.transports.push_back({move, from, source, target});
    return true;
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
    gameplay::detail::move_presence(next.players, next.section_occupants(), it->second, to, *source != dest);
    next.random_order.reset();
    next.last_active = header.time;
    gameplay::detail::arrive_by_pearl(*this, key, to, id);
    return true;
}

void StrictWorld::spectator_status(PlayerKey key, bool spectator) {
    auto& lv = active();
    auto& presence = lv.players.at(key);
    if (presence.spectator != spectator) {
        presence.spectator = spectator;
        lv.random_order.reset();
    }
}

void StrictWorld::relocate_player(PlayerKey key, contracts::Vec3 to) {
    auto& lv = active();
    if (auto it = lv.players.find(key); it != lv.players.end()) {
        gameplay::detail::move_presence(lv.players, lv.section_occupants(), it->second, to);
        lv.random_order.reset();
    }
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

// Every body in a crowd asks this in each tick, so nothing far away is copied.
std::vector<Presence> StrictWorld::presences_between(contracts::Vec3 low, contracts::Vec3 high) {
    std::vector<Presence> result;
    for (const auto& [key, p] : active().players)
        if (lies_between(p.position, low, high)) result.push_back(p);
    return result;
}

std::vector<BlockPos> StrictWorld::lightning_rods(ChunkPos low, ChunkPos high) const {
    return active().store.lightning_rods(low, high);
}

std::vector<BlockPos> StrictWorld::village_sites(ChunkPos low, ChunkPos high) const {
    return active().store.find_blocks(low, high, gameplay::detail::village::point_of_interest);
}

std::optional<std::int32_t> StrictWorld::column_top(std::int32_t x, std::int32_t z) {
#ifdef CIRCUIT_BENCH_RESOURCES
    if (auto* r = bench::Resources::active) r->request({dimension(), contracts::chunk_of({x, 0, z})}, r->reads);
#endif
    return active().store.column_top(x, z);
}

gameplay::RandomSequence& StrictWorld::random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) {
    auto& streams = sequence_level().sequences;
    auto it = streams.find(id);
    if (it == streams.end())
        it = streams.emplace(id, gameplay::RandomSequence::create(sequence_seed, hash, header.sequence_settings)).first;
    return it->second;
}

} // namespace circuit::runtime::detail
