// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/rules.hpp>
#include <array>
#include <functional>
#include <optional>
#include <span>
#include <vector>

// Internal rule helpers shared by the mechanism files of the reference rules.
namespace circuit::gameplay::detail {
using contracts::Direction;

// Neighbor-update delivery order of the reference rules (unverified against
// the target version; see the compatibility table).
inline constexpr std::array<Direction, 6> update_order{
    Direction::west, Direction::east, Direction::down, Direction::up, Direction::north, Direction::south};
inline constexpr std::array<Direction, 4> spread_order{
    Direction::west, Direction::east, Direction::north, Direction::south};

// Neighbor updates to the six neighbors of `source` (except one direction),
// from the block `cause` (default: the block now at `source`).
void notify_neighbors(RuleContext& ctx, BlockPos source, std::optional<Direction> except = std::nullopt,
                      std::optional<BlockState> cause = std::nullopt);
// One neighbor update delivered to `target`.
void notify_single(RuleContext& ctx, BlockPos target, BlockPos from, std::optional<BlockState> cause = std::nullopt);
// One shape update delivered to `target`, as from its neighbor `from`.
void notify_shape(RuleContext& ctx, BlockPos target, BlockPos from);
// Shape updates to the six neighbors of `source` (west, east, north, south,
// down, up), queued like neighbor updates.
void notify_shapes(RuleContext& ctx, BlockPos source);
// The shape updates of a state change: dust's diagonal updates for its old
// shape, the six neighbors, then dust's diagonal updates for its new shape.
void shape_updates(RuleContext& ctx, BlockPos pos, BlockState prev, BlockState next);
// A state change that sends shape updates but no neighbor updates.
void set_block_quiet(RuleContext& ctx, BlockPos pos, BlockState state);
// Breaks a block: its drops, then air with full updates.
// `told`: the players near it see and hear it break. Not so where a caller
// tells them itself, or where no recording shows that they are told.
void destroy_block(RuleContext& ctx, BlockPos pos, bool told = true);
// Breaks a diode or dust that a shape update finds unsupported.
void break_loose(RuleContext& ctx, BlockPos pos);
// Output update of a diode-like component: its front block, then the front
// block's neighbors except the component itself.
void update_front(RuleContext& ctx, BlockPos pos, Direction output, std::optional<BlockState> cause = std::nullopt);
// Reactions to a state set at `pos` (every change, `previous` was there before)
// and to the removal of a block of another type.
void create_contents(RuleContext& ctx, BlockPos pos, BlockState written);
void on_placed(RuleContext& ctx, BlockPos pos, BlockState state, BlockState previous, bool by_player = false);
void on_removed(RuleContext& ctx, BlockPos pos, BlockState previous);
void on_neighbor_changed(RuleContext& ctx, BlockPos target, BlockPos from, BlockState cause);
void on_shape_changed(RuleContext& ctx, BlockPos target, BlockPos from);

// ---- power (power.cpp) ----
// Full opaque blocks of the registry: powered strongly by a source, they power
// dust and components next to them; powered by dust only, components only.
bool is_conductor(BlockState s) noexcept;
// Whether the face of `s` toward `face` is whole: dust rests on it and levers hang on it.
bool face_sturdy(BlockState s, Direction face) noexcept; // by the rules before v15 for honey
bool face_sturdy(const RuleContext& ctx, BlockState s, Direction face) noexcept;
// Whether water can stand in the block: air, water and the blocks flowing
// water washes away.
bool holds_water(BlockState s);
bool supports_dust(const RuleContext& ctx, BlockState below) noexcept;
bool supports_diode(const RuleContext& ctx, BlockState below) noexcept;
// Direction from a lever to the block it hangs on.
Direction lever_attachment(BlockState lever) noexcept;
// Direction from a lever, button or redstone torch to the block it stands or hangs on.
Direction attachment(BlockState s) noexcept;
// Whether dust, a diode, a lever, a button or a torch still has its support.
bool can_survive(RuleContext& ctx, BlockPos pos, BlockState s);
// Power the block at `pos` gives its neighbor in direction `toward`, and the
// strong power it gives the block it powers through (`direct`). With `wires`
// false, dust gives nothing: dust is not powered through blocks by dust.
std::int32_t emitted(RuleContext& ctx, BlockPos pos, BlockState s, Direction toward, bool wires);
std::int32_t direct(RuleContext& ctx, BlockPos pos, BlockState s, Direction toward, bool wires);
std::int32_t strong_into(RuleContext& ctx, BlockPos pos, bool wires);
// Power a component reads from the block at `from` in direction `toward`: what
// the block gives, or for a conductor what it receives strongly.
std::int32_t signal_from(RuleContext& ctx, BlockPos from, Direction toward, bool wires = true);
// Input of a diode from behind, reading dust there whatever its shape.
std::int32_t diode_input(RuleContext& ctx, BlockPos from, BlockState source, Direction toward);
std::uint8_t best_neighbor_signal(RuleContext& ctx, BlockPos pos, bool wires);
bool has_neighbor_signal(RuleContext& ctx, BlockPos pos);

// ---- players (placement.cpp) ----
// The block a player places with `item`, oriented by the player's facing and
// the clicked face; nullopt for items that place no block.
std::optional<BlockState> placed_by(std::uint16_t item, const contracts::PlayerUse& use);
// The item of a button's or a pressure plate's kind.
std::uint16_t button_item(BlockState s);
std::uint16_t plate_item(BlockState s);
// Building blocks without rules of their own (placement.cpp): the block an
// item places, if it is one; whether a slab click doubles the slab `s` (the
// clicked block, or the cell beside it); the state placed at `target`, if it
// can stay there.
std::optional<std::uint32_t> building_block(RuleContext& ctx, std::uint16_t item);
bool doubles_slab(std::uint32_t block, BlockState s, const contracts::PlayerUse& c, bool clicked);
// Whether placing `block` replaces the snow layer `s` (the clicked block, or
// the cell beside it): snow adds a layer to fewer than eight (when clicked, on
// its top face); any other block replaces a single layer (place_snow).
bool snow_replaced(std::uint32_t block, BlockState s, Direction face, bool clicked);
// A snow layer of one layer: any block a player places replaces it.
bool single_snow_layer(BlockState s);
std::optional<BlockState> placed_building(RuleContext& ctx, std::uint32_t block, const contracts::PlayerUse& c, BlockPos target);
std::optional<BlockState> item_placement(RuleContext& ctx, BlockState initial, const contracts::ComponentPatch& patch,
                                         bool empty_entity = false, contracts::apiary::Record* hive = nullptr);
// The other block a placed block brings: a tall flower's upper half above
// it, a bed's head ahead of its foot.
std::optional<std::pair<BlockPos, BlockState>> second_part(RuleContext& ctx, BlockState placed, BlockPos pos);
// Whether a block obstructs players standing in its cell.
bool has_collision(BlockState s);
// Records a player slot (contracts::player_slots: the cursor) after a change.
void record_slot(RuleContext& ctx, const PlayerInventory& inventory, std::uint8_t slot);
// Whether a slot still holds the stack that a planned write was computed from.
bool still_holds(RuleContext& ctx, const contracts::SlotRead& read);
// Records a sound played at a block's center (sound_played), at `pitch`,
// heard by the players near it but `except`, whose client plays it itself.
void play_sound(RuleContext& ctx, BlockPos pos, contracts::SoundEvent sound, float pitch = 1.0f, contracts::PlayerKey except = {});
// The same for the sound of block `s` (SoundEvent::block_placed and the
// others that a block names); silent under the older rule sets, as every
// sound after fire_charge_use.
void play_block_sound(RuleContext& ctx, BlockPos pos, contracts::SoundEvent sound, BlockState s, float pitch = 1.0f, contracts::PlayerKey except = {});
// A pitch between `low` and `high` that no draw of the rules decides.
float free_pitch(RuleContext& ctx, BlockPos pos, float low, float high);
// Adds a stack to a player's inventory in the target version's order for
// picked-up items; returns what does not fit.
ItemStack add_to_player(RuleContext& ctx, PlayerInventory& inv, ItemStack stack, std::uint8_t selected);
// The same without records, for a copy of an inventory.
ItemStack add_unrecorded(PlayerInventory& inv, ItemStack stack, std::uint8_t selected);
bool player_has_room(const PlayerInventory& inv, ItemStack stack, std::uint8_t selected);
// Container menus (menus.cpp).
contracts::Result<std::function<void()>> plan_click(RuleContext& ctx, const contracts::ContainerClick& c,
                                                  contracts::EntityId seller = {});
void check_merchant(RuleContext&, const PlayerInventory&, bool departure = false);
contracts::Result<std::function<void()>> plan_close(RuleContext& ctx, const contracts::CloseContainer& c);
contracts::Result<std::function<void()>> plan_button(RuleContext& ctx, const contracts::ContainerButton& c);
contracts::Result<std::function<void()>> plan_set_beacon(RuleContext& ctx, const contracts::SetBeacon& c);
contracts::Result<std::function<void()>> plan_slot_enabled(RuleContext& ctx, const contracts::SetSlotEnabled& c);
contracts::Result<std::function<void()>> plan_place_recipe(RuleContext& ctx, const contracts::PlaceRecipe& c);
contracts::Result<std::function<void()>> plan_death(RuleContext& ctx, const contracts::PlayerDeath& c);
// Sets the crafting result (slot 0) from the player's 2x2 grid (slots 1-4)
// and the data packs' recipes. Without data packs crafting is not modeled.
void update_crafting(RuleContext& ctx, PlayerInventory& inv);
// What a special recipe of the data packs makes of a grid's stacks (row by
// row; special_recipes.cpp): its kind, the stack, and the slot whose stack
// stays when it is taken (a banner copied), if any.
struct SpecialMade {
    recipes::Special::Kind kind{};
    std::string_view id;
    ItemStack result;
    std::optional<std::size_t> kept;
};
std::optional<SpecialMade> special_crafting(const GameData& data, std::span<const ItemStack> grid, const MapLookup& maps = {});
// A crafting grid's recipe: the first in id order among the data packs'
// recipes and the special ones (at most one of the two set). Both official
// servers make the special firework_rocket, not firework_rocket_simple, from
// paper and gunpowder (client/rocket_order). `placed`, a crafting table's
// placed recipe (PlayerInventory::table_recipe), comes first when it takes
// the grid (client/ns_place). Before v15 the recipes at the end of the list
// (GameData::late_crafting) make nothing.
struct GridRecipe {
    std::optional<recipes::Match> made;
    std::optional<SpecialMade> special;
};
GridRecipe grid_recipe(const GameData& data, const recipes::Grid& grid, std::int32_t placed, const MapLookup& maps, bool late);
// The context's maps as a lookup, for map extending (in a level's phases
// only for the region holding its random; see RuleContext::peek_map).
[[nodiscard]] std::optional<std::uint8_t> banner_block(BlockState state);
[[nodiscard]] std::optional<MapBanner> map_banner(RuleContext& ctx, contracts::BlockPos pos);
[[nodiscard]] bool can_pin(const MapData&, const MapBanner&);
void pin_banner(MapData&, MapBanner);

inline MapLookup map_lookup(RuleContext& ctx) {
    return [&ctx](std::int32_t id) { return ctx.peek_map(id); };
}

// ---- dust (redstone.cpp) ----
bool is_dot(BlockState s);
bool is_cross(BlockState s);
WireSide connecting_side(RuleContext& ctx, BlockPos pos, Direction d, bool open_above);
// The shape dust has from its neighbors now. A dot (`keep_dot`) stays a dot
// while nothing connects.
BlockState fresh_wire_shape(RuleContext& ctx, BlockPos pos, BlockState s, bool keep_dot);
void wire_shape_update(RuleContext& ctx, BlockPos pos, Direction from_side);
// Shape updates dust gives the dust diagonally above or below its connected sides.
void indirect_shapes(RuleContext& ctx, BlockPos pos, BlockState s);
void wire_placed(RuleContext& ctx, BlockPos pos);
void wire_removed(RuleContext& ctx, BlockPos pos, BlockState previous);
// A player's use: a cross becomes a dot and a dot a cross.
void toggle_wire(RuleContext& ctx, BlockPos pos, BlockState s);
bool schedule(RuleContext& ctx, TickList list, BlockPos pos, BlockType block, std::uint32_t delay, std::int8_t priority);
bool queue_block_event(RuleContext& ctx, const BlockEvent& event);

void update_wire(RuleContext& ctx, BlockPos pos, std::optional<Direction> entry = std::nullopt);
// True when the block in front of a repeater or comparator is another diode
// that does not face back into it.
bool feeds_diode(RuleContext& ctx, BlockPos pos, BlockState state);
bool repeater_input(RuleContext& ctx, BlockPos pos, BlockState s);
// A repeater is locked while a powered diode faces into either side.
bool repeater_locked_now(RuleContext& ctx, BlockPos pos, BlockState s);
void check_repeater(RuleContext& ctx, BlockPos pos);
void tick_repeater(RuleContext& ctx, BlockPos pos, BlockState state);
void repeater_shape_update(RuleContext& ctx, BlockPos pos, Direction from_side);
void check_lamp(RuleContext& ctx, BlockPos pos);
void tick_lamp(RuleContext& ctx, BlockPos pos, BlockState state);
void tick_observer(RuleContext& ctx, BlockPos pos, BlockState state);

// ---- redstone torches (torch.cpp) and buttons (button.cpp) ----
// The updates of every state a torch takes and of its removal: the
// neighbors of each of its neighbors.
void torch_updates(RuleContext& ctx, BlockPos pos, BlockState torch);
// Schedules the torch when its state disagrees with the power in its block.
void check_torch(RuleContext& ctx, BlockPos pos, BlockState s);
void tick_torch(RuleContext& ctx, BlockPos pos, BlockState s);
// A player or command uses the button.
void press_button(RuleContext& ctx, BlockPos pos, BlockState s, contracts::PlayerKey actor = {});
void tick_button(RuleContext& ctx, BlockPos pos, BlockState s);
void button_removed(RuleContext& ctx, BlockPos pos, BlockState previous);
// An entity whose box ends a move in the cell of a wooden button makes it
// check for arrows.
void entity_at_button(RuleContext& ctx, BlockPos pos, BlockState s);

// ---- pressure plates and target blocks (plate.cpp) ----
bool is_plate(BlockType t) noexcept;
std::uint8_t plate_output(BlockState s) noexcept;
void tick_plate(RuleContext& ctx, BlockPos pos, BlockState s);
void plate_removed(RuleContext& ctx, BlockPos pos, BlockState previous);
// An entity at the end of its move: the plates and buttons in the cells its
// box reaches react.
void entity_inside(RuleContext& ctx, const Entity& entity);
// A projectile hit the face along `axis` (0 x, 1 y, 2 z) of the block at
// `pos` at `at`: a target block gives a signal for 20 ticks after an arrow,
// 8 after another projectile.
// `shooter` is the player whose projectile it was, if any.
void target_hit(RuleContext& ctx, BlockPos pos, contracts::Vec3 at, int axis, bool arrow, EntityKind projectile,
                contracts::PlayerKey shooter);
void tick_target(RuleContext& ctx, BlockPos pos, BlockState s);

// ---- doors, trapdoors and fence gates (door.cpp) ----
// A neighbor update from `from`: opens or closes it to match the power.
void check_opening(RuleContext& ctx, BlockPos pos, BlockPos from);
// Used by hand by a player facing `player` (horizontal).
void use_opening(RuleContext& ctx, BlockPos pos, BlockState s, Direction player, contracts::PlayerKey actor);
// A shape update from `d`: a door half follows or loses its other half, a
// fence gate notices walls at its sides.
void opening_shape_update(RuleContext& ctx, BlockPos pos, Direction d);
// The state a player places at `pos`: powered and open where power reaches
// it, and a fence gate in a wall between walls.
BlockState placed_opening(RuleContext& ctx, BlockPos pos, BlockState s, const contracts::PlayerUse& use);
// The item of a door, trapdoor or fence gate, and the one an item places.
std::uint16_t opening_item(BlockState s);
std::optional<BlockState> placed_opening_by(std::uint16_t item, Direction face, Direction horizontal, bool upper);
// Registry data of the state a modeled block of several kinds stands for.
std::optional<registry::BlockInfo> modeled_info(BlockState s);

bool piston_powered(RuleContext& ctx, BlockPos pos, Direction facing);
void check_piston(RuleContext& ctx, BlockPos pos);
void run_piston_event(RuleContext& ctx, const BlockEvent& event, BlockState state);
// Spawns the items a destroyed block drops, around the block center with
// random offsets and velocities from the level random: what `tool` harvests
// (nothing for blocks that need a tool when none is given), `by_entity` when
// a player or an explosion's entity broke it (loot tables that need one).
void drop_items(RuleContext& ctx, BlockPos pos, BlockState destroyed, ItemStack tool = {}, bool by_entity = false);
// What a command breaks: stone gives its cobblestone, as in an explosion.
void drop_without_tool(RuleContext& ctx, BlockPos pos, BlockState destroyed);
void destroy_by_command(RuleContext& ctx, BlockPos pos);
// A table applies its own explosion tests. Only fixed drops need the
// explosion's fallback decay pass.
struct DestructionDrops {
    float radius{};
    bool handled{};
    bool keep_sealed{}; // TNT and command destruction (kept_data)
};
// The stacks a block drops (loot tables roll from their random sequences):
// what `tool` harvests, or, when it `exploded`, what it drops without a tool.
std::vector<ItemStack> block_drops(RuleContext& ctx, BlockPos pos, BlockState destroyed, const ItemStack& tool, bool exploded,
                                   bool by_entity = false, DestructionDrops* cause = nullptr);
// Spawns one stack as a block drop at `pos` (drawing its offset and velocity).
void pop_resource(RuleContext& ctx, BlockPos pos, ItemStack stack);
// Scatters a removed container's contents around its cell, as both target
// versions do, drawing from the level random for every slot, empty or not.
void drop_contents(RuleContext& ctx, BlockPos pos, const std::vector<ItemStack>& slots);
// An entity's own random (Entity::own_random: seeded with its id when first
// used, an item's after its two draws when it was made), and the state to
// keep after drawing from it.
LevelRandom own_random(const Entity& e);
void keep_random(Entity& e, const LevelRandom& r);
// A stream for what a new entity decides by its own random. It starts from
// the level's state and leaves that where it was, as both official servers'
// draw counts show for dispensed shots and rockets.
LevelRandom beside_level(RuleContext& ctx);
Vec3 projectile_velocity(LevelRandom&, float horizontal, float vertical, float speed, float lift = 0.f);
void projectile_sound(RuleContext&, contracts::TraceKind, EntityId, Vec3, float);
void arrow_impact_sound(RuleContext& ctx, const Entity& arrow, contracts::Vec3 at);
// A nonzero outward direction selects the launch hemisphere for a
// bottle on 1.21.8. The caller has checked the available identities.
void award_experience(RuleContext& ctx, contracts::Vec3 at, std::int32_t amount, contracts::Vec3 outward = {});
// The experience a block a player harvests gives (drops.cpp; drawn from the
// level random after its drops), dropped as orbs at its center.
void drop_experience(RuleContext& ctx, BlockPos pos, BlockState destroyed, const ItemStack& tool);
// Records a spawned entity: entity_spawned (b: its stack, c: its kind), then
// entity_spawn_position and entity_spawn_velocity with their exact values.
void record_spawn(RuleContext& ctx, EntityId id, const Entity& e);
// Only a direct player throw has a thrower. Death and automatic overflow use the default.
// Whether what a dying or leaving player drops falls to the ground here. It
// loads the column when nothing has yet: both official servers drop the things
// of a player who dies or leaves in the tick of a distant teleport where the
// teleport led (tools/probe items/stack_ownership).
bool holds_drops(RuleContext& ctx, contracts::Vec3 at);
void spawn_dropped(RuleContext& ctx, BlockPos cell, contracts::Vec3 position, contracts::Vec3 velocity, ItemStack stack,
                   std::uint16_t pickup_delay, contracts::PlayerKey thrower = {});
// The block at `p`, or the block a moving piston there carries once its move
// is complete (its shape by then).
BlockState as_settled(RuleContext& ctx, BlockPos p);
// What a block standing on or hanging from `p` finds there: a moved block at
// the end of its way is there already, and a base that draws its head in
// bears what an extended one does (both official servers; piston_tops).
BlockState bearing(RuleContext& ctx, BlockPos p);
// Whether a piston head still has its base (or the moving piston taking its place).
bool head_has_base(RuleContext& ctx, BlockPos pos, BlockState head);
// Block-entity tick of a moving piston: completes the move after two ticks.
void tick_moving_piston(RuleContext& ctx, BlockPos pos);

// ---- coral fans (coral.cpp) ----
bool coral_supported(RuleContext& ctx, BlockPos pos, BlockState s);
// A living fan placed, or a shape update from `d`: its death without water, or its fall.
void coral_placed(RuleContext& ctx, BlockPos pos, BlockState s);
void coral_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
void tick_coral(RuleContext& ctx, BlockPos pos, BlockState s);
// Whether a state holds water: waterlogged, or water itself, kelp, seagrass
// and bubble columns.
bool waterlogged(BlockState s);
bool holds_water_fluid(BlockState s);
// Blocks flowing water replaces, dropping their items (nature.cpp).
bool washed_away(BlockType t) noexcept;

// ---- rails (rail.cpp) ----
// A rail appeared (placed, set or moved in): its shape and its neighbors'.
void rail_placed(RuleContext& ctx, BlockPos pos, bool powered_item);
// A powered, activator or detector rail that turned where nothing bears it
// breaks: its neighbors have heard of the turn, a sign on it has not yet
// (rail_ends, random_cells_a).
void rail_turned(RuleContext& ctx, BlockPos pos, BlockState s);
// A neighbor update from a block `cause`.
void check_rail(RuleContext& ctx, BlockPos pos, BlockState cause);
void rail_removed(RuleContext& ctx, BlockPos pos, BlockState previous);
bool rail_supported(RuleContext& ctx, BlockPos pos);
std::uint16_t rail_item(BlockState s);
// An entity in a detector rail's cell: an unpowered one looks for minecarts.
void detector_entity_inside(RuleContext& ctx, BlockPos pos, BlockState s);
// An intermediate occupied cell may no longer intersect the body at
// the final position committed to the section index.
void detector_crossed(RuleContext&, BlockPos);
void slope_step(RuleContext&, const Entity&, BlockPos support, contracts::Vec3&, contracts::Vec3, contracts::Vec3&);
// A rail's scheduled tick: a powered detector rail looks again.
void tick_rail(RuleContext& ctx, BlockPos pos, BlockState s);
bool is_detector_rail(BlockState s) noexcept;

// ---- fences, panes and walls (connect.cpp) ----
bool is_connector(BlockState s);
// The state a fence, pane or wall takes from all its neighbors (a block a
// piston sets down).
BlockState joined_state(RuleContext& ctx, BlockPos pos, BlockState s);
// A shape update from `d`: a fence or pane joins or leaves the neighbor on
// that side, a wall also takes its heights and post from the block above.
void connector_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);

