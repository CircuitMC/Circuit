// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/decorated_pot.hpp>
#include "internal.hpp"
#include "body_candidates.hpp"
#include "cart.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include "jukebox_use.hpp"
#include "sensor.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>

namespace circuit::gameplay::detail {
namespace {
using contracts::pack_stack;
using blocks::ChestType;
constexpr std::uint8_t hopper_cooldown = 8;

// A container slot holds at most 64 of an item, and no more than the item stacks.
std::uint8_t slot_limit(const ItemStack& s) { return std::min(contracts::max_stack_size, items::max_stack(s)); }

// Chests pair with chests of their kind (a trapped chest with a trapped chest).
bool paired(BlockState a, BlockState b) {
    if (!a.is(BlockType::chest) || !b.is(BlockType::chest) || a.facing() != b.facing() || a.variant() != b.variant()) return false;
    const auto ta = static_cast<ChestType>(a.level()), tb = static_cast<ChestType>(b.level());
    return (ta == ChestType::left && tb == ChestType::right) || (ta == ChestType::right && tb == ChestType::left);
}

// At most two halves, even for a chest spanning a column boundary.
struct Parts {
    std::array<BlockPos, 2> cells{};
    std::size_t count{};

    auto begin() const { return cells.begin(); }
    auto end() const { return begin() + count; }
    BlockPos operator[](std::size_t i) const { return cells[i]; }
};

Parts ordered_parts(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (ctx.bundle().rules->id == contracts::portal_rules && is_decorated_pot(s)) {
        const auto* be = ctx.peek_block_entity(pos);
        if (be && be->pot_sherds) return {{pos}, 1};
        return {};
    }
    if (!is_container(s.type())) return {};
    if (const auto d = chest_partner(s)) {
        const auto other = pos.relative(*d);
        if (paired(s, ctx.block(other))) {
            // The right half's slots come first (observed in target-version traces).
            if (static_cast<ChestType>(s.level()) == ChestType::right) return {{pos, other}, 2};
            return {{other, pos}, 2};
        }
    }
    return {{pos}, 1};
}

// One container seen through its parts in combined slot order; a furnace
// through the face an item comes in or goes out by (`face`), which picks
// its slots.
struct Inventory {
    Parts parts;
    std::array<const BlockEntity*, 2> entities{};
    std::span<BlockEntity> local;
    std::optional<Direction> face;
    bool is_hopper = false;
    bool furnace = false;
    bool crafter = false;
    bool brewing = false;
    bool shulker = false;
    bool bookshelf = false;
    bool jukebox = false;
    RuleContext* context = nullptr;
    const GameData* data = nullptr;

    // Keep a private transfer buffer just for a moving container.
    // No block lookup may treat the rail as a container or dirty it.
    EntityId mobile{};
    std::unique_ptr<BlockEntity> buffer;

    static Inventory vehicle(RuleContext& ctx, const Entity& e) {
        Inventory inv;
        inv.context = &ctx;
        inv.data = ctx.data();
        inv.mobile = e.id;
        inv.parts = {{contracts::block_of(e.position)}, 1};
        inv.buffer = std::make_unique<BlockEntity>();
        inv.buffer->slots = cart::unseal(ctx, e)->slots;
        inv.entities[0] = inv.buffer.get();
        inv.local = {inv.buffer.get(), 1};
        return inv;
    }
    static Inventory passing(RuleContext& ctx, BlockPos pos, EntityId exclude = {}) {
        if (ctx.bundle().rules->id != contracts::portal_rules || !in_world(ctx.world(), pos) ||
            ctx.block(pos).is_unloaded()) return {};
        const auto area = physics::Aabb{0, 0, 0, 1, 1, 1}.move(pos.x, pos.y, pos.z);
        std::vector<EntityId> options;
        for (const auto id : fixed_bodies_intersecting(ctx, area)) {
            if (id == exclude) continue;
            const auto* e = ctx.peek_entity(id);
            if (e && cart::inventory(*e)) options.push_back(id);
        }
        if (options.empty()) return {};
        // Even a single one is drawn (carts_at_work).
        const auto n = ctx.random_int(static_cast<int>(options.size()));
        return vehicle(ctx, *ctx.peek_entity(options[n]));
    }

