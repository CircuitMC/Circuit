// SPDX-License-Identifier: AGPL-3.0-only
#include "editor_tick.hpp"
#include <circuit/contracts/sign_event.hpp>
#include "internal.hpp"
#include "raid.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/world_generator.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace circuit::gameplay::editor_cell {
namespace {
using contracts::Direction;
using contracts::ErrorCode;
using contracts::TraceKind;
using contracts::editor::Action;
using contracts::editor::Answer;
using contracts::editor::Mode;
using contracts::editor::Record;
using contracts::editor::Structure;
using contracts::editor::Template;
using contracts::editor::TemplateHandle;

constexpr std::array<Direction, 6> sides{Direction::west, Direction::east, Direction::north, Direction::south, Direction::down, Direction::up};

struct CellHash {
    std::size_t operator()(BlockPos p) const noexcept {
        auto h = static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) * 0x9E3779B97F4A7C15ULL;
        h = (h ^ static_cast<std::uint32_t>(p.y)) * 0xBF58476D1CE4E5B9ULL;
        return static_cast<std::size_t>((h ^ static_cast<std::uint32_t>(p.z)) * 0x94D049BB133111EBULL >> 7);
    }
};

Record cell(RuleContext& ctx, BlockPos pos) {
    const auto* be = ctx.peek_block_entity(pos);
    return be ? be->editor : Record{};
}

bool is_void(BlockState state) {
    static const auto block = registry::find_block("1.21.8", "structure_void");
    return state.is(BlockType::other) && block && registry::block_of(state.registry_state()) == *block;
}

// The state of a block that takes the water it is put into.
BlockState soaked(BlockState state) {
    const auto raw = physics::registry_state_of(state);
    const auto block = raw ? registry::block_of(*raw) : std::nullopt;
    if (!block) return state;
    auto properties = registry::properties(*raw);
    for (auto& [key, value] : properties) {
        if (key != "waterlogged" || value == "true") continue;
        value = "true";
        const auto next = registry::state_of(*block, properties);
        if (!next) return state;
        return physics::modeled_state_of(*next).value_or(BlockState::registered(*next));
    }
    return state;
}

struct Write {
    BlockPos pos;
    BlockState state;
    const BlockEntity* contents{};
};

// Replaces a block without any reaction. The contents of the old one are
// lost, as nothing drops from a block that a structure replaces.
bool overwrite(RuleContext& ctx, const Write& w) {
    const auto before = ctx.block(w.pos);
    if (before.is_unloaded()) return false;
    const bool holds = ctx.peek_block_entity(w.pos) != nullptr;
    if (before == w.state && !holds && !w.contents) return false;
    if (holds) ctx.remove_block_entity(w.pos);
    if (before != w.state) {
        ctx.write_block(w.pos, w.state);
        ctx.record(TraceKind::block_changed, w.pos, before.raw(), w.state.raw());
    }
    detail::create_contents(ctx, w.pos, w.state);
    if (w.contents && ctx.available_block_entity_order()) {
        if (!ctx.peek_block_entity(w.pos)) ctx.create_block_entity(w.pos, w.contents->kind);
        auto& live = *ctx.block_entity(w.pos);
        const auto order = live.order;
        live = *w.contents;
        live.order = order;
    }
    // A client learns of the new contents even when the block is the same.
    if (before == w.state && kind(w.state) != Kind::none) ctx.record(TraceKind::editor_update, w.pos, w.state.raw());
    return true;
}

// Lets the written blocks and their surroundings settle: first the shapes
// across the faces of the whole, then each block's shape and its neighbors.
void settle(RuleContext& ctx, const std::vector<BlockPos>& cells) {
    const std::unordered_set<BlockPos, CellHash> inside(cells.begin(), cells.end());
    for (const auto pos : cells)
        for (const auto d : sides) {
            const auto other = pos.relative(d);
            if (inside.contains(other)) continue;
            detail::notify_shape(ctx, pos, other);
            detail::notify_shape(ctx, other, pos);
        }
    for (const auto pos : cells) {
        for (const auto d : sides) if (inside.contains(pos.relative(d))) detail::notify_shape(ctx, pos, pos.relative(d));
        detail::notify_neighbors(ctx, pos);
    }
}

TemplateHandle find(RuleContext& ctx, std::string_view name) {
    if (const auto* library = ctx.templates()) if (auto known = library->find(name)) return known;
    return ctx.template_host() ? ctx.template_host()->find(name) : nullptr;
}