// ---- blocks that need support (support.cpp) ----
// Torches, wall torches, lanterns, ladders, carpets, flowers and saplings.
bool needs_support(BlockState s);
// Whether it can stay with `near(offset)` the block at an offset from it and
// `light()` the light at its cell (mushrooms; none: full light).
using Near = std::function<BlockState(BlockPos offset)>;
bool supported(BlockState s, const Near& near, std::string_view release, const std::function<std::uint8_t()>& light = {});
bool supported_at(RuleContext& ctx, BlockPos pos, BlockState s);
// A shape update from `d`: unsupported, it breaks with its drops (sugar cane
// and cacti a tick later, in their block tick).
void support_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
// Sugar cane and cacti: whether they break in a block tick, its scheduling
// when unsupported (as after an update), and the tick.
bool checks_later(BlockState s);
void check_support_later(RuleContext& ctx, BlockPos pos, BlockState s);
void support_tick(RuleContext& ctx, BlockPos pos, BlockState s);
// Its own item, its drop when no data packs give its loot table.
// Either half of a tall flower, tall grass or a large fern.
bool tall_plant(BlockState s);
std::optional<ItemStack> supported_drop(BlockState s);
// Whether a body stands where a block would collide with it.
bool body_in_way(RuleContext& ctx, BlockPos pos, BlockState s);
// Where the other half of a door, a bed or a tall plant is.
std::optional<BlockPos> partner_half(BlockPos pos, BlockState s);
bool keeps_name(RuleContext& ctx, BlockPos pos, BlockState s);
void keep_components(BlockEntity* be, const contracts::ComponentPatch& patch);