    static Inventory open(RuleContext& ctx, BlockPos pos, BlockState state, std::optional<Direction> face) {
        Inventory inv;
        if (ctx.bundle().rules->id == contracts::portal_rules && jukebox_record(state)) {
            const auto* be = ctx.peek_block_entity(pos);
            if (!be || !be->jukebox_ticks) return {};
            inv.jukebox = true;
            inv.parts = {{pos}, 1};
            inv.entities[0] = be;
        } else {
            inv.parts = ordered_parts(ctx, pos, state);
            for (std::size_t i = 0; i < inv.parts.count; ++i) {
                const auto p = inv.parts[i];
                const auto* be = ctx.peek_block_entity(p);
                if (!be) return {};
                if (be->loot) open_bonus(ctx, p);
                inv.entities[i] = be;
            }
        }
        inv.face = face;
        inv.is_hopper = state.is(BlockType::hopper);
        inv.furnace = state.is(BlockType::furnace);
        inv.crafter = state.is(BlockType::crafter);
        inv.brewing = state.is(BlockType::brewing_stand);
        inv.shulker = state.is(BlockType::shulker_box);
        inv.bookshelf = state.is(BlockType::chiseled_bookshelf);
        inv.context = &ctx;
        inv.data = ctx.data();
        return inv;
    }
    static Inventory hopper(RuleContext& ctx, BlockPos pos, BlockEntity& self) {
        if (self.loot) open_bonus(ctx, pos);
        Inventory inv;
        inv.is_hopper = true;
        inv.parts = {{pos}, 1};
        inv.entities[0] = &self;
        inv.local = {&self, 1};
        inv.context = &ctx;
        inv.data = ctx.data();
        return inv;
    }
    [[nodiscard]] bool valid() const { return parts.count != 0; }
    // Opening an inventory to try a transfer need not dirty either half.
    // Hoppers, vehicle buffers and private crafting previews supply writable parts.
    BlockEntity& edit(std::size_t i) const {
        if (!local.empty()) return local[i];
        return *context->block_entity(parts[i]);
    }
    // The slots of part `i` in the order items go in or out.
    [[nodiscard]] auto slots(std::size_t i) const {
        std::span<const std::size_t> order;
        if (furnace) order = furnace_slots(face.value_or(Direction::up));
        if (brewing) order = brewing_slots(face.value_or(Direction::up));
        const auto count = order.empty() ? entities[i]->slots.size() : order.size();
        return std::views::iota(std::size_t{}, count) |
               std::views::transform([order](std::size_t j) { return order.empty() ? j : order[j]; });
    }
    // First (part, slot), in combined order, that accepts one more item of
    // the kind of `stack` (same item, damage and components).
    [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>> insert_slot(const ItemStack& stack) const {
        for (std::size_t i = 0; i < parts.count; ++i)
            for (const auto j : slots(i)) {
                const auto& s = entities[i]->slots[j];
                if (furnace && !furnace_accepts(*entities[i], j, stack)) continue;
                if (crafter && !crafter_accepts(*entities[i], j, stack)) continue;
                if (brewing && !brewing_accepts(data, *entities[i], j, stack)) continue;
                if (shulker && is_shulker_box_item(stack.item)) continue;
                if (jukebox && (!s.empty() || !music::accepts(*context, stack))) continue;
                // A chiseled bookshelf takes a book into an empty slot only.
                if (bookshelf && (!s.empty() || !is_bookshelf_book(*context, stack.item))) continue;
                if (s.empty() || (s.same_kind(stack) && s.count < slot_limit(s))) return std::pair{i, j};
            }
        return std::nullopt;
    }
    // Whether an item may go out of part `i`'s slot `j`.
    [[nodiscard]] bool gives(std::size_t j, const ItemStack& stack) const {
        if (jukebox) return !entities.front()->playing();
        if (brewing) return brewing_gives(j, stack);
        return !furnace || furnace_gives(j, stack, face.value_or(Direction::down));
    }
    // A furnace's input set anew starts its cooking over; a chiseled
    // bookshelf shows its slots and remembers the slot touched.
    void set_into(RuleContext& ctx, std::size_t i, std::size_t j, const ItemStack& before) const {
        if (jukebox) music::changed(ctx, parts[i]);
        if (furnace && j == 0) furnace_input_set(ctx, parts[i], before);
        if (bookshelf) bookshelf_slot_changed(ctx, parts[i], j);
    }
    void taken_from(RuleContext& ctx, std::size_t i, std::size_t j) const {
        if (jukebox) music::changed(ctx, parts[i]);
        if (bookshelf) bookshelf_slot_changed(ctx, parts[i], j);
    }
    void record(RuleContext& ctx, std::size_t i, std::size_t j,
                const ItemStack& before, const ItemStack& after) const {
        if (mobile.value) cart::changed(ctx, mobile, parts[0], j, before, after);
        else ctx.record(TraceKind::inventory_changed, parts[i], j, pack_stack(before), pack_stack(after));
    }
    void changed(RuleContext& ctx) const {
        if (mobile.value) {
            auto& record = ctx.entity(mobile)->vehicle_load();
            auto data = *record;
            data.slots = buffer->slots;
            record = CartRecord(std::move(data));
            return;
        }
        for (const auto p : parts) container_changed(ctx, p);
    }
};

// Adds one item of the kind of `kind` to `s` (empty, or of that kind).
void add_one(ItemStack& s, const ItemStack& kind) {
    if (s.empty()) {
        s = kind;
        s.count = 1;
    } else {
        s.count = static_cast<std::uint8_t>(s.count + 1);
    }
}

void take_one(ItemStack& s) {
    s.count = static_cast<std::uint8_t>(s.count - 1);
    if (s.count == 0) s = {};
}

bool all_empty(const BlockEntity& be) {
    return std::ranges::all_of(be.slots, [](const ItemStack& s) { return s.empty(); });
}

bool empty_hopper(const Inventory& to) {
    return to.is_hopper && all_empty(*to.entities[0]);
}

// Moves one item from `from` to `to`, trying source slots in combined order.
// A hopper that receives into an empty inventory waits 8 game ticks before it
// moves the item on, or 7 when it already ticked in this tick before the
// pushing hopper (hopper_chained): either way it passes the item on 8 ticks later.
bool transfer_one(RuleContext& ctx, const Inventory& from, const Inventory& to, bool from_hopper = false) {
    const bool receiving_hopper = empty_hopper(to);
    for (std::size_t i = 0; i < from.parts.count; ++i)
        for (const auto j : from.slots(i)) {
            const auto& stack = from.entities[i]->slots[j];
            if (stack.empty() || !from.gives(j, stack)) continue;
            const auto target = to.insert_slot(stack);
            if (!target) continue;
            auto& source = from.edit(i).slots[j];
            auto& receiver = to.edit(target->first);
            auto& destination = receiver.slots[target->second];
            const auto before_from = source, before_to = destination;
            take_one(source);
            add_one(destination, before_from);
            from.record(ctx, i, j, before_from, source);
            from.taken_from(ctx, i, j);
            to.record(ctx, target->first, target->second, before_to, destination);
            to.set_into(ctx, target->first, target->second, before_to);
            if (receiving_hopper)
                receiver.cooldown = static_cast<std::uint8_t>(hopper_cooldown - (from_hopper && receiver.ticked >= ctx.now() ? 1 : 0));
            from.changed(ctx);
            to.changed(ctx);
            return true;
        }
    return false;
}

// The first item of the hopper's that a composter in front takes (through
// its top; composters_items).
bool compost_one(RuleContext& ctx, const Inventory& from, BlockPos composter, Direction face) {
    for (std::size_t i = 0; i < from.parts.count; ++i)
        for (const auto j : from.slots(i)) {
            auto& source = from.edit(i).slots[j];
            if (source.empty() || face != Direction::up || !composter_takes(ctx.block(composter), source)) continue;
            const auto before = source;
            take_one(source);
            ctx.record(TraceKind::inventory_changed, from.parts[i], j, pack_stack(before), pack_stack(source));
            const auto level = ctx.block(composter).level();
            compost(ctx, composter, before);
            if (ctx.block(composter).level() != level) vibration::block(ctx, vibration::Event::block_change, composter); // sensor_works
            from.changed(ctx);
            return true;
        }
    return false;
}

// A ready composter's bone meal into the hopper below it, emptying it.
bool take_bone_meal(RuleContext& ctx, const Inventory& to, BlockPos composter) {
    const ItemStack meal{items::bone_meal, 1};
    const auto target = to.insert_slot(meal);
    if (!target) return false;
    auto& slot = to.edit(target->first).slots[target->second];
    const auto before = slot;
    add_one(slot, meal);
    to.record(ctx, target->first, target->second, before, slot);
    empty_composter(ctx, composter);
    to.changed(ctx);
    return true;
}

// Moves what fits of an item entity into a container, one item at a time.
// Return whether this intake ends the scan and starts the cooldown. Under
// player rules a partial intake leaves the hopper ready for another drop.
bool take_entity(RuleContext& ctx, const Inventory& self, EntityId id) {
    auto* e = ctx.entity(id);
    if (!e || e->kind != EntityKind::item || e->item().stack.empty()) return false;
    const auto before = e->item().stack;
    bool moved = false;
    while (!e->item().stack.empty()) {
        const auto target = self.insert_slot(e->item().stack);
        if (!target) break;
        auto& slot = self.edit(target->first).slots[target->second];
        const auto slot_before = slot;
        add_one(slot, e->item().stack);
        take_one(e->item().stack);
        self.record(ctx, target->first, target->second, slot_before, slot);
        moved = true;
    }
    if (!moved) return false;
    const auto where = contracts::block_of(e->position);
    const bool whole = e->item().stack.empty();
    if (whole) {
        ctx.record(TraceKind::entity_removed, where, id.value, static_cast<std::uint64_t>(RemovalReason::picked_up));
        ctx.remove_entity(id);
    } else {
        ctx.record(TraceKind::entity_stack_changed, where, id.value, pack_stack(before), pack_stack(e->item().stack));
    }
    self.changed(ctx);
    return whole || !contracts::has_player_rules(ctx.bundle().rules->id);
}

// The space a hopper collects items from: the cell above it and its bowl,
// whose floor is 11/16 up (both official servers: items overlapping the cell
// above by 0.025 are taken, 0.005 beside it not; items rest in the bowl at
// 11/16).
constexpr double bowl_floor = 11.0 / 16.0, bowl_wall = 2.0 / 16.0;
bool reaches_hopper(BlockPos pos, const physics::Aabb& box) {
    const double x = pos.x, y = pos.y, z = pos.z;
    const physics::Aabb above{x, y + 1.0, z, x + 1.0, y + 2.0, z + 1.0};
    const physics::Aabb bowl{x + bowl_wall, y + bowl_floor, z + bowl_wall, x + 1.0 - bowl_wall, y + 1.0, z + 1.0 - bowl_wall};
    return box.intersects(above) || box.intersects(bowl);
}

// Visit drops in entity order until an intake starts the cooldown.
bool pick_up(RuleContext& ctx, const Inventory& self, BlockPos pos) {
    const double x = pos.x, y = pos.y, z = pos.z;
    const physics::Aabb area{x, y + bowl_floor, z, x + 1.0, y + 2.0, z + 1.0};
    for (const auto id : fixed_bodies_intersecting(ctx, area)) {
        const auto* e = ctx.peek_entity(id);
        if (e->kind != EntityKind::item || !reaches_hopper(pos, entity_box(*e))) continue;
        if (take_entity(ctx, self, id)) return true;
    }
    return false;
}
} // namespace

std::vector<BlockPos> container_parts(RuleContext& ctx, BlockPos pos) {
    const auto parts = ordered_parts(ctx, pos, ctx.block(pos));
    return {parts.begin(), parts.end()};
}

// Fullness as the target version computes it, in single precision: the sum of
// each slot's count over its limit, divided by the number of slots; 0 when
// empty, else 1 + floor(14 * fullness).
std::uint8_t container_signal(RuleContext& ctx, BlockPos pos, BlockState state) {
    // A crafter's: its slots that hold something or are disabled.
    if (state.is(BlockType::crafter)) {
        const auto* be = ctx.peek_block_entity(pos);
        std::uint8_t n = 0;
        for (std::size_t k = 0; be && k < be->slots.size(); ++k)
            if (!be->slots[k].empty() || (be->disabled >> k & 1)) ++n;
        return n;
    }
    float fullness = 0.0f;
    std::size_t slots = 0;
    for (const auto p : ordered_parts(ctx, pos, state)) {
        const auto* be = ctx.peek_block_entity(p);
        if (!be) continue;
        if (be->loot) open_bonus(ctx, p);
        slots += be->slots.size();
        for (const auto& s : be->slots)
            if (!s.empty()) fullness += static_cast<float>(s.count) / static_cast<float>(slot_limit(s));
    }
    if (slots == 0) return 0;
    fullness /= static_cast<float>(slots);
    if (fullness <= 0.0f) return 0;
    return static_cast<std::uint8_t>(static_cast<int>(std::floor(fullness * 14.0f)) + 1);
}

void check_chest(RuleContext& ctx, BlockPos pos) {
    const auto s = ctx.block(pos);
    if (!s.is(BlockType::chest)) return;
    if (const auto d = chest_partner(s)) {
        const auto partner_pos = pos.relative(*d);
        const auto partner = ctx.block(partner_pos);
        if (paired(s, partner)) return;
        if (partner.is(BlockType::chest) && partner.facing() == s.facing() && partner.variant() == s.variant()
            && static_cast<ChestType>(partner.level()) == ChestType::single) {
            // A new half claims a single chest of the same facing as its partner.
            const auto type = static_cast<ChestType>(s.level()) == ChestType::left ? ChestType::right : ChestType::left;
            set_block_quiet(ctx, partner_pos, partner.with_level(static_cast<std::uint8_t>(type)));
            return;
        }
        // A half whose partner is gone becomes a single chest.
        set_block_quiet(ctx, pos, s.with_level(static_cast<std::uint8_t>(ChestType::single)));
        return;
    }
    // A single chest next to a half that points at it completes the pair.
    for (auto dir : {contracts::clockwise(s.facing()), contracts::counter_clockwise(s.facing())}) {
        const auto n = ctx.block(pos.relative(dir));
        if (!n.is(BlockType::chest) || n.facing() != s.facing() || n.variant() != s.variant() || chest_partner(n) != contracts::opposite(dir))
            continue;
        const auto type = dir == contracts::clockwise(s.facing()) ? ChestType::left : ChestType::right;
        set_block_quiet(ctx, pos, s.with_level(static_cast<std::uint8_t>(type)));
        return;
    }
}

// Placement of a player's chest (documented behavior of the target version,
// checked with the client harness against the official server):
// - Sneaking and clicking the side of a single chest whose facing is
//   perpendicular to the clicked face joins that chest, taking its facing.
// - Otherwise, without sneaking, the chest joins a single chest of the same
//   facing beside it, clockwise first (seen from above), so it becomes the left
//   half; else counter-clockwise, as the right half.
// The partner turns into the other half through the shape update (check_chest).
BlockState placed_chest(RuleContext& ctx, BlockPos pos, BlockState placed, Direction face, bool sneaking) {
    auto facing = placed.facing();
    auto type = ChestType::single;
    const auto single_facing = [&](Direction d) -> std::optional<Direction> {
        const auto n = ctx.block(pos.relative(d));
        if (n.is(BlockType::chest) && n.variant() == placed.variant() && static_cast<ChestType>(n.level()) == ChestType::single) return n.facing();
        return std::nullopt;
    };
    if (sneaking && contracts::is_horizontal(face)) {
        const auto toward = contracts::opposite(face);
        if (const auto f = single_facing(toward); f && *f != face && *f != toward) {
            facing = *f;
            type = contracts::counter_clockwise(*f) == toward ? ChestType::right : ChestType::left;
        }
    }
    if (type == ChestType::single && !sneaking) {
        if (single_facing(contracts::clockwise(facing)) == facing) type = ChestType::left;
        else if (single_facing(contracts::counter_clockwise(facing)) == facing) type = ChestType::right;
    }
    return blocks::chest(facing, type, placed.variant() == 1);
}

void check_hopper(RuleContext& ctx, BlockPos pos) {
    const auto s = ctx.block(pos);
    if (!s.is(BlockType::hopper)) return;
    const bool enabled = !has_neighbor_signal(ctx, pos);
    if (enabled != s.flag()) set_block_quiet(ctx, pos, s.with_flag(enabled));
}

std::uint8_t cart::fullness(const CartData& c) {
    if (c.slots.empty()) return 0;
    float amount = 0.f;
    for (const auto& item : c.slots)
        if (!item.empty()) amount += static_cast<float>(item.count) / slot_limit(item);
    if (amount <= 0.f) return 0;
    return static_cast<std::uint8_t>(1 + std::min(14, static_cast<int>(amount / static_cast<float>(c.slots.size()) * 14.f)));
}

std::int32_t cart::detector(RuleContext& ctx, BlockPos pos) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.block(pos).flag()) return 0;
    const auto area = physics::Aabb{.2, 0, .2, .8, .8, .8}.move(pos.x, pos.y, pos.z);
    // A command cart takes precedence over the first inventory cart,
    // even if the command did not succeed.
    EntityId first{};
    for (auto id : entities_intersecting(ctx, area)) {
        const auto* e = ctx.peek_entity(id);
        if (!e || e->kind != EntityKind::minecart) continue;
        const auto& load = e->minecart().load;
        if (load.type() == CartType::command)
            return std::max(0, std::get<contracts::CommandCart>(load->device).program->success);
        if (!first.value && inventory(*e)) first = id;
    }
    if (!first.value) return 0;
    return fullness(*unseal(ctx, *ctx.peek_entity(first)));
}