// The button also writes a file. Redstone keeps the structure in the memory of
// the world alone, under any name.
bool save(RuleContext& ctx, BlockPos pos, const Structure& s, bool file) {
    auto* library = ctx.templates();
    if (s.name.empty() || !library || (file && !library->writable(s.name))) return false;
    auto made = collect(ctx, {pos.x + s.offset.x, pos.y + s.offset.y, pos.z + s.offset.z}, s.size, !s.ignore_entities);
    if (!made) return false;
    const auto value = std::make_shared<const Template>(std::move(*made));
    if (!library->store(s.name, value)) return false;
    if (file) ctx.structure_saved(s.name, value);
    return true;
}

void load(RuleContext& ctx, BlockPos pos, const Structure& s, const Template& t) {
    build(ctx, t, {.pose = {{pos.x + s.offset.x, pos.y + s.offset.y, pos.z + s.offset.z}, s.mirror, s.rotation},
                   .integrity = s.integrity, .seed = s.seed, .actors = !s.ignore_entities, .strict = s.strict});
}

// The box between the corner blocks of this name, without the corners. With
// one corner the block itself is the other.
bool scan(RuleContext& ctx, BlockPos pos, Structure& s) {
    constexpr std::int32_t reach = 80;
    const auto& shape = ctx.world();
    std::optional<BlockPos> low, high;
    std::size_t count{};
    for (const auto at : ctx.editor_cells({pos.x - reach, shape.min_y, pos.z - reach},
                                          {pos.x + reach, shape.min_y + shape.height - 1, pos.z + reach})) {
        const auto record = cell(ctx, at);
        const auto* corner = record.structure();
        if (!corner || corner->mode != Mode::corner || corner->name != s.name) continue;
        ++count;
        if (!low) low = high = at;
        low = {std::min(low->x, at.x), std::min(low->y, at.y), std::min(low->z, at.z)};
        high = {std::max(high->x, at.x), std::max(high->y, at.y), std::max(high->z, at.z)};
    }
    if (!count) return false;
    if (count == 1) {
        low = {std::min(low->x, pos.x), std::min(low->y, pos.y), std::min(low->z, pos.z)};
        high = {std::max(high->x, pos.x), std::max(high->y, pos.y), std::max(high->z, pos.z)};
    }
    const BlockPos size{high->x - low->x - 1, high->y - low->y - 1, high->z - low->z - 1};
    if (size.x < 1 || size.y < 1 || size.z < 1) return false;
    s.offset = {low->x - pos.x + 1, low->y - pos.y + 1, low->z - pos.z + 1};
    s.size = size;
    return true;
}

void store(RuleContext& ctx, BlockPos pos, Structure value) {
    Record next(std::move(value));
    if (auto* be = ctx.block_entity(pos); be && be->editor.structure()) be->editor = std::move(next);
}

void generate(RuleContext& ctx, BlockPos pos, BlockState state, const contracts::editor::Jigsaw& jigsaw, const contracts::EditEditor& edit) {
    const auto* generator = ctx.generator();
    if (!generator || edit.levels <= 0) return;
    const GenerationWindow window{
        [&](contracts::ChunkPos chunk) { return ctx.chunk_generation(chunk).has_value(); },
        [&](BlockPos p) { return ctx.block(p); }, [&](BlockPos p) { return ctx.biome_at(p); }, ctx.sky().day_time};
    const JigsawRequest request{.pool = jigsaw.pool, .target = jigsaw.target, .depth = edit.levels,
                                .pos = pos.relative(front(state)), .keep_jigsaws = edit.keep_jigsaws};
    const auto made = ctx.random_draws([&](LevelRandom& random) { return generator->jigsaw(ctx.dimension(), request, window, random); });
    if (made) apply_generated(ctx, *made);
}
} // namespace

bool rewrite(RuleContext& ctx, BlockPos pos, BlockEntity contents) {
    const auto state = ctx.block(pos);
    auto* live = ctx.block_entity(pos);
    const bool text = live && live->sign && contents.sign;
    if (!live || live->kind != contents.kind || (!text && !is_container(live->kind) && live->kind != BlockType::beacon && !is_decorated_pot(state))) return false;
    contents.order = live->order;
    *live = std::move(contents);
    if (text) ctx.record(TraceKind::sign_text, pos, contracts::sign_event::payload(state.raw(), true));
    else detail::container_changed(ctx, pos);
    return true;
}