// ---- cacti (farmland.cpp) ----
// An item loses `amount` health; true when that leaves none and it is gone.
bool hurt_item(RuleContext& ctx, EntityId id, int amount);
// After an item's move: each cactus whose cell its box reaches takes a point
// of its health; true when that leaves none and it is gone.
bool cactus_hurts(RuleContext& ctx, EntityId id);

// ---- farmland (farmland.cpp) ----
bool is_farmland(BlockState s);
// Whether farmland or a dirt path stays under the block `above` it.
bool keeps_farmland(BlockState above);
// After an entity's move to `position` by `moved`: its fall, and the block it
// lands on taking it.
void entity_fell(RuleContext& ctx, Entity& e, Vec3 position, Vec3 moved, bool on_ground);
// The block an entity whose box is `box` stands on after a move by `moved`:
// the nearest block whose collision shape meets the box's bottom, or, with
// none, the one it met before the horizontal part of the move.
std::optional<BlockPos> supporting_block(RuleContext& ctx, const physics::Aabb& box, Vec3 position, Vec3 moved);
// The cell `depth` below an entity that `moved` to `position`, in the column
// of the block that holds it up when it `landed` on one.
BlockPos ground_cell(RuleContext& ctx, const physics::Aabb& box, Vec3 position, Vec3 moved, bool landed, double depth);
void farmland_shape_update(RuleContext& ctx, BlockPos pos, Direction d);
void tick_farmland(RuleContext& ctx, BlockPos pos);
// Lifts who stands on it, but not the player whose move tramples it.
void to_dirt(RuleContext& ctx, BlockPos pos, contracts::PlayerKey treading = {});
void farmland_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);