std::optional<bool> cart::accept(RuleContext& ctx, BlockPos pos, const ItemStack& item) {
    const auto dst = Inventory::passing(ctx, pos);
    if (!dst.valid()) return std::nullopt;
    const auto target = dst.insert_slot(item);
    if (!target) return false;
    auto& slot = dst.buffer->slots[target->second];
    const auto before = slot;
    add_one(slot, item);
    dst.record(ctx, 0, target->second, before, slot);
    dst.changed(ctx);
    return true;
}

void cart::collect(RuleContext& ctx, const Entity& e) {
    const auto& load = *e.minecart().load;
    if (load.disabled || std::ranges::none_of(load.slots, [](const ItemStack& slot) {
            return slot.empty() || slot.count < slot_limit(slot);
        })) return;
    const auto p = e.position;
    const auto above = contracts::block_of({p.x, p.y + 1, p.z});
    const auto block = ctx.block(above);
    const bool composter = block.is(BlockType::composter);
    auto src = Inventory::open(ctx, above, block, Direction::down);
    if (!composter && !src.valid()) src = Inventory::passing(ctx, above, e.id);
    // The upper box is one block wide and reaches two blocks above
    // the feet. At axle height the cart sweeps a wider second box.
    const auto sweep = entity_box(e).inflate(.25, 0, .25);
    const physics::Aabb upper{p.x - .5, p.y, p.z - .5, p.x + .5, p.y + 2., p.z + .5};
    std::optional<Inventory> buffer;
    const auto self = [&]() -> const Inventory& {
        if (!buffer) buffer.emplace(Inventory::vehicle(ctx, e));
        return *buffer;
    };
    if (composter && composter_ready(block) && take_bone_meal(ctx, self(), above)) return;
    if (src.valid() && transfer_one(ctx, src, self())) return;
    const bool high = !composter && !src.valid() && !is_solid(block) && !block.is_unloaded();
    const auto area = high ? physics::Aabb{sweep.min_x, sweep.min_y, sweep.min_z, sweep.max_x,
                                            upper.max_y, sweep.max_z} : sweep;
    const auto nearby = entities_intersecting(ctx, area);
    const auto collect_box = [&](const physics::Aabb& box) {
        for (auto id : nearby) {
            const auto* item = ctx.peek_entity(id);
            if (item && item->kind == EntityKind::item && box.intersects(entity_box(*item)) &&
                take_entity(ctx, self(), id)) return true;
        }
        return false;
    };
    if (!high || !collect_box(upper)) collect_box(sweep);
}

