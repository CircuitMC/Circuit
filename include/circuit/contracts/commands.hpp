// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
#include <circuit/contracts/errors.hpp>
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/score.hpp>
#include <circuit/contracts/bossbar.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <circuit/contracts/version.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// Normalized external intents. Network, plugin and test code submit these
// values; the simulation validates them under the selected rules. A command
// never carries a pointer into world storage.
namespace circuit::contracts {

struct SetBlock {
    BlockPos pos;
    std::uint32_t state{}; // Encoded by the selected rule set's block registry.
    std::optional<Generation> expected_generation; // Rejects a write prepared for an older chunk lifetime.
    // Operator command placement has its own history tag. Ordinary
    // direct writes keep the original behavior and byte representation.
    bool command_placement{};
    // Only tag 81 carries a configured cage. Raw tag 0 and operator
    // tag 62 do not enable block entity behavior on their own.
    std::optional<PassiveSpawner> spawner{};
    bool operator==(const SetBlock&) const = default;
};
// Interaction with a block, as a player's use: toggles a lever, cycles a
// repeater's delay, toggles a comparator's mode.
struct UseBlock {
    BlockPos pos;
    bool operator==(const UseBlock&) const = default;
};
struct InsertItem {
    BlockPos pos;
    std::uint8_t slot{};
    ItemStack stack;
    // Tag 89 assigns the slot, including an empty stack. Tag 2 still adds.
    bool replace{};
    bool operator==(const InsertItem&) const = default;
};
struct SpawnItem {
    Vec3 position;
    Vec3 velocity;
    ItemStack stack;
    std::uint16_t pickup_delay{}; // 0 to 32767 (never picked up)
    std::int32_t age{};           // -32768 (never ages) or 0 to 32767
    bool command_summon{}; // explicitly summoned ordinary stack, distinct from a direct spawn
    bool no_gravity{}; // only a command summon can explicitly disable gravity
    bool operator==(const SpawnItem&) const = default;
};
// An entity summoned as /summon does it: of a type the rules support
// (minecraft:tnt, minecraft:arrow, minecraft:snowball), with a velocity,
// primed TNT's fuse and the ticks it burns for.
struct SummonEntity {
    std::string type; // resource id, e.g. "minecraft:arrow"
    Vec3 position;
    Vec3 velocity;
    std::int32_t fuse{80};
    std::int32_t fire{};
    // An experience orb's value (-32768 or more: both official servers
    // summon orbs of a negative value; client/ench_mending), the orbs merged
    // into it (1 or more) and its age (-32768 to 32767).
    std::int32_t value{};
    std::int32_t count{1};
    std::int32_t age{};
    bool operator==(const SummonEntity&) const = default;
};
struct RemoveEntity {
    EntityId id;
    bool operator==(const RemoveEntity&) const = default;
};
// Chunk tickets, as in the target versions (minecraft.wiki "Chunk", observed
// on both official servers). A ticket gives the chunks of a square around
// its center its level; every chunk further out takes one level more per
// chunk of Chebyshev distance, and a chunk takes the lowest level of any
// ticket. A chunk's load level decides whether it is loaded and its status:
// 31 and lower entity ticking, 32 block ticking, 33 border, higher unloaded.
// Its simulation level, from the tickets that simulate (all but a player's
// loading ticket), decides what runs: at 32 and lower scheduled ticks, block
// events and block entities, at 31 and lower entities too (random ticks:
// RuleSet::random_ticks). Ticket ids are unique over all levels. Changes
// take effect at the end of the command phase.
enum class TicketType : std::uint8_t {
    forced,            // /forceload, level 31; persists; keeps its level from idling
    start,             // the spawn chunks: level 32 - spawnChunkRadius
    player_loading,    // the chunks a player's view distance loads, level 31; does not simulate
    player_simulation, // a player's simulation distance: level 31 - distance at the player's chunk; simulates
                       // the chunks other tickets load, without loading any
    post_teleport,     // after a teleport, level 32 (33 through an end portal), for 5 ticks
    portal,            // where an entity arrives through a portal, level 30, for 300 ticks
    ender_pearl,       // a thrown ender pearl's chunk, level 31, for 40 ticks while it flies
    dragon,            // the dragon fight, level 24
    unknown,           // a chunk needed for one tick, level 33
};
inline constexpr std::uint8_t ticket_type_count = 9;
inline constexpr std::uint8_t unloaded_level = 34;      // and higher: not loaded

struct AddTicket {
    std::uint32_t ticket{};
    ChunkPos center;
    std::uint8_t radius{};       // the square of chunks within this distance takes the level
    TicketType type{};
    std::uint8_t level{31};
    std::uint32_t lifetime{};    // ticks until it is removed; 0: until removed
    bool operator==(const AddTicket&) const = default;
};
struct RemoveTicket {
    std::uint32_t ticket{};
    bool operator==(const RemoveTicket&) const = default;
};

// Player inventories use the slot numbers of the player's own window: 0 the
// crafting result, 1-4 the crafting grid, 5-8 armor, 9-35 the main inventory,
// 36-44 the hotbar and 45 the off hand.
inline constexpr std::uint8_t player_slots = 46;
inline constexpr std::uint8_t hotbar_first = 36;
inline constexpr std::uint8_t offhand_slot = 45;
// The crafting table window a player has open holds its result and 3x3 grid
// (window slots 0-9); slot records number them from table_first (after the
// cursor, 46).
inline constexpr std::uint8_t table_slots = 10;
inline constexpr std::uint8_t table_first = 47;
// The stonecutter window a player has open holds its input and result
// (window slots 0-1), recorded as slots 57-58.
inline constexpr std::uint8_t cutter_slots = 2;
inline constexpr std::uint8_t cutter_first = 57;
// The smithing table window: template, base, addition and result (window
// slots 0-3), recorded as slots 59-62.
inline constexpr std::uint8_t smith_slots = 4;
inline constexpr std::uint8_t smith_first = 59;
// The grindstone window: two inputs and the result (window slots 0-2),
// recorded as slots 63-65.
inline constexpr std::uint8_t grind_slots = 3;
inline constexpr std::uint8_t grind_first = 63;
// The loom window: banner, dye, pattern item and result (window slots
// 0-3), recorded as slots 66-69.
inline constexpr std::uint8_t loom_slots = 4;
inline constexpr std::uint8_t loom_first = 66;
// The anvil window: the left and right inputs and the result (window
// slots 0-2), recorded as slots 70-72.
inline constexpr std::uint8_t anvil_slots = 3;
inline constexpr std::uint8_t anvil_first = 70;
// The enchanting table window: the item and the lapis (window slots 0-1),
// recorded as slots 73-74.
inline constexpr std::uint8_t enchant_slots = 2;
inline constexpr std::uint8_t enchant_first = 73;
// The player's ender inventory, which every ender chest's window shows to
// the player who opens it (window slots 0-26), recorded as slots 75-101.
inline constexpr std::uint8_t ender_slots = 27;
inline constexpr std::uint8_t ender_first = 75;
// The cartography table window: the map, the paper, empty map or glass pane
// beside it, and the result (window slots 0-2), recorded as slots 102-104.
inline constexpr std::uint8_t cartography_slots = 3;
inline constexpr std::uint8_t cartography_first = 102;
// The beacon window: the payment (window slot 0), recorded as slot 105.
inline constexpr std::uint8_t beacon_slots = 1;
inline constexpr std::uint8_t beacon_first = 105;
// The longest name an anvil gives, in UTF-16 code units as the protocol
// counts them (minecraft.wiki "Anvil").
inline constexpr std::size_t max_item_name = 50;

// A creative player sets a slot of their inventory (an empty stack clears it).
struct SetPlayerSlot {
    PlayerKey player;
    std::uint8_t slot{};
    ItemStack stack;
    bool operator==(const SetPlayerSlot&) const = default;
};

// A player's click on a block face, resolved when it is applied, against the
// state that earlier commands of the same tick left, including the item in
// the clicking hand's slot. Admission checks only what the world does not
// decide: which of the two possible positions, the clicked block or its
// neighbor on the face, the player reaches (`reach`) and which no player
// stands in (`free`). When applied:
// - a usable block is used, unless the player sneaks while holding an item;
// - otherwise the held item places its block, oriented by the player's facing
//   and the face: it replaces the clicked block if that one is replaceable,
//   or goes next to it, if that position is reached, free when the block has
//   collision, replaceable and supports the block. In survival the item is
//   used up.
struct PlayerUse {
    PlayerKey player;
    std::uint8_t slot{};                  // the clicking hand's inventory slot (36-44 or 45)
    BlockPos pos;                         // the clicked block
    Direction face{};                     // the clicked face
    Direction horizontal{Direction::north}; // the player's horizontal facing
    Direction look{Direction::north};     // the player's facing, including up and down
    bool sneaking{};
    bool survival{};
    std::uint8_t reach{};                 // bit 0: `pos`, bit 1: its neighbor on `face`
    std::uint8_t free{};                  // bit 0: `pos`, bit 1: its neighbor, free of players
    // Where the click hit `pos`, within the block (0 to 1 on each axis).
    float cursor_x{0.5f};
    float cursor_y{0.5f};
    float cursor_z{0.5f};
    // The player's yaw in degrees (0 south, 90 west), for blocks that turn to
    // the player in sixteen steps.
    float yaw{};
    // Whether the held item's enchantments spare it the wear of this use
    // (unbreaking: the server's draw; client/ench_unbreaking).
    bool spared{};
    // Use this stream with the stack at execution. Zero is a stream, and
    // a stream cannot be combined with a precomputed spared result.
    std::optional<std::uint64_t> wear_stream{};
    // Captured by the session before admission. A running item group
    // blocks item actions, but the clicked block can still respond.
    bool cooling{};
    bool operator==(const PlayerUse&) const = default;
};
// The block a player's view meets first: the block, the face it enters and
// where it hits it (0 to 1 on each axis).
struct BlockHit {
    BlockPos pos;
    Direction face{};
    float cursor_x{};
    float cursor_y{};
    float cursor_z{};
    bool operator==(const BlockHit&) const = default;
};
// A player uses the held item along their view rather than on a block (a
// bucket), resolved when applied. The view starts at `eye` and goes `reach`
// blocks along `yaw` and `pitch` (degrees: yaw 0 south and 90 west, pitch 90
// straight down). Tag 26 uses the recorded click, including a missing target.
// Tag 67 records only the ray and requires an empty hit. An empty bucket
// takes the first fluid source on the view before that block, or from the
// block; a filled one pours into the block or beside it. In survival the
// bucket changes in the hand. A piece of armor or an elytra is put on,
// swapping with what is worn in its slot, in every game mode but over a
// piece whose enchantment keeps it on (the curse of binding) in survival;
// outside survival with nothing worn there a copy goes on and the hand keeps
// it.
struct PlayerUseItem {
    PlayerKey player;
    std::uint8_t slot{}; // the using hand's inventory slot (36-44 or 45)
    Vec3 eye;
    float yaw{};
    float pitch{};
    double reach{};
    bool survival{};
    std::optional<BlockHit> hit;
    bool trace_view{};
    bool operator==(const PlayerUseItem&) const = default;
};
// A player breaks a block, resolved when applied: air and piston parts
// cannot be broken. In survival the block drops what the held tool harvests,
// containers drop their contents, and the tool wears unless its enchantments
// spare it (`spared`: unbreaking, the server's draw; client/ench_unbreaking).
struct PlayerBreak {
    PlayerKey player;
    BlockPos pos;
    bool survival{};
    std::uint8_t slot{hotbar_first}; // the main hand's inventory slot
    bool spared{};
    // Use this stream with the stack at execution. Zero is a stream, and
    // a stream cannot be combined with a precomputed spared result.
    std::optional<std::uint64_t> wear_stream{};
    bool operator==(const PlayerBreak&) const = default;
};
// A player picks up an item entity they touch; applied only once its pickup
// delay is over, as far as the inventory has room. `selected` is the main
// hand's inventory slot, which items fill first. A creative player takes the
// whole entity even without room.
struct PickUp {
    PlayerKey player;
    EntityId entity;
    std::uint8_t selected{};
    bool creative{};
    bool operator==(const PickUp&) const = default;
};
// A player drops one item (or the whole stack) of an inventory slot, spawned
// at `position` with `velocity` and a pickup delay of 40 ticks.
struct DropItem {
    PlayerKey player;
    std::uint8_t slot{};
    bool whole_stack{};
    Vec3 position;
    Vec3 velocity;
    bool operator==(const DropItem&) const = default;
};

// A click in a player's open window, applied by the rules as the target
// version's container menus apply it: the player's own window (no
// container) or the menu of the container at `container` (a chest, a double
// chest or a hopper), followed by the player's inventory. `mode` and `button`
// are the protocol's click type and button; slot -999 is outside the window.
// Items thrown out of the window spawn at `drop_position` with `drop_velocity`.
struct ContainerClick {
    PlayerKey player;
    std::optional<BlockPos> container;
    std::int16_t slot{};
    std::uint8_t button{};
    std::uint8_t mode{};
    bool creative{};
    Vec3 drop_position;
    Vec3 drop_velocity;
    bool operator==(const ContainerClick&) const = default;
};
// A player closes their window: the carried stack and the crafting grids
// (the own window's and an open crafting table's) go back into the
// inventory; what does not fit drops. When `drop` (the player left, or a
// dead player's body went), they are all thrown instead, the carried stack
// first, as the target versions throw a dead player's menus
// (client/ench_curses) and drop a departed player's (that order not
// recorded for them).
// `container` is the window's block: a container the player views (a chest)
// loses the player as a viewer.
struct CloseContainer {
    PlayerKey player;
    Vec3 drop_position;
    Vec3 drop_velocity;
    bool drop{};
    std::optional<BlockPos> container{};
    bool operator==(const CloseContainer&) const = default;
};

// A player dies: the inventory (hotbar, main inventory, armor, off hand)
// drops around `position` (the eyes less 0.3), but its stacks with an
// enchantment that makes them vanish (the curse of vanishing), which are
// gone. The crafting grids and the carried stack stay for the window's close
// when the body goes (`CloseContainer` with `drop`; client/ench_curses).
// Items dropped where no entity can exist, such as below the world, are lost.
struct PlayerDeath {
    PlayerKey player;
    Vec3 position;
    bool operator==(const PlayerDeath&) const = default;
};

// A player in the command's level: where they are, whether they are a
// spectator and the hotbar slot in their main hand, for the rules that
// depend on players (random ticks near players in 1.21.4; whether a level is
// idle; the maps they hold explore). `present = false` takes them out. A
// player is in at most one level: presence in one removes it from the others.
struct PlayerPresence {
    PlayerKey player;
    Vec3 position;
    bool spectator{};
    bool present{true};
    std::uint8_t held{}; // 0-8; others are refused
    bool operator==(const PlayerPresence&) const = default;
};

// The server started (or restarted): every level counts as active at this
// tick, as the target versions' levels do when they are created
// (contracts::idle_level_ticks).
struct LevelsStarted {
    bool operator==(const LevelsStarted&) const = default;
};

// A game rule of the world takes a value. The bundle's schema names the
// rules and their types; a boolean is 0 or 1. Game rules belong to the
// world, not to a level.
inline constexpr std::size_t max_game_rule_name = 64;
// Records store a summoned entity's type in at most 64 characters of a
// resource id.
inline constexpr std::size_t max_entity_type = 64;
[[nodiscard]] inline bool valid_entity_type(std::string_view type) noexcept {
    return !type.empty() && type.size() <= max_entity_type
        && std::ranges::all_of(type, [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == ':'; });
}
struct SetGameRule {
    std::string name;
    std::int32_t value{};
    bool operator==(const SetGameRule&) const = default;
};

// The world's day time (ticks; 24000 a day) takes a value, never negative.
// Like the game rules it belongs to the world: only the overworld has a
// daylight cycle.
struct SetDayTime {
    std::int64_t time{};
    bool operator==(const SetDayTime&) const = default;
};

// The world's weather is set as /weather sets it (gameplay/weather.hpp):
// clear, rain or thunder for a duration in ticks, or the kind's default
// duration, drawn by the rules, when it is 0.
enum class WeatherKind : std::uint8_t { clear, rain, thunder };
inline constexpr std::uint8_t weather_kind_count = 3;
struct SetWeather {
    WeatherKind kind{};
    std::int32_t duration{};
    bool operator==(const SetWeather&) const = default;
};

// The world's difficulty takes a value: 0 peaceful, 1 easy, 2 normal, 3
// hard. Like the game rules it belongs to the world.
inline constexpr std::uint8_t max_difficulty = 3;
struct SetDifficulty {
    std::uint8_t difficulty{};
    bool operator==(const SetDifficulty&) const = default;
};

// A player presses a button of their window (the protocol's container
// button click): a stonecutter's recipe, by its place in the input's list,
// or an enchanting table's offer. `container` is the window's block;
// `creative` whether the player is in creative mode.
struct ContainerButton {
    PlayerKey player;
    std::optional<BlockPos> container;
    std::int32_t button{};
    bool creative{};
    bool operator==(const ContainerButton&) const = default;
};

// A player enables or disables a slot of their window (a crafter's grid
// slot, 0-8). `container` is the window's block.
struct SetSlotEnabled {
    PlayerKey player;
    std::optional<BlockPos> container;
    std::uint8_t slot{};
    bool enabled{};
    bool operator==(const SetSlotEnabled&) const = default;
};

// A player places a recipe of their recipe book into their window: the own
// window's or a crafting table's grid, or a furnace's input, filled from the
// inventory once more (`all`: as many times as fit). `kind` and `recipe` name
// the recipe as TraceKind::recipe_used does (0 crafting, 1 cooking, 2
// stonecutting, 3 smithing, and its index). `container` is the window's block;
// `selected` the main hand's inventory slot, which the grid's items going back
// fill first.
struct PlaceRecipe {
    PlayerKey player;
    std::optional<BlockPos> container;
    std::uint8_t kind{};
    std::uint32_t recipe{};
    bool all{};
    std::uint8_t selected{hotbar_first};
    bool operator==(const PlaceRecipe&) const = default;
};

// The crafting recipes a player knows, from the server's recipe book (for
// the doLimitedCrafting rule): `recipes`, indices of the game data's crafting
// recipes, become known (`known`) or not; with `replace` they are all the
// player knows. Results already shown stay until the grid changes.
inline constexpr std::size_t max_known_recipes = 65536;
struct KnowRecipes {
    PlayerKey player;
    std::vector<std::uint32_t> recipes;
    bool known{true};
    bool replace{};
    bool operator==(const KnowRecipes&) const = default;
};

// A player chooses a beacon's powers in its window (the set_beacon packet):
// with a payment in the window's slot, the payment is used up and the beacon
// at `container` takes the powers, by effect id (one that is not a beacon's
// power counts as none; ids above max_beacon_effect are not admitted).
inline constexpr std::int32_t max_beacon_effect = 255;
struct SetBeacon {
    PlayerKey player;
    std::optional<BlockPos> container;
    std::optional<std::int32_t> primary, secondary;
    bool operator==(const SetBeacon&) const = default;
};

// A player finishes eating or drinking the stack in a hand's slot (36-44 or
// 45), applied while that slot holds the item of `stack` (as the server saw
// it when the use ended) with the same damage and components, whatever its
// count: outside creative mode one of it is used up, and what it leaves (a
// bowl, a bucket, a glass bottle) takes its place, or with some of the stack
// left goes into the inventory (the selected hotbar slot first), thrown from
// `eye` without room.
struct ConsumeItem {
    PlayerKey player;
    std::uint8_t slot{hotbar_first};
    ItemStack stack;
    bool creative{};
    Vec3 eye;
    // Tag 57 resolves the held item's components during consumption. Tag
    // 42 retains separate follow-up effect commands in existing histories.
    bool with_components{};
    // Tag 100 resolves food, consumable and use_remainder together. It
    // also applies any supported potion, stew or bottle effects once.
    bool resolved{};
    bool operator==(const ConsumeItem&) const = default;
};

// A player is hurt by damage that armor reduces (client/fire): each piece
// worn in an armor slot (5-8) that wears when its wearer is hurt (armor and
// the turtle shell; not the elytra) loses `amount` durability less the
// points its enchantments spare it (`spared`, by slot from the helmet's:
// unbreaking, the server's draws; client/ench_unbreaking), breaking at its
// durability; with `fire` (damage of the is_fire tag) the pieces that
// resist fire (netherite) are left alone.
inline constexpr std::int32_t max_armor_wear = 1 << 20;
struct WearArmor {
    PlayerKey player;
    std::int32_t amount{1};
    bool fire{};
    std::array<std::int32_t, 4> spared{};
    bool operator==(const WearArmor&) const = default;
};

// A held or worn item wears (client/combat: a weapon by an attack that
// hurt; client/shield: a shield by an attack it blocked; client/ench_thorns:
// a piece or a held item of thorns by its effect): the stack in `slot` (a
// hotbar slot, the off hand or an armor slot), while it is still of `item`,
// loses `amount` durability if it has any, breaking at its durability.
inline constexpr std::int32_t max_held_wear = 1 << 20;
struct WearHeld {
    PlayerKey player;
    std::uint8_t slot{hotbar_first};
    std::uint16_t item{};
    std::int32_t amount{1};
    bool operator==(const WearHeld&) const = default;
};

// A player who died without keepInventory loses their experience
// (client/xp_death): unless they were a spectator (`drops` false), 7 points
// for each of their levels, at most 100, drop as orbs at `at` (the server
// gives their feet: Circuit's choice), after the items; their levels, points
// and progress are gone.
inline constexpr std::int32_t max_death_experience = 100;
struct LoseExperience {
    PlayerKey player;
    Vec3 at;
    bool drops{};
    bool operator==(const LoseExperience&) const = default;
};

// A player swaps the stacks of the main hand (`slot`, a hotbar slot) and the
// off hand (the swap key).
struct SwapHands {
    PlayerKey player;
    std::uint8_t slot{hotbar_first};
    bool operator==(const SwapHands&) const = default;
};

// A player edits the book and quill in a hotbar slot or the off hand (the
// edit_book packet): its pages become `pages`; with a title it is signed and
// becomes a written book by `author`. Another stack there is left alone.
inline constexpr std::size_t max_book_pages = 100;
inline constexpr std::size_t max_page_units = 1024; // UTF-16 code units
inline constexpr std::size_t max_title_units = 32;
inline constexpr std::size_t max_author_bytes = 64;
struct EditBook {
    PlayerKey player;
    std::uint8_t slot{hotbar_first};
    std::vector<std::string> pages;
    std::optional<std::string> title;
    std::string author;
    bool operator==(const EditBook&) const = default;
};

// A player types a name into their anvil window (UTF-8, at most
// max_item_name UTF-16 code units; empty removes a name).
struct RenameItem {
    PlayerKey player;
    std::string name;
    bool creative{};
    bool operator==(const RenameItem&) const = default;
};

// An operator changes a player's experience (the /xp command): `amount`
// levels or points, added or set.
struct ChangeExperience {
    PlayerKey player;
    std::int32_t amount{};
    bool levels{};
    bool set{};
    bool operator==(const ChangeExperience&) const = default;
};

// PlayerPresence authorizes a join or teleport. A client movement request
// instead has to pass the movement checks against the current avatar.
struct PlayerMove {
    PlayerKey player;
    Vec3 position;
    float yaw{}, pitch{};
    bool on_ground{}, sprinting{};
    bool operator==(const PlayerMove&) const = default;
};
// Change only the voluntary key state for later commands and the
// environment in this tick. Tag 58 always presses, tag 66 releases.
struct PlayerSneak {
    PlayerKey player;
    bool held{true};
    bool operator==(const PlayerSneak&) const = default;
};
// Resume or change selection using the latest accepted position. An
// earlier movement in this batch may still be pending when submitted.
struct PlayerResume {
    PlayerKey player;
    std::uint8_t held{};
    bool operator==(const PlayerResume&) const = default;
};
// A forced point is in the command source's dimension. Its coordinate
// domain includes locations above and below the buildable layers.
[[nodiscard]] inline bool valid_spawn_point(BlockPos position, float angle) noexcept {
    return within_border(position) && position.y >= -20'000'000 && position.y < 20'000'000 &&
           angle >= -180.0f && angle < 180.0f && (angle != 0.0f || !std::signbit(angle));
}
struct PlayerWake {
    PlayerKey player;
    bool operator==(const PlayerWake&) const = default;
};

struct SetPlayerSpawn {
    PlayerKey player;
    BlockPos position;
    float angle{};
    bool operator==(const SetPlayerSpawn&) const = default;
};
// The session supplies the fallback for a dead avatar or a return from the End.
struct PlayerRespawn {
    PlayerKey player;
    Vec3 position;
    bool operator==(const PlayerRespawn&) const = default;
};
// The session resolves a visible network ID before admission. The
// command stores the simulation ID and checks the current hand on use.
struct PlayerUseAnimal {
    PlayerKey player;
    EntityId target;
    std::uint8_t hand{}; // 0 main hand, 1 off hand
    bool inspect_hand{}; // tag 68 chooses the interaction from the current stack
    bool operator==(const PlayerUseAnimal&) const = default;
};
// Feeding is a separate recorded action. Tag 64 always uses a bucket.
struct PlayerFeedAnimal {
    PlayerKey player;
    EntityId target;
    std::uint8_t hand{};
    bool operator==(const PlayerFeedAnimal&) const = default;
};
// Only the session knows the elapsed ticks since the last swing or change
// of held item, and which shield the target has been using for five ticks.
// The rule tick validates the slot, stack, direction, modes and positions.
struct PlayerAttack {
    PlayerKey player, target;
    std::int32_t charge_ticks{};
    std::uint8_t shield_slot{255}; // 255 when not blocking
    bool sprinting{};
    bool operator==(const PlayerAttack&) const = default;
};
// One operator grant per recipient. Split at the effective stack limit
// during execution so a partial insert cannot discard the overflow.
struct PlayerGive {
    PlayerKey player;
    ItemStack unit;
    std::uint16_t count{};
    std::uint64_t stream{};
    bool crouching{};
    bool operator==(const PlayerGive&) const = default;
};
// The target is a simulation identity, never a connection's entity number.
struct PlayerAttackAnimal {
    PlayerKey player;
    EntityId target;
    std::int32_t charge_ticks{};
    bool sprinting{};
    bool operator==(const PlayerAttackAnimal&) const = default;
};
// Active guard in this tick. The view measures the raise delay. Keep
// the slot explicit so replay can recheck the actual hand on impact.
struct PlayerShield {
    PlayerKey player;
    std::uint8_t slot{};
    bool operator==(const PlayerShield&) const = default;
};
// Release a drawn bow. The server measures the hold and chooses the
// random stream. The simulation derives the launch from the player's
// current position, pose, mode, bow and available ammunition.
struct PlayerBow {
    PlayerKey player;
    std::uint8_t slot{};
    std::uint16_t ticks{};
    float yaw{}, pitch{};
    std::uint64_t stream{};
    bool operator==(const PlayerBow&) const = default;
};
// An instantaneous throw carries the rotation from the use packet.
// The simulation resolves the player, hand, position and mode on use.
enum class ThrownItem : std::uint8_t { snowball, egg, bottle, pearl, splash };
template<ThrownItem Kind>
struct PlayerThrow {
    PlayerKey player;
    std::uint8_t slot{};
    float yaw{}, pitch{};
    std::uint64_t stream{};
    bool operator==(const PlayerThrow&) const = default;
};
using PlayerSnowball = PlayerThrow<ThrownItem::snowball>;
using PlayerEgg = PlayerThrow<ThrownItem::egg>;
using PlayerBottle = PlayerThrow<ThrownItem::bottle>;
using PlayerPearl = PlayerThrow<ThrownItem::pearl>;
using PlayerSplash = PlayerThrow<ThrownItem::splash>;
// Default for later first joins. Existing avatars have their own game mode.
struct SetDefaultGameMode {
    std::uint8_t mode{};
    bool operator==(const SetDefaultGameMode&) const = default;
};
struct PlayerMode {
    PlayerKey player;
    std::uint8_t mode{};
    // Tag 50 with mode 2 was a rejected input. Keep it distinct in old logs.
    bool adventure{};
    // Dedicated server override. Unlike a personal change it may also
    // apply while the owner is on the death screen or awaiting credits.
    bool forced{};
    bool operator==(const PlayerMode&) const = default;
};
struct PlayerHurt {
    PlayerKey player;
    float amount{};
    std::uint8_t kind{};
    bool operator==(const PlayerHurt&) const = default;
};
struct PlayerEffect {
    PlayerKey player;
    std::uint8_t id{};
    std::int32_t amplifier{}, duration{}; // 0 removes, -1 is infinite
    bool hidden{}, ambient{}; // hidden suppresses both particles and icon
    bool operator==(const PlayerEffect&) const = default;
};

using CommandBody = std::variant<SetBlock, UseBlock, InsertItem, SpawnItem, RemoveEntity, AddTicket, RemoveTicket,
                                 PlayerUse, PlayerBreak, SetPlayerSlot, PickUp, DropItem, ContainerClick, CloseContainer,
                                 PlayerDeath, PlayerPresence, LevelsStarted, SetGameRule, SetDayTime, SetWeather, SummonEntity, PlayerUseItem,
                                 SetDifficulty, ContainerButton, SetSlotEnabled, RenameItem, ChangeExperience, PlaceRecipe, KnowRecipes, EditBook, SwapHands,
                                 SetBeacon, ConsumeItem, WearArmor, WearHeld, LoseExperience, PlayerMove, PlayerMode, PlayerHurt, PlayerEffect,
                                 PlayerResume, PlayerRespawn, PlayerAttack, PlayerSneak, SpawnAnimal, PlayerUseAnimal, PlayerFeedAnimal,
                                 ScoreMutation, BossMutation, SetPlayerSpawn, PlayerWake, SetDefaultGameMode, PlayerBow, PlayerShield,
                                 PlayerGive, PlayerAttackAnimal, PlayerSnowball, PlayerEgg, PlayerBottle, PlayerPearl, CommandStorage,
                                 PlayerSplash>;

// Admission order is the recorded decision that orders inputs from different
// sources. Network arrival timing on a particular thread never orders commands.
// A command acts in one level: its positions, tickets and entities are that
// level's. Player inventories belong to no level.
struct Command {
    std::uint64_t admission{};
    CommandBody body;
    DimensionId dimension{};
    bool operator==(const Command&) const = default;
};

// Tags from 59 onward require a player history. The corresponding direct
// writes and precomputed wear decisions keep their old behavior.
[[nodiscard]] constexpr bool player_extension(const CommandBody& body) noexcept {
    if (std::holds_alternative<PlayerGive>(body) || std::holds_alternative<PlayerAttackAnimal>(body)) return true;
    if (std::holds_alternative<PlayerSnowball>(body) || std::holds_alternative<PlayerEgg>(body) ||
        std::holds_alternative<PlayerBottle>(body) || std::holds_alternative<PlayerPearl>(body) ||
        std::holds_alternative<PlayerSplash>(body)) return true;
    if (std::holds_alternative<PlayerBow>(body) || std::holds_alternative<PlayerShield>(body)) return true;
    if (std::holds_alternative<SetDefaultGameMode>(body)) return true;
    if (std::holds_alternative<PlayerWake>(body) || std::holds_alternative<SetPlayerSpawn>(body)) return true;
    if (const auto* mode = std::get_if<PlayerMode>(&body)) return mode->adventure || mode->forced;
    if (const auto* key = std::get_if<PlayerSneak>(&body)) return !key->held;
    if (const auto* item = std::get_if<InsertItem>(&body)) return item->replace;
    if (const auto* item = std::get_if<SpawnItem>(&body)) return item->command_summon || item->no_gravity;
    if (const auto* set = std::get_if<SetBlock>(&body)) return set->command_placement || set->spawner;
    if (const auto* eat = std::get_if<ConsumeItem>(&body)) return eat->resolved;
    if (const auto* item = std::get_if<PlayerUseItem>(&body)) return item->trace_view;
    if (const auto* use = std::get_if<PlayerUse>(&body)) return use->cooling || use->wear_stream.has_value();
    if (const auto* mine = std::get_if<PlayerBreak>(&body)) return mine->wear_stream.has_value();
    if (std::holds_alternative<CommandStorage>(body)) return true;
    if (std::holds_alternative<ScoreMutation>(body) || std::holds_alternative<BossMutation>(body)) return true;
    return std::holds_alternative<SpawnAnimal>(body) || std::holds_alternative<PlayerUseAnimal>(body) ||
           std::holds_alternative<PlayerFeedAnimal>(body);
}

[[nodiscard]] inline bool valid_player_extension(const CommandBody& body, DimensionId dimension) noexcept {
    if (const auto* mode = std::get_if<SetDefaultGameMode>(&body))
        return dimension == DimensionId::overworld && mode->mode <= 3;
    if (const auto* storage = std::get_if<CommandStorage>(&body))
        return dimension == DimensionId::overworld && storage->valid();
    if (const auto* bar = std::get_if<BossMutation>(&body))
        return dimension == DimensionId::overworld && bar->valid();
    if (const auto* score = std::get_if<ScoreMutation>(&body))
        return dimension == DimensionId::overworld && score->valid();
    const bool level = valid_dimension(static_cast<std::uint8_t>(dimension));
    if (const auto* item = std::get_if<InsertItem>(&body); item && item->replace) {
        // One addressed block, even when two halves share a menu.
        return level && within_border(item->pos) && item->slot < 27 &&
               (item->stack.empty() ? item->stack == ItemStack{} : item->stack.count <= max_stack_size);
    }
    if (const auto* give = std::get_if<PlayerGive>(&body))
        return level && give->player != PlayerKey{} && give->unit.item && give->unit.count == 1 &&
               give->count && give->count <= 100 * max_stack_size;
    if (const auto* hit = std::get_if<PlayerAttackAnimal>(&body))
        return level && hit->player != PlayerKey{} && hit->target.value && hit->target.value != UINT64_MAX && hit->charge_ticks >= 0;
    if (const auto* shield = std::get_if<PlayerShield>(&body))
        return level && shield->player != PlayerKey{} && shield->slot >= hotbar_first && shield->slot <= offhand_slot;
    if (const auto* eat = std::get_if<ConsumeItem>(&body); eat && eat->resolved) {
        const auto protocol = eat->stack.components.protocol();
        return level && !eat->with_components && eat->player != PlayerKey{} &&
               eat->slot >= hotbar_first && eat->slot <= offhand_slot && !eat->stack.empty() &&
               eat->stack.count <= max_stack_size && (protocol == 769 || protocol == 772) &&
               within_border(eat->eye) && eat->eye.y >= -4096 && eat->eye.y <= 4098;
    }
    const auto aimed = [level](const auto& action) {
        return level && action.player != PlayerKey{} && action.slot >= hotbar_first && action.slot <= offhand_slot &&
               std::abs(action.yaw) <= 360.0f && std::abs(action.pitch) <= 90.0f;
    };
    if (const auto* snow = std::get_if<PlayerSnowball>(&body)) return aimed(*snow);
    if (const auto* egg = std::get_if<PlayerEgg>(&body)) return aimed(*egg);
    if (const auto* bottle = std::get_if<PlayerBottle>(&body)) return aimed(*bottle);
    if (const auto* pearl = std::get_if<PlayerPearl>(&body)) return aimed(*pearl);
    if (const auto* splash = std::get_if<PlayerSplash>(&body)) return aimed(*splash);
    if (const auto* bow = std::get_if<PlayerBow>(&body)) return aimed(*bow);
    if (const auto* mode = std::get_if<PlayerMode>(&body); mode && mode->forced)
        return level && !mode->adventure && mode->mode <= 3 && mode->player != PlayerKey{};
    if (const auto* mode = std::get_if<PlayerMode>(&body); mode && mode->adventure)
        return level && mode->mode == 2 && mode->player != PlayerKey{};
    if (const auto* wake = std::get_if<PlayerWake>(&body))
        return dimension == DimensionId::overworld && wake->player != PlayerKey{};
    if (const auto* target = std::get_if<SetPlayerSpawn>(&body))
        return level && target->player != PlayerKey{} && valid_spawn_point(target->position, target->angle);
    if (const auto* key = std::get_if<PlayerSneak>(&body); key && !key->held)
        return level && key->player != PlayerKey{};
    if (const auto* item = std::get_if<SpawnItem>(&body); item && (item->command_summon || item->no_gravity)) {
        if (!item->command_summon) return false;
        // Supported launch speeds. Command text normalizes signed zeros before admission.
        const auto speed = [](double v) { return std::abs(v) <= 1.0 && (v != 0.0 || !std::signbit(v)); };
        const auto& v = item->velocity;
        return level && within_border(item->position) && speed(v.x) && speed(v.y) && speed(v.z) &&
               !item->stack.empty() && item->stack.count <= 64 && !item->stack.damage && item->stack.components.empty() &&
               item->pickup_delay <= 32767 && item->age >= -32768 && item->age <= 32767;
    }
    if (const auto* use = std::get_if<PlayerUseItem>(&body); use && use->trace_view) {
        // Admitted feet are within +/-4096 and the eye is less than two blocks higher.
        return level && use->player != PlayerKey{} && use->slot >= hotbar_first && use->slot <= offhand_slot &&
               within_border(use->eye) && use->eye.y >= -4096 && use->eye.y <= 4098 &&
               std::abs(use->yaw) <= 360.0f && std::abs(use->pitch) <= 90.0f &&
               use->reach == (use->survival ? 4.5 : 5.0) && !use->hit;
    }
    const auto valid_target = [level](const auto& c) {
        return level && c.player != PlayerKey{} && c.target.value && c.target.value != UINT64_MAX && c.hand <= 1;
    };
    if (const auto* use = std::get_if<PlayerUseAnimal>(&body)) return valid_target(*use);
    if (const auto* feed = std::get_if<PlayerFeedAnimal>(&body)) return valid_target(*feed);
    if (const auto* animal = std::get_if<SpawnAnimal>(&body)) {
        if (animal->natural) {
            const auto species = animal->species;
            return dimension == DimensionId::overworld && within_border(animal->position) &&
                   (species == AnimalSpecies::cow || species == AnimalSpecies::pig || species == AnimalSpecies::chicken) &&
                   !animal->age && !animal->in_love && !animal->egg_lay_time && !animal->wool_color &&
                   animal->variant == AnimalVariant::temperate && !animal->mobile_cow && !animal->mobile_livestock &&
                   !animal->controlled_cow && !animal->controlled_livestock;
        }
        if (animal->variant > AnimalVariant::cold ||
            (animal->variant != AnimalVariant::temperate && animal->species == AnimalSpecies::sheep)) return false;
        if (!level || !valid_animal(animal->species, animal->egg_lay_time.has_value()) ||
            !within_border(animal->position)) return false;
        if (animal->wool_color && (animal->species != AnimalSpecies::sheep || animal->wool_color > 15))
            return false;
        if (animal->species == AnimalSpecies::pig && dimension != DimensionId::overworld) return false;
        const auto modes = animal->controlled_cow + animal->mobile_cow + animal->controlled_livestock + animal->mobile_livestock;
        if (modes == 0) return true;
        const bool flock = animal->species != AnimalSpecies::cow;
        return modes == 1 && flock == (animal->controlled_livestock || animal->mobile_livestock) && dimension == DimensionId::overworld &&
               animal->age >= 0 && animal->in_love >= 0 && (!animal->age || !animal->in_love);
    }
    if (const auto* use = std::get_if<PlayerUse>(&body); use && (use->wear_stream || use->cooling)) {
        if (use->cooling && (use->player == PlayerKey{} || use->slot < hotbar_first || use->slot > offhand_slot))
            return false;
        const auto inside = [](float v) { return v >= 0.0f && v <= 1.0f; };
        return level && !use->spared && use->face <= Direction::east && use->look <= Direction::east &&
               use->horizontal <= Direction::east && is_horizontal(use->horizontal) && use->reach <= 3 && use->free <= 3 &&
               inside(use->cursor_x) && inside(use->cursor_y) && inside(use->cursor_z) &&
               use->yaw >= -360.0f && use->yaw <= 360.0f;
    }
    if (const auto* mine = std::get_if<PlayerBreak>(&body); mine && mine->wear_stream)
        return level && !mine->spared;
    if (const auto* set = std::get_if<SetBlock>(&body)) {
        if (set->spawner) return dimension == DimensionId::overworld && set->command_placement && set->spawner->valid();
        if (set->command_placement) return level;
    }
    return true;
}

// Check the whole batch before the first identity reservation, clock
// update or write. Decoding bytes alone does not select a rule set.
[[nodiscard]] inline bool supports_extension(const Command& command, std::string_view rules,
                                             std::string_view bundle_id = {}) noexcept {
    if (const auto* mode = std::get_if<PlayerMode>(&command.body); mode && (mode->adventure || mode->forced) && rules != portal_rules)
        return false;
    if (const auto* item = std::get_if<InsertItem>(&command.body); item && item->replace && rules != portal_rules)
        return false;
    if (const auto* set = std::get_if<SetBlock>(&command.body); set && set->spawner && rules != portal_rules)
        return false;
    if ((std::holds_alternative<PlayerGive>(command.body) || std::holds_alternative<PlayerAttackAnimal>(command.body)) &&
        rules != portal_rules) return false;
    if (const auto* eat = std::get_if<ConsumeItem>(&command.body); eat && eat->resolved) {
        if (rules != portal_rules) return false;
        const auto version = eat->stack.components.protocol() == 769 ? "java-1.21.4" : "java-1.21.8";
        if (!bundle_id.empty() && bundle_id != version) return false;
    }
    if (std::holds_alternative<PlayerShield>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<PlayerPearl>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<PlayerSplash>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<PlayerBottle>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<PlayerEgg>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<PlayerSnowball>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<PlayerBow>(command.body) && rules != portal_rules) return false;
    if (const auto* use = std::get_if<PlayerUse>(&command.body); use && use->cooling && rules != portal_rules)
        return false;
    if (std::holds_alternative<SetDefaultGameMode>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<PlayerWake>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<SetPlayerSpawn>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<BossMutation>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<CommandStorage>(command.body) && rules != portal_rules) return false;
    if (std::holds_alternative<ScoreMutation>(command.body) && rules != portal_rules) return false;
    if (const auto* animal = std::get_if<SpawnAnimal>(&command.body)) {
        if (animal->natural && rules != portal_rules) return false;
        if (animal->variant != AnimalVariant::temperate &&
            (rules != portal_rules || bundle_id != "java-1.21.8")) return false;
        if (animal->wool_color && rules != portal_rules) return false;
        if (animal->species == AnimalSpecies::pig && rules != portal_rules) return false;
        if ((animal->mobile_cow || animal->controlled_cow || animal->controlled_livestock ||
             animal->mobile_livestock) && rules != portal_rules)
            return false;
    }
    if (const auto* item = std::get_if<SpawnItem>(&command.body); item && item->no_gravity && rules != portal_rules)
        return false;
    return !player_extension(command.body) ||
           (has_player_rules(rules) && valid_player_extension(command.body, command.dimension));
}

[[nodiscard]] inline bool supports_extensions(const std::vector<Command>& commands, std::string_view rules,
                                              std::string_view bundle_id = {}) noexcept {
    return std::ranges::all_of(commands, [=](const Command& c) { return supports_extension(c, rules, bundle_id); });
}

// Single-owner (coordinator) queue. Cancellation succeeds only before the
// command is drained into a tick.
class CommandQueue {
public:
    // `first_admission` continues the numbering of an earlier run, so that
    // admissions stay strictly increasing across restarts.
    explicit CommandQueue(std::size_t capacity = 65536, std::uint64_t first_admission = 1)
        : capacity_(capacity), next_(first_admission) {}
    Result<std::uint64_t> admit(CommandBody body, DimensionId dimension = DimensionId::overworld) {
        if (!valid_player_extension(body, dimension)) return std::unexpected(ErrorCode::invalid_argument);
        if (pending_.size() >= capacity_) return std::unexpected(ErrorCode::capacity_exceeded);
        // Records store a game rule's name in at most 64 letters.
        if (const auto* rule = std::get_if<SetGameRule>(&body);
            rule && (rule->name.empty() || rule->name.size() > max_game_rule_name
                     || !std::ranges::all_of(rule->name, [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'); })))
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* day = std::get_if<SetDayTime>(&body); day && day->time < 0) return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* know = std::get_if<KnowRecipes>(&body); know && know->recipes.size() > max_known_recipes)
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* edit = std::get_if<EditBook>(&body);
            edit && (edit->pages.size() > max_book_pages || edit->author.size() > max_author_bytes
                     || std::ranges::any_of(edit->pages, [](const std::string& p) { return p.size() > 3 * max_page_units; })
                     || (edit->title && edit->title->size() > 3 * max_title_units)))
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* set = std::get_if<SetDifficulty>(&body); set && set->difficulty > max_difficulty)
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* summon = std::get_if<SummonEntity>(&body); summon && !valid_entity_type(summon->type))
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* beacon = std::get_if<SetBeacon>(&body);
            beacon && std::ranges::any_of(std::array{beacon->primary, beacon->secondary},
                                          [](std::optional<std::int32_t> e) { return e && (*e < 0 || *e > max_beacon_effect); }))
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* weather = std::get_if<SetWeather>(&body);
            weather && (static_cast<std::uint8_t>(weather->kind) >= weather_kind_count || weather->duration < 0))
            return std::unexpected(ErrorCode::invalid_argument);
        if (next_ == UINT64_MAX) return std::unexpected(ErrorCode::counter_overflow);
        const auto id = next_++;
        pending_.emplace(id, std::pair{std::move(body), dimension});
        return id;
    }
    bool cancel(std::uint64_t admission) { return pending_.erase(admission) == 1; }
    [[nodiscard]] std::size_t size() const noexcept { return pending_.size(); }
    [[nodiscard]] std::uint64_t next_admission() const noexcept { return next_; }
    // Availability for a single-owner batch. Does not validate command
    // bodies, reserve slots, or make cancelled admission IDs reusable.
    [[nodiscard]] bool can_admit(std::size_t count) const noexcept {
        return count <= capacity_ - pending_.size() && count <= UINT64_MAX - next_;
    }
    // Read in admission order without draining. The predicate must not
    // mutate this single-owner queue during traversal.
    template<class Predicate>
    [[nodiscard]] bool all_pending(Predicate&& accept) const {
        for (const auto& [id, entry] : pending_)
            if (!accept(id, entry.first, entry.second)) return false;
        return true;
    }
    std::vector<Command> drain() {
        std::vector<Command> out;
        out.reserve(pending_.size());
        for (auto& [id, entry] : pending_) out.push_back({id, std::move(entry.first), entry.second});
        pending_.clear();
        return out;
    }

private:
    std::size_t capacity_;
    std::uint64_t next_;
    std::map<std::uint64_t, std::pair<CommandBody, DimensionId>> pending_;
};

} // namespace circuit::contracts