// ---- snow and ice (snow.cpp) ----
// Grass blocks, podzol and mycelium, and their snowy state from the block
// above on a shape update from it.
bool is_snowy_dirt(BlockState s);
void snowy_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
namespace nests {
bool stack(BlockState);
BlockState add(BlockState);
bool pending(BlockState);
bool surface(RuleContext&, BlockPos);
void neighbor(RuleContext&, BlockPos, BlockState);
void arm(RuleContext&, BlockPos, BlockState);
void tick(RuleContext&, BlockPos, BlockState);
void turtles(RuleContext&, BlockPos, BlockState);
} // namespace nests
bool is_dried_ghast(BlockState s);
void dried_ghast_random_tick(RuleContext&, BlockPos, BlockState);
void tick_dried_ghast(RuleContext&, BlockPos, BlockState);
bool is_frosted_ice(BlockState s);
// A neighbor update from the block `cause`: frosted ice melts by frosted ice.
void frosted_ice_neighbor_changed(RuleContext& ctx, BlockPos pos, BlockState cause);
// A state of frosted ice set: its block tick's delay. Its block tick.
void frosted_ice_placed(RuleContext& ctx, BlockPos pos);
void tick_frosted_ice(RuleContext& ctx, BlockPos pos, BlockState s);
// Ice or frosted ice a player broke with `tool` (its block already gone).
void ice_broken(RuleContext& ctx, BlockPos pos, BlockState s, const ItemStack& tool);

// ---- fire (fire.cpp) ----
bool is_fire(BlockState s);
bool is_soul_fire(BlockState s);
// Whether an item lights fire: flint and steel (false) or a fire charge (true).
std::optional<bool> fire_item(std::uint16_t item);
// Flint and steel or a fire charge used by `user` on a face of the block at
// `pos`: whether it lit something or set fire.
bool light_with(RuleContext& ctx, BlockPos pos, Direction face, bool charge, contracts::PlayerKey user);
// A dispenser's flint and steel at the cell in front: whether it acted.
bool dispense_fire(RuleContext& ctx, BlockPos front);

// ---- shears (shears.cpp) ----
// A pumpkin, which shears carve: into a carved pumpkin facing the face used
// (from above or below, the player), with four seeds out of that face.
bool shears_carve(BlockState s);
void carve_pumpkin(RuleContext& ctx, BlockPos pos, Direction face, Direction player_facing);
// A beehive or bee nest full of honey, which shears empty of three honeycomb.
bool full_hive(BlockState s);
void harvest_hive(RuleContext& ctx, BlockPos pos, bool combs = true);
std::optional<ItemStack> water_bottle(RuleContext& ctx);
// Replace one held container, returning an output that did not fit.
ItemStack exchange_container(RuleContext& ctx, PlayerInventory& inv, std::uint8_t slot,
                             std::uint8_t selected, ItemStack filled);
void receive_container(RuleContext& ctx, PlayerInventory& inv, std::uint8_t slot, bool survival,
                       contracts::Vec3 eye, ItemStack filled);
// Tripwire as breaking it with shears leaves it first: disarmed (none when it is not tripwire or already is).
std::optional<BlockState> disarmed_tripwire(BlockState s);
// Whether fire or soul fire can stay with `near(offset)` the block at an offset from it.
bool fire_supported(BlockState s, const Near& near, std::string_view release);
// A state of fire set (`previous` was there before): its block tick's delay,
// and its removal where it cannot stay.
bool can_light_portal(RuleContext& ctx, BlockPos pos, Direction face);
bool ignite_portal(RuleContext& ctx, BlockPos pos);
void portal_shape_update(RuleContext& ctx, BlockPos pos, BlockState current, Direction from);
void fire_placed(RuleContext& ctx, BlockPos pos, BlockState s, BlockState previous);
// A shape update: gone unsupported, else its faces again.
void fire_shape_update(RuleContext& ctx, BlockPos pos, BlockState s);
void tick_fire(RuleContext& ctx, BlockPos pos, BlockState s);
void lava_random_tick(RuleContext& ctx, BlockPos pos);
// The damage of the fire cells an entity's box reaches (fire 1, soul fire
// 2), or -1 when it reaches none.
int fire_contact(RuleContext& ctx, const physics::Aabb& entity);
// Whether an entity's box is in lava, and how deep its bottom is.
bool in_lava(RuleContext& ctx, const physics::Aabb& entity, double* depth = nullptr);
// Netherite items and ancient debris: fire and lava leave them alone.
bool fire_resistant(const ItemStack& stack);
bool item_resists(const RuleContext& ctx, const ItemStack& stack, std::string_view damage_type);

// ---- big dripleaves tilting (dripleaf.cpp) ----
bool is_big_dripleaf(BlockState s);
// An entity in the cell: on the leaf, it tilts it.
void dripleaf_entity_inside(RuleContext& ctx, BlockPos pos, BlockState s, const Entity& e);
// Its block tick: the next tilt, or back when powered.
void tick_dripleaf(RuleContext& ctx, BlockPos pos, BlockState s);
// A neighbor update: back when powered.
void dripleaf_neighbor_changed(RuleContext& ctx, BlockPos pos, BlockState s);
// A projectile hit it: tilted to full at once.
void dripleaf_hit(RuleContext& ctx, BlockPos pos);