void tick_hopper(RuleContext& ctx, BlockPos pos, BlockState s) {
    auto* self_entity = ctx.block_entity(pos);
    if (!self_entity) return;
    self_entity->ticked = ctx.now();
    // Consume the initial state even when disabled. A ready hopper may transfer immediately.
    if (self_entity->cooldown > 0 && --self_entity->cooldown > 0) return;
    self_entity->cooldown = 0;
    if (!s.flag()) return;
    const auto self = Inventory::hopper(ctx, pos, *self_entity);
    bool moved = false;
    const auto front_pos = pos.relative(s.facing());
    const auto front = ctx.block(front_pos);
    if (front.is(BlockType::composter)) moved = compost_one(ctx, self, front_pos, contracts::opposite(s.facing()));
    else if (!front.is(BlockType::chest) || !all_empty(*self_entity)) {
        auto target = Inventory::open(ctx, front_pos, front, contracts::opposite(s.facing()));
        if (!target.valid() && !all_empty(*self_entity)) target = Inventory::passing(ctx, front_pos);
        if (target.valid()) moved = transfer_one(ctx, self, target, true);
    }
    const auto above_pos = pos.relative(Direction::up);
    const auto above = ctx.block(above_pos);
    // A composter above gives its bone meal when it is ready; the hopper takes
    // no items through it.
    if (above.is(BlockType::chest) && std::ranges::none_of(self_entity->slots, [](const auto& slot) {
            return slot.empty() || slot.count < slot_limit(slot);
        })) {
        // A full hopper cannot pull and leaves a sealed source untouched.
    } else if (above.is(BlockType::composter)) {
        if (composter_ready(above)) moved = take_bone_meal(ctx, self, above_pos) || moved;
    } else if (is_container(above.type()) ||
               (ctx.bundle().rules->id == contracts::portal_rules && (jukebox_record(above) || is_decorated_pot(above)))) {
        if (const auto source = Inventory::open(ctx, above_pos, above, Direction::down); source.valid())
            moved = transfer_one(ctx, source, self) || moved;
    } else if (!above.is_unloaded() && !is_solid(above)) {
        if (const auto source = Inventory::passing(ctx, above_pos); source.valid())
            moved = transfer_one(ctx, source, self) || moved;
        else moved = pick_up(ctx, self, pos) || moved;
    }
    if (moved) self_entity->cooldown = hopper_cooldown;
}