void apply_generated(RuleContext& ctx, const GeneratedPlacement& made) {
    std::vector<BlockPos> cells;
    for (const auto& b : made.blocks)
        if (overwrite(ctx, {b.pos, b.state, b.object.get()})) cells.push_back(b.pos);
    settle(ctx, cells);
    for (const auto& turn : made.turns) {
        const auto live = ctx.block(turn.pos);
        if (live.is_unloaded() || live.is_air()) continue;
        if (!turn.delay) detail::notify_single(ctx, turn.pos, turn.pos);
        else detail::schedule(ctx, turn.fluid ? TickList::fluid : TickList::block, turn.pos, live.type(), static_cast<std::uint32_t>(std::max(0, *turn.delay)), 0);
    }
    if (!made.residents.empty() && ctx.can_spawn_linked(static_cast<unsigned>(made.residents.size())))
        for (const auto& e : made.residents) detail::record_spawn(ctx, ctx.spawn_entity(*e), *e);
}

std::optional<Template> collect(RuleContext& ctx, BlockPos low, BlockPos size, bool actors) {
    Template out;
    out.size = size;
    const auto volume = static_cast<std::uint64_t>(size.x) * static_cast<std::uint64_t>(size.y) * static_cast<std::uint64_t>(size.z);
    if (size.x < 0 || size.y < 0 || size.z < 0 || volume > Template::max_cells) return {};
    std::unordered_map<std::uint32_t, std::uint16_t> index;
    std::array<std::vector<std::pair<BlockPos, BlockState>>, 3> groups;
    const auto* host = ctx.template_host();
    for (std::int32_t y = 0; y < size.y; ++y)
        for (std::int32_t x = 0; x < size.x; ++x)
            for (std::int32_t z = 0; z < size.z; ++z) {
                const BlockPos at{low.x + x, low.y + y, low.z + z};
                auto state = ctx.block(at);
                if (state.is_unloaded()) {
                    // Above and below the world there is nothing but air.
                    if (!ctx.chunk_generation(contracts::chunk_of(at))) return {};
                    state = blocks::air();
                }
                if (is_void(state)) continue;
                const auto raw = physics::registry_state_of(state);
                const bool holds = ctx.peek_block_entity(at) || (raw && !registry::block_entity_type(*raw).empty());
                const bool whole = raw && registry::collision(*raw) == registry::Collision::full;
                groups[holds ? 2u : whole ? 0u : 1u].emplace_back(BlockPos{x, y, z}, state);
            }
    // Stop as soon as the saved contents alone cannot fit. valid() also
    // accounts for the cells, the palette and the entity records below.
    auto remaining = Template::max_bytes;
    auto& palette = out.palettes.emplace_back();
    for (std::size_t g = 0; g < 3; ++g)
        for (const auto& [at, state] : groups[g]) {
            const auto [it, fresh] = index.try_emplace(state.raw(), static_cast<std::uint16_t>(palette.size()));
            if (fresh) palette.push_back(state.raw());
            Template::Cell c{static_cast<std::uint16_t>(at.x), static_cast<std::uint16_t>(at.y), static_cast<std::uint16_t>(at.z), it->second, 0};
            if (g == 2 && host) {
                static const BlockEntity plain{.kind = BlockType::other, .slots = {}};
                const auto* live = ctx.peek_block_entity({low.x + at.x, low.y + at.y, low.z + at.z});
                auto blob = host->save(state, live ? *live : plain);
                if (!blob.empty()) {
                    if (blob.bytes().size() > remaining) return {};
                    remaining -= blob.bytes().size();
                    out.data.push_back(std::move(blob));
                    c.data = static_cast<std::uint32_t>(out.data.size());
                }
            }
            out.cells.push_back(c);
        }
    if (actors && host && size.x && size.y && size.z) {
        for (const auto id : ctx.entities_in_cells(low, {low.x + size.x - 1, low.y + size.y - 1, low.z + size.z - 1})) {
            const auto* e = ctx.peek_entity(id);
            // A rider is part of what it rides.
            if (!e || ctx.vehicle_of(id).value) continue;
            const std::array<const Entity*, 1> group{e};
            auto blob = host->save(ctx.dimension(), group);
            if (blob.empty()) continue;
            if (out.actors.size() >= Template::max_actors || blob.bytes().size() > remaining) return {};
            remaining -= blob.bytes().size();
            const auto home = e->kind == EntityKind::item_frame || e->kind == EntityKind::painting ? e->wall().object.cell : contracts::block_of(e->position);
            out.actors.push_back({{e->position.x - low.x, e->position.y - low.y, e->position.z - low.z},
                                  {home.x - low.x, home.y - low.y, home.z - low.z}, std::move(blob)});
        }
    }
    if (!out.valid()) return {};
    return out;
}