// ---- stairs (stairs.cpp) ----
bool is_stairs(BlockState s);
// The shape stairs take from the stairs beside them.
BlockState shaped_stairs(RuleContext& ctx, BlockPos pos, BlockState s);
// A shape update from `d`: from a side, their shape again.
void stairs_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);

// ---- note blocks (note.cpp) ----
// The state with the instrument its neighbors give it.
BlockState tuned_note_block(RuleContext& ctx, BlockPos pos, BlockState s);
// A neighbor update: sets it to the power around it, playing on a rise.
void check_note_block(RuleContext& ctx, BlockPos pos, BlockState s);
// Used: the next note, played.
void use_note_block(RuleContext& ctx, BlockPos pos, BlockState s, contracts::PlayerKey actor);
void hit_note_block(RuleContext& ctx, BlockPos pos, BlockState s, contracts::PlayerKey actor);
// A shape update from `d`: from above or below, the instrument.
void note_block_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
// Its block event: the sound's draw.
void run_note_event(RuleContext& ctx, BlockState s);

// ---- daylight detectors (daylight.cpp) ----
// Block-entity tick: the output from the sky every 20 game ticks.
void tick_daylight_detector(RuleContext& ctx, BlockPos pos, BlockState s);
// Used: inverts it and sets its output.
void use_daylight_detector(RuleContext& ctx, BlockPos pos, BlockState s);

void check_hopper(RuleContext& ctx, BlockPos pos);
void tick_hopper(RuleContext& ctx, BlockPos pos, BlockState s);
// One item of the kind of `stack` into the container at `pos`, at the first
// slot that takes it (in combined order); an empty hopper that receives it
// waits 8 ticks. Returns whether it went in.
// One of `stack` into the container at `pos`, coming in by `face` (which
// picks a furnace's slots).
bool insert_one(RuleContext& ctx, BlockPos pos, const ItemStack& stack, std::optional<Direction> face = std::nullopt);
// As much of `stack` as the container takes, slot by slot in its order (a
// crafter's result); returns what is left.
ItemStack insert_stack(RuleContext& ctx, BlockPos pos, ItemStack stack, std::optional<Direction> face = std::nullopt);
bool can_deliver_craft(RuleContext& ctx, BlockPos pos, Direction face, const ItemStack& result,
                       std::span<const ItemStack> remainders);
// Furnaces (furnace.cpp).
std::int32_t burn_time(std::uint16_t item);
// The cooking time of an input; without a recipe 200, or 0 with `recipe_only`.
std::int32_t cooking_time(RuleContext& ctx, BlockState furnace, const ItemStack& input, bool recipe_only = false);
void furnace_input_set(RuleContext& ctx, BlockPos pos, const ItemStack& before);
// The whole experience of `count` uses of a cooking recipe, and the rest
// below 1 that comes with that chance.
std::pair<std::int32_t, float> cooked_points(std::int32_t count, float experience) noexcept;
// The experience of what a furnace cooked, given at a point (its recipes'
// counts times their experience); and a player taking a furnace's result,
// who gets it at their feet.
void award_cooked(RuleContext& ctx, const std::vector<std::pair<std::string, std::int32_t>>& recipes, contracts::Vec3 at);
void furnace_result_taken(RuleContext& ctx, BlockPos pos, contracts::PlayerKey player);

// ---- anvils (anvils.cpp) ----
// Sets an anvil window's result and level cost from its inputs and typed
// name; whether the player may take the result (its cost in levels, any in
// creative mode); and what taking it does: the levels and inputs it uses,
// and the anvil at `at` worn with a chance.
void set_anvil_result(RuleContext& ctx, PlayerInventory& inv, bool creative);
bool anvil_result_takeable(const PlayerInventory& inv, bool creative);
void use_anvil(RuleContext& ctx, PlayerInventory& inv, std::optional<BlockPos> at, bool creative);
// Whether a typed name may name an item: UTF-8 without control characters
// or the section sign, of at most contracts::max_item_name UTF-16 code units.
bool valid_item_name(std::string_view name);
// The anvil a worn one becomes: anvil, chipped, damaged, then none.
std::optional<BlockState> worn_anvil(BlockState s);

// ---- enchanting tables (enchanting.cpp) ----
// Sets an enchanting table window's offers from its item, the bookshelves
// around the table at `table` and the player's enchantment seed; and
// enchants the item by an offer (0-2) for its levels and lapis.
void set_enchant_offers(RuleContext& ctx, PlayerInventory& inv, BlockPos table);
void enchant_by_offer(RuleContext& ctx, PlayerInventory& inv, BlockPos table, std::int32_t offer, bool creative);

// ---- container openers (openers.cpp) ----
// Whether a container counts the players viewing it (chests, barrels); a
// player starting to view the container at `pos` (after they stop viewing
// another) and stopping; a chest half's viewers as power (up to 15); a
// trapped chest's power; and the recheck tick of a chest half or a barrel.
bool counts_viewers(BlockState s);
void start_viewing(RuleContext& ctx, PlayerInventory& inv, BlockPos pos);
// Forgets a drag that was begun in the menu the player had before.
void end_drag(RuleContext& ctx, contracts::PlayerKey player);
void stop_viewing(RuleContext& ctx, PlayerInventory& inv);
std::uint8_t viewer_count(RuleContext& ctx, BlockPos pos);
std::uint8_t trapped_power(RuleContext& ctx, BlockPos pos, BlockState s);
void tick_viewers(RuleContext& ctx, BlockPos pos);

// ---- chiseled bookshelves (bookshelf.cpp) ----
// Whether a bookshelf takes an item (the item tag bookshelf_books); a slot's
// change shown in its state and remembered as the last touched; the slot a
// player's click on its front picks (nullopt elsewhere); and a player's use
// of a slot (false: nothing of the bookshelf's own happens).
bool is_bookshelf_book(RuleContext& ctx, std::uint16_t item);
void bookshelf_slot_changed(RuleContext& ctx, BlockPos pos, std::size_t slot);
std::optional<std::size_t> bookshelf_slot_at(BlockState s, Direction face, float x, float y, float z);
bool use_bookshelf(RuleContext& ctx, PlayerInventory& inv, BlockPos pos, std::size_t slot, std::uint8_t hand, bool survival);

// ---- container placement and shulker boxes (shulker.cpp) ----
// A shulker box item's color (nullopt for other items); whether an item is
// a shulker box (which shulker boxes refuse); the item a box drops (its
// contents and name kept, when the server encodes them); whether they are
// kept; a placed container filled from its item; and whether a lid can rise.
std::optional<std::uint8_t> shulker_box_color(std::uint16_t item);
bool is_shulker_box_item(std::uint16_t item);
// `spilled` receives the contents when no item can hold them, for example
// because one of them is nested as deeply as an item may be.
ItemStack shulker_box_item(RuleContext& ctx, BlockPos pos, BlockState s, std::vector<ItemStack>& spilled, bool keep_sealed = false);
bool shulker_keeps_contents(RuleContext& ctx);
struct ContainerContents {
    std::vector<ItemStack> slots;
    contracts::ComponentPatch components;
    DeferredLoot loot{};
};
bool has_block_payload(const contracts::ComponentPatch& patch) noexcept;
std::optional<ContainerContents> prepare_container(RuleContext& ctx, const ItemStack& item, BlockState state);
void fill_container(RuleContext& ctx, BlockPos pos, const ContainerContents& contents);
bool lid_can_rise(RuleContext& ctx, BlockPos pos, BlockState s);