bool insert_one(RuleContext& ctx, BlockPos pos, const ItemStack& stack, std::optional<Direction> face) {
    const auto to = Inventory::open(ctx, pos, ctx.block(pos), face);
    if (!to.valid() || stack.empty()) return false;
    const auto target = to.insert_slot(stack);
    if (!target) return false;
    const bool receiving_hopper = empty_hopper(to);
    auto& receiver = to.edit(target->first);
    auto& slot = receiver.slots[target->second];
    const auto before = slot;
    add_one(slot, stack);
    to.record(ctx, target->first, target->second, before, slot);
    to.set_into(ctx, target->first, target->second, before);
    if (receiving_hopper) receiver.cooldown = hopper_cooldown;
    to.changed(ctx);
    return true;
}

namespace {
ItemStack fill_slots(const Inventory& to, ItemStack stack, RuleContext* publish) {
    while (!stack.empty()) {
        const auto target = to.insert_slot(stack);
        if (!target) break;
        auto& slot = to.edit(target->first).slots[target->second];
        const auto before = slot;
        // A chiseled bookshelf's slots hold one book each.
        const int room = to.bookshelf || to.jukebox ? 1 : slot.empty() ? slot_limit(stack) : slot_limit(slot) - slot.count;
        const int n = std::min<int>(room, stack.count);
        if (slot.empty()) {
            slot = stack;
            slot.count = static_cast<std::uint8_t>(n);
        } else {
            slot.count = static_cast<std::uint8_t>(slot.count + n);
        }
        stack.count = static_cast<std::uint8_t>(stack.count - n);
        if (stack.count == 0) stack = {};
        if (publish) {
            to.record(*publish, target->first, target->second, before, slot);
            to.set_into(*publish, target->first, target->second, before);
        }
    }
    return stack;
}
} // namespace