void build(RuleContext& ctx, const Template& t, const Placing& p) {
    auto seed = p.seed;
    if (!seed && (p.integrity < 1 || t.palettes.size() > 1))
        seed = ctx.random_draws([](LevelRandom& r) {
            const std::uint64_t high = static_cast<std::uint32_t>(r.next_int());
            return static_cast<std::int64_t>(high << 32 | static_cast<std::uint32_t>(r.next_int()));
        });
    LevelRandom random(seed);
    const auto choice = t.palettes.empty() ? 0 : random.next_int(static_cast<std::int32_t>(t.palettes.size()));
    std::vector<BlockState> states;
    if (!t.palettes.empty())
        for (const auto raw : t.palettes[static_cast<std::size_t>(choice)])
            states.push_back(turned(BlockState::decode(raw).value(), p.pose.mirror, p.pose.rotation));
    const auto* host = ctx.template_host();
    std::vector<BlockPos> cells;
    cells.reserve(t.cells.size());
    for (const auto& c : t.cells) {
        if (p.integrity < 1 && !(random.next_float() <= p.integrity)) continue;
        const auto at = turned(BlockPos{c.x, c.y, c.z}, p.pose.mirror, p.pose.rotation);
        const BlockPos pos{p.pose.origin.x + at.x, p.pose.origin.y + at.y, p.pose.origin.z + at.z};
        const auto before = ctx.block(pos);
        if (before.is_unloaded()) continue;
        auto state = states[c.state];
        if (p.soaks && before.is(BlockType::water) && before.level() == 0) state = soaked(state);
        std::optional<BlockEntity> contents;
        if (c.data && host) contents = host->contents(state, t.data[c.data - 1]);
        if (overwrite(ctx, {pos, state, contents ? &*contents : nullptr})) cells.push_back(pos);
    }
    if (!p.strict) settle(ctx, cells);
    if (!p.actors || !host) return;
    for (const auto& a : t.actors) {
        const auto e = host->actor(ctx.dimension(), a, p.pose, ctx.now());
        if (!e || !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(e->position))) || !ctx.can_spawn_linked(1)) continue;
        detail::raids::spawn_saved(ctx, *e);
    }
}