// ---- composters (composter.cpp) ----
// An item's chance to add a layer (0 when it does not compost); whether a
// composter takes an item now (below level 7); an item composted (the level
// random decides the layer); the tick that makes a full composter ready;
// whether it is ready; emptying it; and a player's taking its bone meal (it
// pops out on top, the composter emptied).
float compost_chance(const ItemStack& stack);
bool composter_takes(BlockState s, const ItemStack& stack);
void compost(RuleContext& ctx, BlockPos pos, const ItemStack& stack);
void tick_composter(RuleContext& ctx, BlockPos pos, BlockState s);
bool composter_ready(BlockState s);
// One item of `stack` composted when it comes in through the composter's
// `face`: only the top takes items.
bool compost_through(RuleContext& ctx, BlockPos pos, Direction face, const ItemStack& stack);
void empty_composter(RuleContext& ctx, BlockPos pos);
bool pop_bone_meal(RuleContext& ctx, BlockPos pos);

// ---- lecterns (lectern.cpp) ----
// Whether a lectern takes the held item (the item tag lectern_books); a book
// put on one; the signal a comparator reads from one (by its page); a button
// of its window (1 the previous page, 2 the next, 3 take the book, 100 and
// more a page by its number); its block tick, which ends a page turn's pulse;
// and the book a removed lectern drops.
bool lectern_takes(RuleContext& ctx, const ItemStack& held);
void put_lectern_book(RuleContext& ctx, BlockPos pos, ItemStack book);
std::uint8_t lectern_signal(RuleContext& ctx, BlockPos pos);
void press_lectern_button(RuleContext& ctx, PlayerInventory& inv, BlockPos pos, std::int32_t button);
// Takes a lectern's book (none without one), the lectern left without it.
ItemStack take_lectern_book(RuleContext& ctx, BlockPos pos);
void tick_lectern(RuleContext& ctx, BlockPos pos, BlockState s);
void drop_lectern_book(RuleContext& ctx, BlockPos pos, BlockState lectern, const ItemStack& book);
void tick_furnace(RuleContext& ctx, BlockPos pos, BlockState s);
std::span<const std::size_t> furnace_slots(Direction face);
bool furnace_accepts(const BlockEntity& be, std::size_t slot, const ItemStack& stack);
bool furnace_gives(std::size_t slot, const ItemStack& stack, Direction face);
// Brewing stands (brewing.cpp): the block-entity tick; the slots a face
// reaches, in order; whether a slot takes an item (`fuel`: what fuels them,
// GameData::brewing_fuel, or blaze powder without data) and gives one.
void tick_brewing_stand(RuleContext& ctx, BlockPos pos, BlockState s);
std::span<const std::size_t> brewing_slots(Direction face);
bool brewing_accepts(const GameData* data, const BlockEntity& be, std::size_t slot, const ItemStack& stack);
// Whether a slot of a brewing stand's (bottles 0-2, the ingredient, the
// fuel) takes an item, full or not: what its window lets players put there.
bool brewing_slot_takes(const GameData* data, std::size_t slot, std::uint16_t item);
bool brewing_gives(std::size_t slot, const ItemStack& stack);

// ---- beacons (beacon.cpp) ----
// The block-entity tick: the cycle every 80 game ticks; a beacon going (its
// deactivate sound); powers chosen in its window. A power is an effect id
// plus one, 0 for none: beacon_power gives it for an effect id that is one
// of a beacon's powers (speed, haste, resistance, jump boost, strength,
// regeneration), else 0. Payments are the items of the
// beacon_payment_items tag (GameData, or minecraft.wiki's without data).
void tick_beacon(RuleContext& ctx, BlockPos pos);
void beacon_removed(RuleContext& ctx, BlockPos pos);
void choose_beacon_powers(RuleContext& ctx, BlockPos pos, std::uint8_t primary, std::uint8_t secondary);
std::uint8_t beacon_power(std::int32_t effect);
bool is_beacon_payment(RuleContext& ctx, std::uint16_t item);

// ---- dispensers and droppers (dispenser.cpp) ----
// A neighbor update: triggered by power at the block or above it.
void check_dispenser(RuleContext& ctx, BlockPos pos);
// Its scheduled tick: one item from a random slot.
void tick_dispenser(RuleContext& ctx, BlockPos pos, BlockState s);
// A stack thrown out through a front as dispensers throw items (`whole`:
// the stack as it is, else one item of it).
void eject_from(RuleContext& ctx, BlockPos pos, Direction facing, ItemStack stack, bool whole);

// ---- crafters (crafter.cpp) ----
// A neighbor update: triggered by power at the block.
void check_crafter(RuleContext& ctx, BlockPos pos);
// Its scheduled tick: crafts its grid, or fails.
void tick_crafter(RuleContext& ctx, BlockPos pos, BlockState s);
// Its block-entity tick: how long it still shows that it crafted.
void tick_crafter_entity(RuleContext& ctx, BlockPos pos, BlockState s);
// Whether a crafter's slot takes one more item of `stack` (hoppers, droppers).
bool crafter_accepts(const BlockEntity& be, std::size_t slot, const ItemStack& stack);
// An item that moved inside a hopper's cell: the hopper takes what it can of
// it when it is enabled, not cooling down, and the item reaches the space it
// collects from. Returns whether the item was taken whole (it is removed).
bool hopper_takes_item(RuleContext& ctx, BlockPos hopper, EntityId item);

// Falling blocks (falling.cpp): whether a block can be replaced by one that
// lands (and so falls into it), whether a block falls, the check two ticks
// after it is placed or changes, the block tick, and the entity's tick.
BlockState dusted(BlockState brushable, std::uint8_t stage);
bool falls(BlockState s);
void schedule_fall(RuleContext& ctx, BlockPos pos);
void tick_falling_block(RuleContext& ctx, BlockPos pos, BlockState s);
void run_falling_block(RuleContext& ctx, EntityId id, Entity& e);

// Primed TNT (tnt.cpp): whether a block is TNT, what a TNT block does when
// placed or updated (redstone ignites it), and the entity's tick.
bool tnt_explodes(RuleContext& ctx);
bool is_tnt(BlockState s);
// The state a placed TNT item becomes (not lit).
std::optional<BlockState> tnt_block(RuleContext& ctx);
void check_tnt(RuleContext& ctx, BlockPos pos);
// TNT an explosion reached (its block already gone): primed TNT with a fuse
// of 10 to 29 ticks.
void prime_by_explosion(RuleContext& ctx, BlockPos pos);
// TNT a burning projectile of `by` hit: primed as by redstone.
void prime_by_fire(RuleContext& ctx, BlockPos pos, entity::Uuid by = {});
// TNT that `by` primes with flint and steel or a fire charge (nobody for a
// dispenser): whether it was primed.
bool prime_used(RuleContext& ctx, BlockPos pos, entity::Uuid by = {});
// TNT fire burned (its block already replaced): primed as by redstone.
void prime_burned(RuleContext& ctx, BlockPos pos);
// TNT a dispenser primes in the cell `pos`, as by redstone; false when the
// game rule tntExplodes is off (the dispenser keeps it).
bool prime_dispensed(RuleContext& ctx, BlockPos pos);
// Arrows and snowballs (projectile.cpp).
void run_arrow(RuleContext& ctx, EntityId id, Entity& e);
void run_throwable(RuleContext& ctx, EntityId id, Entity& e);
void run_firework(RuleContext& ctx, EntityId id, Entity& e);
void run_trident(RuleContext& ctx, EntityId id, Entity& e);
void run_lightning(RuleContext& ctx, EntityId id, Entity& e);
void strike_creature(RuleContext& ctx, EntityId target, EntityId lightning);
bool lightning_rod(BlockState s);
std::uint8_t rod_signal(BlockState s, std::optional<Direction> strong);
void reset_rod(RuleContext& ctx, BlockPos pos, BlockState state);
void strike_copper(RuleContext& ctx, BlockPos pos, LevelRandom& random);
bool channeling_sky(RuleContext& ctx, BlockPos pos);
EntityId spawn_lightning(RuleContext& ctx, contracts::Vec3 position, bool summoned, bool visual = false,
                         contracts::PlayerKey cause = {});