bool can_deliver_craft(RuleContext& ctx, BlockPos pos, Direction face, const ItemStack& result,
                       std::span<const ItemStack> remainders) {
    const auto all = 1u + static_cast<unsigned>(remainders.size());
    if (ctx.final_ids() && ctx.can_spawn_linked(all)) return true;
    // Only near exhaustion, count the stacks that would actually spill.
    // A composter takes one result item. The remainders cannot compost.
    const auto state = ctx.block(pos);
    if (state.is(BlockType::composter)) {
        if (face != Direction::up || result.count != 1 || !composter_takes(state, result)) return false;
        return remainders.empty() || (ctx.final_ids() && ctx.can_spawn_linked(all - 1));
    }
    // Never unseal a container to preview a delivery that may fail.
    for (const auto part : ordered_parts(ctx, pos, state))
        if (const auto* be = ctx.peek_block_entity(part); be && be->loot) return false;
    auto to = Inventory::open(ctx, pos, state, face);
    if (!to.valid()) return false;
    std::vector<BlockEntity> preview(to.parts.count);
    to.local = preview;
    for (std::size_t i = 0; i < preview.size(); ++i) {
        preview[i].slots = to.entities[i]->slots;
        preview[i].disabled = to.entities[i]->disabled;
        to.entities[i] = &preview[i];
    }
    unsigned drops = !fill_slots(to, result, nullptr).empty();
    for (const auto& stack : remainders) drops += !fill_slots(to, stack, nullptr).empty();
    return !drops || (ctx.final_ids() && ctx.can_spawn_linked(drops));
}