Plan place(RuleContext& ctx, const contracts::SetBlock& c, BlockState state, bool* changed) {
    if (ctx.bundle().rules->id != contracts::portal_rules || kind(state) == Kind::none || c.spawner || c.program || c.trial ||
        c.treasure || c.hive || c.heart || (c.editor && (!c.command_placement || !c.editor.valid() || !matches(state, c.editor))))
        return std::unexpected(ErrorCode::invalid_block_state);
    const auto old = ctx.block(c.pos);
    const auto* previous = same_block(old, state) ? ctx.peek_block_entity(c.pos) : nullptr;
    if (previous && !previous->editor) return std::unexpected(ErrorCode::unsupported);
    if (!previous && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
    if (previous && old == state && (!c.editor || previous->editor == c.editor)) return [] {};
    return [&ctx, pos = c.pos, state, fields = c.editor, changed] {
        const bool placed = set_block(ctx, pos, state);
        if (ctx.block(pos) != state) return;
        if (!ctx.peek_block_entity(pos)) detail::create_contents(ctx, pos, state);
        auto& live = ctx.block_entity(pos)->editor;
        if (fields) live = fields;
        else if (!matches(state, live)) {
            // The property changed alone; the fields follow it.
            auto s = *live.structure();
            s.mode = mode(state);
            live = Record(std::move(s));
        }
        if (!placed) ctx.record(TraceKind::editor_update, pos, state.raw());
        if (changed) *changed = true;
    };
}

void placed_by(RuleContext& ctx, BlockPos pos, contracts::PlayerKey player) {
    const auto record = cell(ctx, pos);
    const auto* person = ctx.peek_player(player);
    if (!record.structure() || !person) return;
    auto s = *record.structure();
    s.author = person->profile.command_name;
    store(ctx, pos, std::move(s));
}

void neighbor(RuleContext& ctx, BlockPos pos, BlockState state) {
    if (kind(state) != Kind::structure) return;
    const auto record = cell(ctx, pos);
    if (!record.structure()) return;
    auto s = *record.structure();
    const bool powered = received_power(ctx, pos) != 0;
    if (powered == s.powered) return;
    s.powered = powered;
    store(ctx, pos, s);
    if (!powered) return;
    if (s.mode == Mode::save) save(ctx, pos, s, false);
    if (s.mode != Mode::load || s.name.empty()) return;
    if (const auto t = find(ctx, s.name)) load(ctx, pos, s, *t);
}

Plan edit(RuleContext& ctx, const contracts::EditEditor& edit) {
    if (!edit.valid() || ctx.bundle().rules->id != contracts::portal_rules) return std::unexpected(ErrorCode::not_usable);
    const auto* person = ctx.peek_player(edit.player);
    if (!person || !person->avatar || !ctx.presence_of(edit.player) || person->avatar->dimension != ctx.dimension() ||
        person->avatar->living.dead || person->avatar->game_mode != 1)
        return std::unexpected(ErrorCode::not_usable);
    if (!ctx.chunk_generation(contracts::chunk_of(edit.pos))) return std::unexpected(ErrorCode::unloaded_chunk);
    const auto state = ctx.block(edit.pos);
    const auto before = cell(ctx, edit.pos);
    if (!before) return std::unexpected(ErrorCode::not_usable);
    if (edit.action == Action::generate) {
        if (!before.jigsaw()) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, edit, state, jigsaw = *before.jigsaw()] { generate(ctx, edit.pos, state, jigsaw, edit); };
    }
    if (const auto* fields = edit.cell.jigsaw()) {
        if (!before.jigsaw()) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, pos = edit.pos, state, next = Record(*fields)] {
            ctx.block_entity(pos)->editor = next;
            ctx.record(TraceKind::editor_update, pos, state.raw());
        };
    }
    if (!before.structure()) return std::unexpected(ErrorCode::not_usable);
    auto next = *edit.cell.structure();
    next.author = before.structure()->author;
    next.powered = before.structure()->powered;
    if (ctx.bundle().protocol == 769) next.strict = false;
    return [&ctx, pos = edit.pos, action = edit.action, actor = edit.player,
            offered = edit.offered, next = std::move(next)]() mutable {
        const auto state = with_mode(next.mode);
        // The fields change with the block, so nothing reads one without the other.
        ctx.block_entity(pos)->editor = Record(next);
        if (ctx.block(pos) != state) set_block(ctx, pos, state);
        if (ctx.block(pos) != state || !cell(ctx, pos).structure()) return;
        auto answer = Answer::none;
        TemplateHandle ready;
        next = *cell(ctx, pos).structure();
        if (next.name.empty()) answer = Answer::invalid_name;
        else if (action == Action::save) {
            answer = next.mode == Mode::save && save(ctx, pos, next, true) ? Answer::save_success : Answer::save_failure;
        } else if (action == Action::scan) {
            answer = next.mode == Mode::save && scan(ctx, pos, next) ? Answer::scan_success : Answer::scan_failure;
            if (answer == Answer::scan_success) store(ctx, pos, next);
        } else if (action == Action::load) {
            auto* library = ctx.templates();
            if (offered && library && !library->find(next.name)) library->store(next.name, offered);
            const auto t = next.mode == Mode::load ? find(ctx, next.name) : nullptr;
            if (!t) answer = Answer::load_missing;
            else {
                if (!t->author.empty()) next.author = t->author;
                if (next.size == t->size) { answer = Answer::load_success; ready = t; }
                else { answer = Answer::load_prepare; next.size = t->size; }
                store(ctx, pos, next);
            }
        }
        if (answer != Answer::none) ctx.record(TraceKind::editor_answer, pos, static_cast<std::uint64_t>(answer), actor.hi, actor.lo);
        ctx.record(TraceKind::editor_update, pos, state.raw());
        if (ready) load(ctx, pos, next, *ready);
    };
}
} // namespace circuit::gameplay::editor_cell