void run_primed_tnt(RuleContext& ctx, EntityId id, Entity& e);

// Explosions (explosion.cpp): one of `power` centered at `center`.
// Primed TNT, already removed. `bomb` stands at the center of its blast.
void explode(RuleContext& ctx, const Entity& bomb, float power);
void explode_respawn_block(RuleContext& ctx, BlockPos source, bool flooded = false);
void ignite_blast_cell(RuleContext& ctx, BlockPos pos);
void crystal_fire(RuleContext&, BlockPos);
void tick_end_crystal(RuleContext&, EntityId, Entity&);
void run_ender_dragon(RuleContext&, EntityId, Entity&);
contracts::Result<std::function<void()>> plan_end_crystal(RuleContext&, const contracts::PlayerUse&, BlockState);
// Sections by chunk x (ascending), then chunk z and section y as the
// target versions key them: in 22 and 20 bits, so that negative ones
// come after positive ones (tnt_items, tnt_entity_order).
[[nodiscard]] std::tuple<std::int32_t, std::uint32_t, std::uint32_t, std::uint64_t> section_order(const Entity&);
// Only for forces, in chunk section order and then by entry order.
// Excludes stationary animals. Use entities_intersecting for read-only queries.
std::vector<EntityId> entities_in_section_order(RuleContext& ctx, std::vector<EntityId> ids, bool animals = false);
// The same, with the animals the rules before the live ones leave out.
std::vector<EntityId> all_in_section_order(RuleContext& ctx, std::vector<EntityId> ids);

// A bubble column's cells a body reaches push it: 0.06 up to 0.7 or 0.03 down
// to 0.3 inside, 0.1 up to 1.8 or 0.03 down to 0.9 at the surface, which also
// draws for its splashes (minecraft.wiki "Bubble Column"; inside_blocks).
// `in_move` follows the axes of a single move, otherwise from the start of a
// tick to its end.
void lift_in_columns(RuleContext& ctx, contracts::Vec3 from, contracts::Vec3 to, contracts::Vec3& velocity, double width,
                     double height, bool in_move);

// What the water an entity's box touches does to it: whether it is in water,
// how deep its bottom is, and the push of the currents (0.014 a time).
struct InWater {
    bool inside{};
    double depth{};
    contracts::Vec3 push{};
};
InWater water_at(RuleContext& ctx, const physics::Aabb& entity);
// How slippery a block is to entities on it (0.6; ice 0.98, blue ice 0.989,
// slime 0.8).
float slipperiness(BlockState s);
// Minecarts off rails and boats (vehicle.cpp).
void run_minecart(RuleContext& ctx, EntityId id, Entity& e);
void run_boat(RuleContext& ctx, EntityId id, Entity& e);
// Moves an entity's box by its velocity against the blocks around it; the
// velocity loses the components that collided, and the vertical one too
// when it hit something. A move that a collision shortened to a squared
// length below 1e-7 is not made (both official servers leave such entities
// in place, while longer moves, from 1.8e-7, are made). Returns whether it
// landed (hit something while falling), and in `moved` the movement the
// collisions left (made or not: what a fall counts).
// `self`, the entity that moves, also collides with the boxes of the
// entities it cannot pass (vehicle_collides).
bool move_entity(RuleContext& ctx, contracts::Vec3& position, contracts::Vec3& velocity, double width, double height,
                 const Entity* self = nullptr, contracts::Vec3* moved = nullptr);
// The same moving by `movement`, which collisions stop in `velocity`.
bool move_entity(RuleContext& ctx, contracts::Vec3& position, contracts::Vec3& velocity, contracts::Vec3 movement, double width,
                 double height, const Entity* self = nullptr, contracts::Vec3* moved = nullptr);
// The same for a `movement` other than the velocity (a piston's push): the
// velocity loses what the movement could not make.
bool move_entity_by(RuleContext& ctx, contracts::Vec3& position, contracts::Vec3& velocity, contracts::Vec3 movement, double width,
                    double height, const Entity* self = nullptr, contracts::Vec3* moved = nullptr, std::optional<contracts::BlockPos> mover = {});
// Whether a moving entity collides with another's box (both official
// servers): boats and minecarts with boats and minecarts, items, primed TNT
// and falling blocks with boats; minecarts are no obstacle to the others.
bool vehicle_collides(const Entity& mover, const Entity& other) noexcept;
// An entity whose box ends a move beside honey, below its top, falling,
// and outside its middle, slides down it (items and primed TNT, observed):
// with w = vy / 0.98f + 0.08, a w below -0.13 scales the horizontal velocity
// by -0.05 / w, and the vertical one becomes -0.13 * 0.98f, before drag.
// Returns whether it slid.
bool honey_slide(RuleContext& ctx, contracts::Vec3 position, contracts::Vec3& velocity, double width, double height, bool on_ground);
// The collision boxes of the block a moving piston at `pos` carries, where
// it stands in its move, in the cell's coordinates.
std::vector<registry::Box> moving_block_boxes(RuleContext& ctx, BlockPos pos, bool moving = true);

// The box of an entity (items and snowballs: 0.25 wide and tall; arrows
// 0.5; falling blocks and primed TNT 0.98). Animal sizes depend on age.
[[nodiscard]] physics::Aabb entity_box(const Entity& e);
// Ids of entities whose box intersects `area` (faces that only touch do
// not), ascending.
std::vector<EntityId> entities_intersecting(RuleContext& ctx, const physics::Aabb& area);
std::vector<EntityId> villagers_intersecting(RuleContext& ctx, const physics::Aabb& area);

// Positions of the container at `pos` in combined slot order (right chest half
// first); empty if `pos` holds no container.
std::vector<BlockPos> container_parts(RuleContext& ctx, BlockPos pos);
// Comparator reading of a container: 0 when empty, else 1 + 14 * fullness.
std::uint8_t container_signal(RuleContext& ctx, BlockPos pos, BlockState state);
// Notifies comparators that read a container whose contents changed.
void container_changed(RuleContext& ctx, BlockPos pos);
void check_chest(RuleContext& ctx, BlockPos pos);
// The chest a player places at `pos`, from the placed state's facing, the
// clicked face and sneaking: it joins a neighboring single chest (see
// containers.cpp).
BlockState placed_chest(RuleContext& ctx, BlockPos pos, BlockState placed, Direction face, bool sneaking);

bool accepts_portal_eye(BlockState s);
bool has_portal_eye(BlockState s);
void insert_eye(RuleContext& ctx, BlockPos at, BlockState clicked);

void check_comparator(RuleContext& ctx, BlockPos pos);
// The output a comparator computes now from its inputs and mode.
std::int32_t comparator_output(RuleContext& ctx, BlockPos pos, BlockState s);
void tick_comparator(RuleContext& ctx, BlockPos pos, BlockState state);
// Recomputes the output at once (mode changes do not wait for the delay).
void refresh_comparator(RuleContext& ctx, BlockPos pos, BlockState state);