ItemStack insert_stack(RuleContext& ctx, BlockPos pos, ItemStack stack, std::optional<Direction> face) {
    const auto to = Inventory::open(ctx, pos, ctx.block(pos), face);
    if (!to.valid()) return stack;
    const bool receiving_hopper = empty_hopper(to);
    const auto count = stack.count;
    const auto left = fill_slots(to, std::move(stack), &ctx);
    if (left.count == count) return left;
    if (receiving_hopper) to.edit(0).cooldown = hopper_cooldown;
    to.changed(ctx);
    return left;
}

bool hopper_takes_item(RuleContext& ctx, BlockPos pos, EntityId item) {
    const auto s = ctx.block(pos);
    if (!s.is(BlockType::hopper) || !s.flag()) return false;
    auto* self_entity = ctx.block_entity(pos);
    if (!self_entity || self_entity->cooldown > 0) return false;
    const auto* e = ctx.peek_entity(item);
    if (!e || e->kind != EntityKind::item || !reaches_hopper(pos, entity_box(*e))) return false;
    const auto self = Inventory::hopper(ctx, pos, *self_entity);
    if (!self.valid() || !take_entity(ctx, self, item)) return false;
    self_entity->cooldown = hopper_cooldown;
    return ctx.peek_entity(item) == nullptr;
}

} // namespace circuit::gameplay::detail