void tick_water(RuleContext& ctx, BlockPos pos, BlockState state);
// A submerged boat receives an impulse for each bubble cell it touches.
bool is_bubble_column(BlockState s);
bool bubble_drags(BlockState s);
bool is_bubble_base(BlockState s);
void bubble_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction side);
void tick_bubble_column(RuleContext& ctx, BlockPos pos, BlockState s);
// Buckets (buckets.cpp): the state with water in it or without, for blocks
// that hold water as a property (nullopt for the others); a filled bucket
// emptied into a cell (whether it took it); what an empty bucket takes from
// a cell (the bucket it fills); a player's use of a bucket along their view.
std::optional<BlockState> with_water(BlockState s, bool wet);
// Plan an automatic use without changing the cell or taking an item.
bool accepts_bucket(BlockState state, bool lava);
bool breaks_for_water(BlockState state);
// Whether poured water goes into the block as its property.
bool floods(BlockState state);
std::optional<std::uint16_t> filled_bucket(BlockState state);
bool pour_fluid(RuleContext& ctx, BlockPos pos, bool lava);
std::optional<std::uint16_t> take_fluid(RuleContext& ctx, BlockPos pos);
contracts::Result<std::function<void()>> plan_pearl(RuleContext&, const contracts::PlayerPearl&, const AvatarPoses*);
contracts::Result<std::function<void()>> plan_wind_charge(RuleContext&, const contracts::PlayerWindCharge&, const AvatarPoses*);
contracts::Result<std::function<void()>> plan_lingering(RuleContext&, const contracts::PlayerLingering&, const AvatarPoses*);
contracts::Result<std::function<void()>> plan_splash(RuleContext&, const contracts::PlayerSplash&, const AvatarPoses*);
contracts::Result<std::function<void()>> plan_bottle(RuleContext&, const contracts::PlayerBottle&, const AvatarPoses*);
contracts::Result<std::function<void()>> plan_egg(RuleContext&, const contracts::PlayerEgg&, const AvatarPoses*);
contracts::Result<std::function<void()>> plan_snowball(RuleContext&, const contracts::PlayerSnowball&, const AvatarPoses*);
contracts::Result<std::function<void()>> plan_bow(RuleContext&, const contracts::PlayerBow&, const AvatarPoses*);
contracts::Result<std::function<void()>> plan_crossbow(RuleContext&, const contracts::PlayerCrossbow&, const AvatarPoses*);
contracts::Result<std::function<void()>> plan_arrow_pickup(RuleContext&, const contracts::PickUp&, const Entity&);
// An egg can act on a block, a source under the crosshair or a matching parent.
std::optional<contracts::ComponentPatch> animal_item_name(const ItemStack&, int protocol, bool configured_egg = false);
contracts::Result<std::function<void()>> plan_name_tag(RuleContext&, contracts::PlayerKey, std::uint8_t slot,
                                                       const Entity&, const ItemStack&, bool creative);
contracts::Result<std::function<void()>> plan_spawn_egg(RuleContext&, const contracts::PlayerUse&, BlockState);
contracts::Result<std::function<void()>> plan_spawn_egg(RuleContext&, const contracts::PlayerUseItem&, BlockPos);
contracts::Result<std::function<void()>> plan_spawn_offspring(RuleContext&, contracts::PlayerKey, std::uint8_t slot,
                                                            const Entity& parent);
// The water, or else the block, in the player's view that a lily pad or
// frogspawn is put on.
struct Surface {
    BlockPos cell;
    std::optional<contracts::Direction> side; // of a block, none for water and where nothing is met
};
std::optional<Surface> surface_in_view(RuleContext& ctx, const contracts::PlayerUseItem& c);
contracts::Result<std::function<void()>> plan_use_item(RuleContext& ctx, const contracts::PlayerUseItem& c,
                                                      std::uint64_t admission = 0);
// An empty map used: a new map and its filled map (cartography.cpp).
contracts::Result<std::function<void()>> plan_use_empty_map(RuleContext& ctx, const contracts::PlayerUseItem& c);
// A filled map marked to become a new map as it is taken
// (map_post_processing): locked (a cartography table) or zoomed (a
// cartography table, map extending). taken_marked_map gives a marked stack
// the next map's id and no mark (any other stack stays as it is);
// add_marked_map then adds that map, made of the data of the map the mark
// is on, as the next map (nothing for a stack without a mark or a map
// without data; cartography.cpp).
constexpr std::int32_t map_locks = 0, map_zooms = 1;
ItemStack taken_marked_map(RuleContext& ctx, const ItemStack& marked);
void add_marked_map(RuleContext& ctx, const ItemStack& marked);
// Lava's fluid tick, and a change of it or beside it (hardening or a fluid
// tick; nature.cpp).
void tick_lava(RuleContext& ctx, BlockPos pos, BlockState state);
void lava_changed(RuleContext& ctx, BlockPos pos, BlockState state);
// Grass blocks and mycelium, nylium (grass.cpp).
bool is_nylium(BlockState s);
void nylium_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
bool is_spreading_dirt(BlockState s);
void spreading_dirt_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
// Ice, snow, redstone ore, budding amethyst and copper in random ticks
// (weathering.cpp).
bool is_weathering(BlockState s);
void weathering_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
// Redstone ore of either kind that is not lit.
bool is_dark_ore(BlockState s);
// Redstone ore lights up under a hand or under what moves on it. Its dust
// draws three numbers at each face that no solid cube covers, lit or not.
bool occludes_whole(std::uint32_t state);
void light_ore(RuleContext& ctx, BlockPos pos, BlockState s);
// Pointed dripstone (dripstone.cpp).
bool is_pointed_dripstone(BlockState s);
bool dripstone_supported(RuleContext& ctx, BlockPos pos, BlockState s);
// The thickness of a piece at `pos` that points to `d`; `merge` joins it to a tip that points at it.
std::string dripstone_thickness(RuleContext& ctx, BlockPos pos, Direction d, bool merge);
void dripstone_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction from);
void tick_dripstone(RuleContext& ctx, BlockPos pos, BlockState s);
void dripstone_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
bool is_cauldron(BlockState s);
void tick_cauldron(RuleContext& ctx, BlockPos pos, BlockState s);
// A block turned into a falling block entity where it is (falling.cpp).
void spawn_falling_block(RuleContext& ctx, BlockPos pos, BlockState s, BlockState replacement = blocks::air());
// Leaves' distance and decay (leaves.cpp).
bool is_leaves(BlockState s);
// Steps from a leaf to a log as its state has them; 0 for a log, 7 for anything else.
int leaf_distance(BlockState s);
void leaves_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
void tick_leaves(RuleContext& ctx, BlockPos pos, BlockState s);
void leaves_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
// Other plants growing in random ticks (plants.cpp).
bool is_growing_plant(BlockState s);
// An eyeblossom's block tick or random tick: it turns if it should (true).
bool turn_eyeblossom(RuleContext& ctx, BlockPos pos, BlockState s);
bool is_bamboo(BlockState s);
// A bamboo stalk `height` tall grows a block above its top `pos` (plants.cpp).
void grow_bamboo_stalk(RuleContext& ctx, BlockPos pos, BlockState s, int height);
// Bone meal used on the block at `pos`; whether it acted (bone_meal.cpp).
bool apply_bone_meal(RuleContext& ctx, BlockPos pos);
// A player's click with bone meal on `face`: the block, or else the water
// beside a sturdy face.
bool use_bone_meal(RuleContext& ctx, BlockPos pos, Direction face);
// A dispenser's bone meal on the block or the water in front of it.
bool dispense_bone_meal(RuleContext& ctx, BlockPos front);
// Bamboo's update from above (true when it changed).
bool bamboo_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
void plant_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
// Crops and stems (crops.cpp).
bool is_crop(BlockState s);
void crop_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
bool is_stem(BlockState s);
void stem_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
bool is_attached_stem(BlockState s);
// An attached stem whose fruit is gone becomes the ripe stem (true).
bool attached_stem_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);

constexpr std::uint64_t tick_code(TickList list, BlockType block) noexcept {
    return (static_cast<std::uint64_t>(list) << 8) | static_cast<std::uint64_t>(block);
}

} // namespace circuit::gameplay::detail

namespace circuit::gameplay::detail {
// Iteration order of a hash set of block positions in the target version, as
// observed in harness traces: positions are bucketed by a spread position
// hash over a power-of-two table (16 buckets, doubled while more than three
// quarters full) and keep insertion order within a bucket. `positions` is the
// insertion order of distinct positions; `inserted` is how many were ever
// inserted (removals do not shrink the table).
std::vector<BlockPos> hash_order(std::span<const BlockPos> positions, std::size_t inserted);
} // namespace circuit::gameplay::detail
