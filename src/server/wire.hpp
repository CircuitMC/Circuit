// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/waypoint.hpp>
#include "recipe_book.hpp"
#include "signed_chat.hpp"
#include "registries.hpp"
#include <circuit/contracts/animal.hpp>
#include <circuit/contracts/fish.hpp>
#include <circuit/contracts/exhibit.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/contracts/statistics.hpp>
#include <circuit/contracts/container_use.hpp>
#include <circuit/contracts/instrument.hpp>
#include <circuit/contracts/bundle_use.hpp>
#include <circuit/contracts/workstation.hpp>
#include <circuit/contracts/cake_use.hpp>
#include <circuit/contracts/tool_use.hpp>
#include <circuit/contracts/vessel_use.hpp>
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/maps.hpp>
#include <circuit/contracts/villager.hpp>
#include <circuit/contracts/equipped.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/protocol/packets.hpp>
#include <array>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <string>
#include <variant>
#include <vector>

// Version adapter for the Java Edition wire protocol: resolved packet ids,
// builders for clientbound packets and parsers for serverbound play packets.
// Layouts follow the cited revision of minecraft.wiki "Java Edition
// protocol/Packets" for the adapter's protocol number.
namespace circuit::server {

using protocol::Bytes;
using protocol::Uuid;
using protocol::WirePosition;

using Vec3 = contracts::Vec3;

// What the block entities of one column, and each of them, may add to a
// packet. A frame holds 2,097,151 bytes (net/outbox.cpp) and the blocks,
// light and height maps of a column need room as well.
inline constexpr std::size_t max_column_client_data = 1u << 20;
inline constexpr std::size_t max_block_client_data = 1u << 17;

// Writes a block entity's data for a client. Larger data than one block may
// send is left out, and the client shows the plain block.
void write_client_data(protocol::Writer& out, const protocol::nbt::Tag& tag);

struct ProfileProperty {
    std::string name, value;
    std::optional<std::string> signature;
};

struct PlayerListEntry {
    Uuid uuid;
    std::string name;
    std::vector<ProfileProperty> properties;
    std::int32_t game_mode{};
    bool listed{true};
    std::int32_t latency{};
    bool show_hat{};
    std::shared_ptr<const signed_chat::Profile> chat_session{};
};

// Serverbound play packets the server acts on.
// An item stack as the protocol sends it: wire item id, count, damage and
// the other data components (canonical, see protocol/components.hpp).
struct WireStack {
    std::int32_t item{};
    std::int32_t count{};
    std::int32_t damage{};
    contracts::ComponentPatch components{};
    bool operator==(const WireStack&) const = default;
};

namespace intent {
struct Move {
    std::optional<Vec3> position;
    std::optional<std::pair<float, float>> rotation; // yaw, pitch
    bool on_ground{};
};
struct MoveVehicle {
    Vec3 position;
    float yaw{}, pitch{};
    bool on_ground{};
};
struct PaddleBoat { bool left{}, right{}; };
struct VehicleInventory {};
struct MountJump {
    std::uint8_t strength{};
    bool release{};
};
struct ConfirmTeleport {
    std::int32_t id{};
};
struct Dig {
    std::int32_t status{}; // 0 started, 1 cancelled, 2 finished, 3/4 drop, 5 release, 6 swap
    WirePosition pos;
    std::int8_t face{};
    std::int32_t sequence{};
};
struct CommandBlock {
    WirePosition pos;
    std::int32_t mode{};
    std::string command;
    std::uint8_t flags{};
    std::optional<std::int32_t> cart{};
};
// The window of a structure block, with the numbers brought into its limits,
// or of a jigsaw block.
struct EditorBlock {
    WirePosition pos;
    contracts::editor::Action action{};
    contracts::editor::Record cell;
    std::string refused_name; // a text that is no name; the cell's is empty then
    // A joint that is neither "rollable" nor "aligned" leaves the old one.
    bool keep_joint{};
};
struct JigsawGenerate {
    WirePosition pos;
    std::int32_t levels{};
    bool keep_jigsaws{};
};
struct SignUpdate {
    WirePosition pos;
    bool front{};
    std::array<std::string, 4> lines{};
};
struct UseOn {
    std::int32_t hand{};
    WirePosition pos;
    std::int32_t face{}; // 0 down, 1 up, 2 north, 3 south, 4 west, 5 east
    float cursor_x{}, cursor_y{}, cursor_z{};
    bool inside{};
    std::int32_t sequence{};
};
struct Use {
    std::int32_t hand{};
    std::int32_t sequence{};
    float yaw{}, pitch{}; // the view the item is used along
};
struct HeldSlot {
    std::int16_t slot{};
};
struct CreativeSlot {
    std::int16_t slot{};
    std::int32_t count{};
    std::int32_t item{};
    std::int32_t damage{};
    contracts::ComponentPatch components{};
    std::string refused{}; // why the stack's components were refused; empty when read
};
struct BundleSelection {
    std::int32_t slot{};
    std::int32_t index{};
};
struct ContainerClick {
    std::int32_t window{};
    std::int32_t state{};
    std::int16_t slot{};
    std::int8_t button{};
    std::int32_t mode{};
    // The client's predicted slots and carried stack. A stack is nullopt when
    // the prediction names data components the server cannot compare (hashed
    // components, or refused ones; it is then sent again); `unknown` when the
    // prediction could not be read at all.
    std::vector<std::pair<std::int16_t, std::optional<WireStack>>> changed;
    std::optional<WireStack> carried;
    bool unknown{};
};
struct ContainerClose {
    std::int32_t window{};
};
// A button of the open window: a stonecutter's recipe.
struct SelectTrade {
    std::int32_t index{};
};
struct ContainerButton {
    std::int32_t window{};
    std::int32_t button{};
};
// The powers chosen in the open beacon window, by effect id (set_beacon).
struct SetBeacon {
    std::optional<std::int32_t> primary, secondary;
};
// Client information includes the visible skin parts (cape, jacket, sleeves,
// trouser legs, hat, bits 0 to 6), main hand (0 left, 1 right), and consent
// to show the player's profile in server status.
struct ClientInformation {
    std::uint8_t skin_parts{};
    std::uint8_t main_hand{1};
    bool allow_server_listings{};
    std::int8_t view_distance{8}; // raw client preference before server limits
    std::uint8_t chat_visibility{}; // 0 full, 1 commands only, 2 hidden
    std::string locale{};
};
// Interact uses the connection's network entity number. The reported
// sneaking bit is independent of the player's effective pose.
struct Attack {
    std::int32_t entity{};
    bool sneaking{};
};
struct Interact {
    struct Point { float x{}, y{}, z{}; };
    std::int32_t entity{}, hand{}; // 0 main, 1 off
    bool sneaking{};
    std::optional<Point> point{}; // Entity-relative hit for action 2 only.
};
// A spectator's teleport to an entity, from the spectator menu (teleport_to_entity).
struct TeleportToEntity {
    Uuid target;
};
// The player swings an arm (0 the main hand, 1 the off hand).
struct Swing {
    std::int32_t hand{};
};
// The name typed into the open anvil window.
struct RenameItem {
    std::string name;
};
// A slot of the open window enabled or disabled (a crafter's grid).
struct SlotState {
    std::int32_t window{};
    std::int32_t slot{};
    bool enabled{};
};
struct Command {
    std::string text;
    std::shared_ptr<const signed_chat::Envelope> envelope{};
};
struct Chat {
    std::string text;
    bool has_signature{}; // presence only, never proof of identity
    bool valid_empty_ack{true}; // no signed messages pending on an offline connection
    std::shared_ptr<const signed_chat::Envelope> envelope{};
};
struct Sneak {
    bool sneaking{};
    std::optional<std::uint8_t> directions{};
    std::uint8_t keys{}; // all of them: forward, backward, left, right, jump, sneak, sprint
};
struct Flying {
    bool flying{};
};
struct Glide {};
struct Loaded {};
// Client status: 0 asks to respawn after death.
struct ClientCommand {
    std::int32_t action{};
};
struct Wake {};
struct Sprint {
    bool sprinting{};
};
// A recipe the player saw in the recipe book (by display id), and a book's
// settings (0 crafting, 1 furnace, 2 blast furnace, 3 smoker).
struct AdvancementTab {
    std::optional<std::string> id;
};
struct RecipeSeen {
    std::int32_t display{};
};
struct RecipeBookSettings {
    std::int32_t book{};
    bool open{};
    bool filtering{};
};
// A book and quill edited (hand: a hotbar slot 0-8 or the off hand 40): its
// pages, and a title when it is signed.
struct EditBook {
    std::int32_t hand{};
    std::vector<std::string> pages;
    std::optional<std::string> title;
};
// A recipe of the book placed into a window (by display id), once more or
// as many times as fit.
struct PlaceRecipe {
    std::int32_t window{};
    std::int32_t display{};
    bool all{};
};
// The mode menu of protocol 772 asks for a mode without a command.
struct ModeRequest {
    std::uint8_t mode{};
};
// How many chunks per tick the client asks for after a batch.
struct ChunkRate {
    float chunks{};
};
// The middle mouse button: ask for the item of a block or of an entity.
// `data` asks for the block's own data too, which only creative grants.
struct Pick {
    std::optional<protocol::WirePosition> block{};
    std::int32_t entity{};
    bool data{};
};
} // namespace intent
using Intent = std::variant<intent::Move, intent::ConfirmTeleport, intent::Dig, intent::UseOn, intent::Use,
                            intent::HeldSlot, intent::CreativeSlot, intent::Command, intent::Chat, intent::Sneak,
                            intent::Flying, intent::Loaded, intent::BundleSelection, intent::ContainerClick, intent::ContainerClose,
                            intent::ClientCommand, intent::Wake, intent::Sprint, intent::ContainerButton, intent::SelectTrade, intent::SlotState, intent::RenameItem,
                            intent::AdvancementTab, intent::RecipeSeen, intent::RecipeBookSettings, intent::PlaceRecipe, intent::EditBook,
                            intent::SetBeacon, intent::ClientInformation, intent::Attack, intent::TeleportToEntity, intent::Swing,
                            intent::Interact, intent::Glide, intent::SignUpdate, intent::CommandBlock, intent::EditorBlock, intent::JigsawGenerate,
                            intent::MoveVehicle, intent::PaddleBoat, intent::VehicleInventory, intent::MountJump, intent::Pick, intent::ChunkRate, intent::ModeRequest>;

// Told of a part of a packet that cannot be encoded, by its name. True lets
// the packet go out without the data of that part.
using Tolerance = std::function<bool(const std::exception&, std::string_view)>;

class Wire {
public:
    explicit Wire(std::int32_t protocol);
    // With what item components may refer to (the registries the server sends).
    Wire(std::int32_t protocol, protocol::ComponentContext components);

    [[nodiscard]] std::int32_t protocol() const noexcept { return protocol_; }
    [[nodiscard]] const protocol::PacketIds& ids() const noexcept { return ids_; }

    // Append one unframed packet to a caller-owned output buffer.
    // For chunks and light, the section encoder writes the rest in place.
    void begin_chunk(protocol::Writer& out) const;
    void begin_biomes(protocol::Writer& out) const;
    void begin_light(protocol::Writer& out, std::int32_t x, std::int32_t z) const;
    void chunk_center(protocol::Writer& out, std::int32_t x, std::int32_t z) const;
    void chunk_batch_finished(protocol::Writer& out, std::int32_t count) const;
    void block_update(protocol::Writer& out, WirePosition pos, std::int32_t state) const;
    void block_event(protocol::Writer& out, WirePosition pos, std::uint8_t event, std::uint8_t param, std::int32_t block) const;
    void level_event(protocol::Writer& out, std::int32_t event, WirePosition pos, std::int32_t data, bool global = false) const;
    void block_changed_ack(protocol::Writer& out, std::int32_t sequence) const;
    void keep_alive(protocol::Writer& out, std::int64_t id) const;
    void take_item_entity(protocol::Writer& out, std::int32_t collected, std::int32_t collector, std::int32_t count) const;
    void block_entity_data(protocol::Writer& out, WirePosition at, std::int32_t type, const protocol::nbt::Tag& tag) const;
    void explosion(protocol::Writer& out, Vec3 center, std::optional<Vec3> impulse = {}, bool large = true) const;
    void sound(protocol::Writer& out, contracts::SoundEvent sound, contracts::BlockPos at, float pitch, std::int64_t seed) const;
    void spawn_entity(protocol::Writer& out, std::int32_t id, Uuid uuid, std::int32_t type, Vec3 pos, float pitch,
                      float yaw, float head_yaw, std::int32_t data, Vec3 velocity = {}) const;
    void item_metadata(protocol::Writer& out, std::int32_t id, const WireStack& stack, bool no_gravity = false) const;
    void tnt_metadata(protocol::Writer& out, std::int32_t id, std::int32_t fuse) const;
    void orb_metadata(protocol::Writer& out, std::int32_t id, std::int32_t value) const;
    void entity_position(protocol::Writer& out, std::int32_t id, Vec3 pos, float yaw, float pitch, bool on_ground) const;
    void remove_entities(protocol::Writer& out, const std::vector<std::int32_t>& ids) const;
    void container_content(protocol::Writer& out, std::int32_t window, std::int32_t state_id, const std::vector<WireStack>& slots, const WireStack& carried) const;
    void container_slot(protocol::Writer& out, std::int32_t window, std::int32_t state_id, std::int16_t index, const WireStack& stack) const;
    void cursor_item(protocol::Writer& out, const WireStack& stack) const;

    // Id of a serverbound packet name, for dispatch.
    [[nodiscard]] std::int32_t serverbound(protocol::State state, std::string_view name) const {
        return ids_.id(state, protocol::Bound::serverbound, name);
    }

    // Status and login.
    Bytes status_response(std::string_view json) const;
    Bytes pong_response(std::int64_t payload) const;
    // A complete JSON text component.
    Bytes login_refused(std::string_view json) const;
    Bytes login_disconnect(std::string_view reason) const; // a reason as for Outbox::kick
    Bytes encryption_request(std::span<const std::byte> public_key, std::span<const std::byte> verify_token,
                             bool should_authenticate) const;
    Bytes set_compression(std::int32_t threshold) const;
    Bytes login_success(Uuid uuid, std::string_view name, const std::vector<ProfileProperty>& properties) const;

    Bytes transfers_disabled() const;

    enum class LinkType : std::uint8_t {
        bug_report, community_guidelines, support, status, feedback, community, website, forums, news, announcements
    };
    struct Link {
        std::string_view url;
        LinkType type{LinkType::bug_report};
        const protocol::nbt::Tag* label{}; // a custom component replaces the named type
    };
    Bytes server_links(protocol::State state, std::span<const Link> links) const;
    Bytes transfer(protocol::State state, std::string_view host, std::uint16_t port) const;

    // Configuration.
    Bytes cookie_request(protocol::State state, std::string_view key) const;
    Bytes store_cookie(protocol::State state, std::string_view key, std::span<const std::byte> value) const;
    Bytes plugin_message(protocol::State state, std::string_view channel, std::span<const std::byte> data) const;
    Bytes config_plugin_message(std::string_view channel, std::span<const std::byte> data) const;
    Bytes config_disconnect(std::string_view reason) const;
    Bytes config_keep_alive(std::int64_t id) const;
    Bytes feature_flags(const std::vector<std::string_view>& flags) const;
    Bytes known_packs(std::string_view version) const;
    Bytes known_packs(std::string_view version, std::string_view experiment) const;
    // Only some entries with their definitions.
    Bytes registry_data(std::string_view registry,
                        const std::vector<std::pair<std::string_view, std::optional<protocol::nbt::Tag>>>& entries) const;
    Bytes registry_data(std::string_view registry, const std::vector<std::string_view>& entries) const;
    Bytes registry_data(std::string_view registry,
                        const std::vector<std::pair<std::string_view, protocol::nbt::Tag>>& entries) const;
    Bytes finish_configuration() const;
    // Update Tags (configuration): tag entries are numeric ids in `registries`.
    Bytes update_tags(const std::vector<NumberedTags>& tags, bool play = false) const;
    // Both codecs were prepared for the same version and registry layout.
    void take_components(Wire&& next) {
        components_ctx_ = std::move(next.components_ctx_);
        admission_ctx_ = std::move(next.admission_ctx_);
    }

    // Play.
    struct JoinGame {
        std::int32_t entity_id{};
        std::int32_t max_players{};
        std::int32_t view_distance{};
        std::int32_t simulation_distance{};
        std::int32_t dimension_type{};
        std::uint8_t game_mode{};
        std::int64_t hashed_seed{};
        // Borrowed only by join_game. The caller supplies the order, which
        // need not match the registry IDs in the server's data pack.
        std::span<const contracts::DimensionId> dimensions{contracts::level_order.data(), 1};
        contracts::DimensionId dimension{contracts::DimensionId::overworld};
        std::int32_t sea_level{-63};
        bool flat{true};
        std::int32_t portal_cooldown{};
        std::uint8_t keep_data{}; // Respawn only. Bit 0 keeps attributes, bit 1 keeps entity data.
        std::int8_t previous_game_mode{-1};
        struct DeathLocation {
            contracts::DimensionId dimension{};
            contracts::BlockPos position{};
        };
        std::optional<DeathLocation> last_death{};
        bool secure_chat{};
        // Login only. Later changes of the rules behind the last three
        // arrive as events.
        bool hardcore{}, reduced_debug_info{}, respawn_screen{true}, limited_crafting{};
    };
    Bytes join_game(const JoinGame& j) const;
    // Respawning in the current world or switching worlds.
    Bytes respawn(const JoinGame& j) const;
    // Combat notifications go to the victim. A fatal first wound
    // can end the session on the same turn, with elapsed time zero.
    [[nodiscard]] Bytes combat_enter() const;
    [[nodiscard]] Bytes combat_end(std::int32_t elapsed_ticks) const;
    // The death screen, with the death message.
    Bytes statistics(const contracts::Statistics& current, const contracts::Statistics& sent = {}) const;
    Bytes combat_kill(std::int32_t entity_id, const protocol::nbt::Tag& message) const;
    // An entity was hurt (red flash and sound), with the damage type's
    // registry id and the entities that caused and dealt it (none: -1).
    Bytes damage_event(std::int32_t entity_id, std::int32_t damage_type, std::int32_t cause = -1, std::int32_t direct = -1,
                       std::optional<Vec3> source = {}) const;
    // A hurt's animation for the one hurt (hurt_animation): the angle to
    // what hurt them, less their yaw (client/combat).
    Bytes hurt_animation(std::int32_t entity_id, float angle) const;
    // How far a player has dug into a block, for everyone else. Nothing
    // caps the stage, and -1 removes it.
    Bytes block_destruction(std::int32_t digger, WirePosition at, std::int32_t stage) const;
    // Particles at a place (level_particles): `count` of them spread by
    // `offset` at `speed`, or with a count of 0 one moving along `offset`.
    enum class Particle : std::uint8_t { damage_indicator, sweep_attack, splash, bubble, fishing, note, dust_plume };
    Bytes particles(Particle particle, Vec3 at, Vec3 offset, float speed, std::int32_t count) const;
    // State is the protocol block state, after registry mapping.
    Bytes stand_particles(Vec3 at, bool small) const;
    Bytes resin_trail(Vec3 start, Vec3 end, bool outward, int duration) const;
    Bytes pale_fragments(Vec3 at, bool core) const;
    Bytes landing_particles(Vec3 at, std::int32_t state, std::int32_t count) const;
    Bytes game_event(std::uint8_t event, float value) const;
    Bytes win_game() const;
    Bytes player_abilities(std::uint8_t flags, float flying_speed, float fov_modifier) const;
    Bytes set_held_slot(std::int32_t slot) const;
    Bytes set_health(float health, std::int32_t food, float saturation) const;
    Bytes spawn_position(WirePosition pos, float angle) const;
    Bytes server_data(std::string_view motd, std::span<const std::byte> icon = {}) const;
    // Portals lead no farther out than `limit`.
    Bytes initialize_border(const contracts::WorldBorder& border = {}, std::int32_t limit = 29'999'984) const;
    Bytes border_size(double diameter) const;
    Bytes border_lerp(double from, double to, std::int64_t milliseconds) const;
    Bytes border_center(double x, double z) const;
    Bytes border_warning_distance(std::int32_t blocks) const;
    Bytes border_warning_delay(std::int32_t seconds) const;
    Bytes ticking_state(float rate, bool frozen) const;
    Bytes ticking_step(std::int32_t steps) const;
    Bytes set_time(std::int64_t world_age, std::int64_t time_of_day, bool advancing) const;
    Bytes chunk_center(std::int32_t x, std::int32_t z) const;
    Bytes chunk_batch_start() const;
    Bytes chunk_batch_finished(std::int32_t count) const;
    Bytes chunk(Bytes fields) const; // the level_chunk_with_light fields after the id
    Bytes light_update(std::int32_t x, std::int32_t z, Bytes light) const; // light from write_light
    Bytes forget_chunk(std::int32_t x, std::int32_t z) const;
    Bytes block_update(WirePosition pos, std::int32_t state) const;
    // A block event (a chest's lid: event 1 with its viewers), with the
    // block's registry id.
    Bytes block_event(WirePosition pos, std::uint8_t event, std::uint8_t param, std::int32_t block) const;
    // A map's data for a player carrying it: its scale and lock, its markers
    // (when they changed) and a patch of its colors (`columns` by `rows`
    // pixels from `x`, `z`, row by row; none when `columns` is 0).
    struct MapPatch {
        std::uint8_t x{}, z{}, columns{}, rows{};
        std::vector<std::uint8_t> colors;
    };
    Bytes map_item_data(std::int32_t map, std::uint8_t scale, bool locked, std::optional<std::span<const gameplay::MapMarker>> markers,
                        const MapPatch& patch) const;
    // The caller chooses the receiver and position. The global flag is
    // carried in this packet independently of that choice.
    Bytes level_event(std::int32_t event, WirePosition pos, std::int32_t data, bool global = false) const;
    Bytes block_changed_ack(std::int32_t sequence) const;
    Bytes player_rotation(float yaw, float pitch) const;
    Bytes player_look_at(Vec3 point, std::optional<std::int32_t> entity, bool eyes) const;
    // The relative mask covers x, y, z, yaw, pitch, the three velocity
    // components and rotation of the velocity. No flags means absolute.
    Bytes player_position(std::int32_t teleport_id, Vec3 pos, float yaw, float pitch,
                          std::uint32_t relative = 0, Vec3 delta = {}) const;
    Bytes keep_alive(std::int64_t id) const;
    Bytes system_chat(const protocol::nbt::Tag& text, bool overlay = false) const;
    enum class TitlePart { title, subtitle, actionbar };
    Bytes title_text(TitlePart part, const protocol::nbt::Tag& text) const;
    Bytes title_times(std::int32_t fade_in, std::int32_t stay, std::int32_t fade_out) const;
    Bytes clear_titles(bool reset_times) const;
    Bytes show_dialog(std::int32_t index) const;
    Bytes show_dialog(const protocol::nbt::Tag& definition) const;
    Bytes clear_dialog() const;
    enum class BossColor { pink, blue, red, green, yellow, purple, white };
    enum class BossOverlay { progress, notched_6, notched_10, notched_12, notched_20 };
    struct BossFlags {
        bool darken_screen{}, play_music{}, create_fog{};
    };
    Bytes boss_add(Uuid id, const protocol::nbt::Tag& name, float progress,
                   BossColor color, BossOverlay overlay, BossFlags flags) const;
    Bytes boss_remove(Uuid id) const;
    Bytes boss_progress(Uuid id, float progress) const;
    Bytes boss_name(Uuid id, const protocol::nbt::Tag& name) const;
    Bytes boss_style(Uuid id, BossColor color, BossOverlay overlay) const;
    Bytes boss_flags(Uuid id, BossFlags flags) const;
    // Offline player message. Supply the broadcast time and the receiving
    // connection's delivery index (only protocol 772 writes that index).
    Bytes player_chat(Uuid sender, std::string_view text, const protocol::nbt::Tag& display_name,
                      std::int64_t timestamp_ms, std::int32_t global_index) const;
    // A command message has no signing history or delivery index.
    enum class CommandChat : std::uint8_t { action, incoming, outgoing, announce, team_incoming, team_outgoing };
    Bytes command_chat(CommandChat kind, const protocol::nbt::Tag& text, const protocol::nbt::Tag& sender,
                       const protocol::nbt::Tag* target = nullptr) const;
    // Explicit commands use a direct sound holder, including user namespaces.
    Bytes dragon_sound(bool fatal, Vec3 at, float pitch, std::int64_t seed) const;
    Bytes play_named_sound(std::string_view name, std::uint8_t source, Vec3 at,
                           float volume, float pitch, std::int64_t seed) const;
    Bytes stop_sound(std::optional<std::uint8_t> source, std::string_view name = {}) const;
    // A kind with options needs their bytes (particle_options::encode), and
    // no other kind takes any.
    Bytes simple_particle(std::string_view name, Vec3 at, Vec3 delta, float speed,
                          std::int32_t count, bool force, std::span<const std::byte> options = {}) const;

    // Offline initialization includes an absent chat session and all list fields.
    bool is_chat_session(std::int32_t id) const;
    bool is_chat_ack(std::int32_t id) const;
    Bytes player_chat_session(Uuid player, const signed_chat::Profile& profile) const;
    Bytes signed_player_chat(Uuid player, const signed_chat::Delivery& delivery, std::int32_t global_index,
                             const protocol::nbt::Tag& display, std::optional<CommandChat> kind = {},
                             const protocol::nbt::Tag* target = nullptr,
                             const protocol::nbt::Tag* decorated = nullptr) const;
    Bytes player_info_add(const std::vector<PlayerListEntry>& players, bool initialize = false) const;
    Bytes player_info_hat(Uuid player, bool visible) const;
    // A player's new game mode for the player list (player_info_update, that action alone).
    Bytes player_info_game_mode(Uuid player, std::int32_t game_mode) const;
    Bytes player_info_latency(std::span<const std::pair<Uuid, std::int32_t>> players) const;
    // What the client's view follows (set_camera): an entity, or its own player.
    Bytes set_camera(std::int32_t entity) const;
    // An item cooldown group's cooldown (an item's id on both protocols), in ticks.
    Bytes cooldown(std::string_view group, std::int32_t ticks) const;
    // What an entity wears and holds, by equipment slot (0 the main hand, 1
    // the off hand, 2 the feet to 5 the head), the slots given in order.
    Bytes set_equipment(std::int32_t entity, std::span<const std::pair<std::uint8_t, WireStack>> slots) const;
    // An entity's animation (animate): 0 swinging the main arm, 3 the off
    // arm, 4 a critical hit on it.
    Bytes animate(std::int32_t entity, std::uint8_t animation) const;
    Bytes player_info_remove(const std::vector<Uuid>& players) const;
    Bytes player_waypoint(Uuid subject, WirePosition block, bool update, const contracts::LocatorIcon& icon = {}) const;
    Bytes chunk_waypoint(Uuid subject, std::int32_t x, std::int32_t z, bool update, const contracts::LocatorIcon& icon = {}) const;
    Bytes azimuth_waypoint(Uuid subject, float radians, bool update, const contracts::LocatorIcon& icon = {}) const;
    Bytes untrack_player(Uuid subject) const;
    Bytes spawn_entity(std::int32_t id, Uuid uuid, std::int32_t type, Vec3 pos, float pitch, float yaw, float head_yaw,
                       std::int32_t data, Vec3 velocity = {}) const;
    Bytes take_item_entity(std::int32_t collected, std::int32_t collector, std::int32_t count) const;
    // Ammunition is a gameplay item ID. A zero ID is a legacy
    // ordinary arrow with no additional payload.
    [[nodiscard]] std::int32_t arrow_type(std::uint16_t ammunition) const;
    struct ArrowData {
        std::optional<std::uint8_t> flags{};
        std::optional<bool> critical{};
        std::optional<std::uint8_t> pierce{};
        std::optional<bool> in_ground{};
        std::optional<std::int32_t> color{};
    };
    [[nodiscard]] Bytes arrow_metadata(std::int32_t id, const ArrowData& data) const;
    struct TridentData {
        std::optional<std::uint8_t> flags{}, loyalty{};
        std::optional<bool> returning{}, in_ground{}, glint{};
    };
    [[nodiscard]] Bytes trident_metadata(std::int32_t id, const TridentData& data) const;
    // A throw follows the projectile. Riptide follows the spinning player.
    [[nodiscard]] Bytes trident_launch(std::int32_t id, std::uint8_t riptide, std::int64_t seed) const;
    enum class FishingSound : std::uint8_t { reel, bite, cast, splash };
    [[nodiscard]] Bytes fishing_sound(FishingSound cue, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                                      float volume, float pitch, std::int64_t seed) const;
    // The wire stores the hooked entity number plus one, or zero to clear it.
    [[nodiscard]] Bytes fishing_metadata(std::int32_t id, std::optional<std::int32_t> hooked,
                                         std::optional<bool> biting) const;
    enum class TridentSound : std::uint8_t { hit, ground, loyalty, drowned, thunder };
    [[nodiscard]] Bytes trident_sound(TridentSound cue, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                                      float pitch, std::int64_t seed) const;
    [[nodiscard]] Bytes exhibit_metadata(std::int32_t id, contracts::ExhibitType type,
        const contracts::Exhibit& data, std::optional<WireStack> item, std::int32_t block,
        bool dirty = false) const;
    [[nodiscard]] Bytes wall_metadata(std::int32_t id, std::optional<std::uint8_t> flags,
                                       bool silent, bool no_gravity, std::optional<std::uint8_t> direction,
                                       std::optional<std::uint8_t> variant, std::optional<WireStack> item,
                                       std::optional<std::uint8_t> rotation) const;
    [[nodiscard]] Bytes fireball_metadata(std::int32_t id, std::optional<std::uint8_t> flags, bool silent,
                                          bool no_gravity, const std::optional<WireStack>& item, bool dangerous = false) const;
    [[nodiscard]] Bytes cloud_metadata(std::int32_t id, std::optional<float> radius,
                                       std::optional<bool> waiting, std::optional<std::int32_t> color,
                                       bool dragon_breath = false) const;
    [[nodiscard]] Bytes firework_metadata(std::int32_t id, const WireStack& stack, bool angled,
                                          std::optional<std::int32_t> attached_to = {}) const;
    [[nodiscard]] Bytes firework_launch(std::int32_t x8, std::int32_t y8, std::int32_t z8, std::int64_t seed) const;
    Bytes item_metadata(std::int32_t id, const WireStack& stack, bool no_gravity = false) const;
    Bytes tnt_metadata(std::int32_t id, std::int32_t fuse) const;
    // An experience orb appearing: on 1.21.4 its own packet, on 1.21.5 and
    // later an entity of `type` whose value follows in orb_metadata.
    Bytes experience_orb(std::int32_t id, Uuid uuid, std::int32_t type, Vec3 pos, std::int32_t value) const;
    Bytes orb_metadata(std::int32_t id, std::int32_t value) const;
    [[nodiscard]] bool orbs_are_entities() const noexcept;
    // A player's experience: the progress toward the next level, the level and the total.
    Bytes set_experience(float progress, std::int32_t level, std::int32_t total) const;
    [[nodiscard]] Bytes wind_burst(Vec3 center, std::optional<Vec3> impulse, bool breeze, bool enchanted = false) const;
    [[nodiscard]] Bytes breeze_sound(const contracts::TraceRecord&, std::int32_t number, std::int64_t seed) const;
    [[nodiscard]] Bytes wind_click(const contracts::TraceRecord&, std::int64_t seed) const;
    Bytes explosion(Vec3 center, std::optional<Vec3> impulse = {}, bool large = true) const;
    // A sound the rules played, at a block's center (category block, volume
    // 1, as both official servers send a beacon's, flint and steel's and a
    // pumpkin's carving; the seed varies on them), at `pitch`.
    Bytes sound(contracts::SoundEvent sound, contracts::BlockPos at, float pitch, std::int64_t seed) const;
    // A player's own sounds, at the player's position: hurt, death, and the
    // falls beyond and within 4 blocks of damage (category player); eating,
    // drinking and drinking honey, a burp, an ominous bottle's disposal, a
    // chorus fruit's teleport and the omens' coming, in the category given
    // (client/eat); a piece of armor put on (client/armor); thorns' hit
    // (client/ench_thorns).
    enum class PlayerSound : std::uint8_t {
        hurt, death, big_fall, small_fall, eat, drink, honey_drink, burp, ominous_bottle, chorus_teleport, bad_omen, trial_omen, raid_omen,
        equip_generic, equip_leather, equip_chain, equip_iron, equip_gold, equip_diamond, equip_netherite, equip_turtle, equip_elytra,
        hurt_on_fire, generic_burn, extinguish_fire, hurt_drown, hurt_freeze, hurt_sweet_berry_bush,
        mace_air, mace_ground, mace_heavy,
        attack_crit, attack_knockback, attack_nodamage, attack_strong, attack_sweep, attack_weak, shield_block, shield_break, levelup,
        thorns_hit, item_pickup, pearl_teleport, spyglass_start, spyglass_stop, enderman_teleport
    };
    enum class SoundCategory : std::int32_t { record = 2, block = 4, hostile = 5, neutral = 6, player = 7, ambient = 8 };
    Bytes player_sound(PlayerSound sound, Vec3 at, float volume, float pitch, std::int64_t seed,
                       SoundCategory category = SoundCategory::player) const;
    // An item can select a registered event or an inline event with a fixed range.
    [[nodiscard]] Bytes consume_sound(std::span<const std::byte> holder, Vec3 at, float volume, float pitch,
                                      std::int64_t seed, SoundCategory category) const;
    // A registered event by its name without namespace.
    [[nodiscard]] Bytes named_sound(std::string_view name, Vec3 at, float volume, float pitch, std::int64_t seed, SoundCategory category) const;
    // The horn plays at the user's entity in the records category.
    [[nodiscard]] Bytes horn_sound(std::int32_t entity_id, const contracts::Instrument&, std::int64_t seed) const;
    // Right-click equipping uses the stack's registered or inline sound holder.
    [[nodiscard]] Bytes equipment_sound(const contracts::ItemStack&, Vec3 at, std::int64_t seed,
                                        SoundCategory category = SoundCategory::player) const;
    // Waxing and dousing are conveyed entirely by level events.
    [[nodiscard]] Bytes bundle_sound(contracts::BundleUse, contracts::Vec3, float pitch, std::int64_t seed) const;
    [[nodiscard]] Bytes cake_sound(contracts::CakeUse, contracts::BlockPos, std::int64_t seed) const;
    [[nodiscard]] Bytes tool_sound(contracts::ToolUse, contracts::BlockPos, std::int64_t seed) const;
    [[nodiscard]] Bytes bulb_sound(const contracts::TraceRecord&, std::int64_t seed) const;
    [[nodiscard]] Bytes bell_sound(const contracts::TraceRecord&, std::int64_t seed) const;
    [[nodiscard]] Bytes scaffold_sound(const contracts::TraceRecord&, std::int64_t seed) const;
    [[nodiscard]] Bytes campfire_sound(const contracts::TraceRecord&, std::int64_t seed) const;
    [[nodiscard]] Bytes sponge_sound(const contracts::TraceRecord&, std::int64_t seed) const;
    [[nodiscard]] Bytes pot_sound(const contracts::TraceRecord&, std::int64_t seed) const;
    [[nodiscard]] Bytes hook_sound(const contracts::TraceRecord&, std::int64_t seed) const;
    [[nodiscard]] Bytes workstation_sound(contracts::WorkstationEvent, contracts::BlockPos, std::int64_t seed) const;
    [[nodiscard]] Bytes place_shulker_sound(contracts::BlockPos, std::int64_t seed) const;
    [[nodiscard]] Bytes charge_anchor_sound(contracts::BlockPos, std::int64_t seed) const;
    [[nodiscard]] Bytes vessel_sound(contracts::VesselUse, contracts::BlockPos, std::int64_t seed) const;
    [[nodiscard]] Bytes container_sound(contracts::ContainerUse, Vec3 at, float pitch, std::int64_t seed) const;
    // The simulation already encoded the source in signed eighths of a block.
    enum class HostileVoice : std::uint8_t {
        endermite, zombie, drowned, submerged, skeleton, stray, bogged, zombified_piglin, creeper, spider, silverfish,
        iron_golem, husk, wither_skeleton, enderman, warden, blaze, ghast, witch, cat, breeze, villager, zombie_villager,
        horse, armor_stand, camel, allay, hoglin, piglin, piglin_brute, zoglin, strider,
        donkey, mule, skeleton_horse, zombie_horse, llama, trader_llama, happy_ghast, ghastling,
        pillager, vindicator, evoker, ravager, vex, illusioner,
        wither, snow_golem, shulker, guardian, elder_guardian, phantom,
        bat, parrot, wolf, ocelot, turtle,
        squid, glow_squid, dolphin, axolotl, frog,
        tadpole, bee, armadillo, goat, panda,
        fox, rabbit, polar_bear, mooshroom, sniffer,
        wandering_trader, giant, creaking
    };
    [[nodiscard]] Bytes spawn_egg_sound(std::optional<contracts::AnimalSpecies> animal, std::int32_t x8,
                                        std::int32_t y8, std::int32_t z8, float pitch, std::int64_t seed,
                                        HostileVoice voice = HostileVoice::endermite) const;
    [[nodiscard]] Bytes animal_hurt_sound(contracts::AnimalSpecies species, bool death, std::int32_t x8,
                                          std::int32_t y8, std::int32_t z8, float pitch, std::int64_t seed) const;
    [[nodiscard]] Bytes hostile_hurt_sound(HostileVoice, bool death, std::int32_t x8, std::int32_t y8,
                                           std::int32_t z8, float pitch, std::int64_t seed) const;
    [[nodiscard]] Bytes warden_sound(contracts::WardenSound, std::int32_t x8, std::int32_t y8,
                                     std::int32_t z8, float pitch, std::int64_t seed) const;
    enum class ResidentSound : std::uint8_t { drink, potion, eat };
    [[nodiscard]] Bytes villager_sound(contracts::Profession work, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                                        float pitch, std::int64_t seed, bool wandering = false) const;
    [[nodiscard]] Bytes resident_sound(ResidentSound, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                                       float pitch, std::int64_t seed) const;
    [[nodiscard]] Bytes nether_conversion_sound(contracts::GroundSpecies from, Vec3 at, float pitch,
                                                std::int64_t seed) const;
    [[nodiscard]] Bytes piglin_angry_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8, float pitch,
                                           std::int64_t seed) const;
    [[nodiscard]] Bytes endermite_hurt_sound(bool death, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                                             float pitch, std::int64_t seed) const;
    enum class SlimeSound : std::uint8_t { jump, land, attack, hurt, death };
    [[nodiscard]] Bytes slime_sound(SlimeSound, std::uint8_t size, bool magma, std::int32_t x8, std::int32_t y8,
                                    std::int32_t z8, float pitch, std::int64_t seed) const;
    enum class GolemSound : std::uint8_t { attack, crack, repair };
    [[nodiscard]] Bytes golem_sound(GolemSound, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                                    float pitch, std::int64_t seed) const;
    enum class CreeperSound : std::uint8_t { prime, flint, charge };
    [[nodiscard]] Bytes creeper_sound(CreeperSound cue, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                                      float pitch, std::int64_t seed) const;
    enum class FishSound : std::uint8_t { fill, empty, ambient, hurt, death, inflate, deflate, flop };
    [[nodiscard]] Bytes fish_sound(contracts::FishSpecies species, FishSound cue, std::int32_t x8, std::int32_t y8,
                                   std::int32_t z8, float pitch, std::int64_t seed) const;
    enum class CrossbowSound : std::uint8_t { hit, loaded, middle, start, quick1, quick2, quick3, shoot };
    [[nodiscard]] Bytes crossbow_sound(CrossbowSound cue, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                                       float pitch, std::int64_t seed) const;
    Bytes skeleton_shoot_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                               float pitch, std::int64_t seed) const;
    Bytes arrow_sound(bool impact, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                      float pitch, std::int64_t seed) const;
    Bytes snowball_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                         float pitch, std::int64_t seed) const;
    Bytes egg_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                    float pitch, std::int64_t seed) const;
    Bytes bottle_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                       float pitch, std::int64_t seed) const;
    Bytes splash_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                       float pitch, std::int64_t seed, bool lingering = false) const;
    Bytes pearl_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                      float pitch, std::int64_t seed) const;
    // One sound seed per shearing action, with the recipient's current sheep number.
    Bytes shear_sound(std::int32_t entity_id, bool dispenser, std::int64_t seed, bool bogged = false, bool golem = false) const;
    Bytes ghastling_sound(std::int32_t entity_id, std::int64_t seed) const;
    Bytes sheep_dye_sound(std::int32_t entity_id, std::int64_t seed) const;
    // An entity event (entity_event): 3 a living entity's death, 9 a player's
    // use of an item finished (to the player alone).
    Bytes entity_event(std::int32_t entity_id, std::int8_t event) const;
    // An entity's velocity (set_entity_motion).
    Bytes entity_motion(std::int32_t entity_id, Vec3 velocity) const;
    // A block entity's data for clients (block_entity_data): its type by the
    // protocol's id, and its tag.
    Bytes block_entity_data(WirePosition at, std::int32_t type, const protocol::nbt::Tag& tag) const;
    Bytes remove_entities(const std::vector<std::int32_t>& ids) const;
    Bytes entity_position(std::int32_t id, Vec3 pos, float yaw, float pitch, bool on_ground) const;
    Bytes entity_link(std::int32_t body, std::int32_t holder) const;
    Bytes passengers(std::int32_t vehicle, std::span<const std::int32_t>) const;
    Bytes move_vehicle(Vec3 pos, float yaw, float pitch) const;
    Bytes teleport_entity(std::int32_t entity, Vec3 pos, Vec3 motion, float yaw, float pitch, std::uint32_t relative, bool grounded) const;
    Bytes head_rotation(std::int32_t id, float head_yaw) const;
    Bytes container_content(std::int32_t window, std::int32_t state_id, const std::vector<WireStack>& slots, const WireStack& carried) const;
    Bytes container_slot(std::int32_t window, std::int32_t state_id, std::int16_t slot, const WireStack& stack) const;
    // One property of a window (a furnace's burn and cooking times).
    Bytes container_data(std::int32_t window, std::int16_t property, std::int16_t value) const;
    Bytes cursor_item(const WireStack& stack) const;
    // A slot of the player's inventory by its inventory index (hotbar 0-8,
    // main 9-35, armor 36-39 from the feet, off hand 40), outside any window.
    Bytes player_inventory(std::int32_t index, const WireStack& stack) const;
    // The recipe data clients need: item property sets (furnace inputs,
    // smithing slots) and the stonecutter's recipes in their button order.
    struct PropertySet {
        std::string id;
        std::vector<std::int32_t> items;
    };
    struct StonecutterEntry {
        std::vector<std::int32_t> input;
        WireStack result;
    };
    Bytes update_recipes(const std::vector<PropertySet>& property_sets, const std::vector<StonecutterEntry>& stonecutter) const;
    // The recipe book (client/recipes, both protocols): the four books'
    // settings; recipes added, or all a player knows replacing the book, by
    // display id with their flags (1 a notification, 2 highlighted); and
    // recipes removed. `item` gives an item's wire id.
    struct BookEntry {
        std::int32_t display{};
        const BookRecipe* recipe{};
        std::uint8_t flags{};
    };
    Bytes update_advancements(const RecipeBook&, const PlayerBook&, const AdvancementDelta&,
                              const std::function<std::int32_t(std::uint16_t)>& item) const;
    Bytes select_advancements_tab(std::optional<std::string_view> id) const;
    Bytes recipe_book_settings(const std::array<bool, 8>& settings) const;
    Bytes recipe_book_add(std::span<const BookEntry> entries, bool replace, const std::function<std::int32_t(std::uint16_t)>& item) const;
    Bytes recipe_book_remove(std::span<const std::int32_t> ids) const;
    // A written book opened for reading (hand 0 the main hand, 1 the off hand).
    Bytes open_book(std::int32_t hand) const;
    Bytes open_sign_editor(WirePosition pos, bool front) const;
    Bytes sign_action(const contracts::TraceRecord&, std::int64_t seed) const;
    Bytes sculk_souls(contracts::BlockPos) const;
    [[nodiscard]] Bytes conduit_sound(const contracts::TraceRecord&, std::int64_t seed) const;
    [[nodiscard]] Bytes trial_sound(const contracts::TraceRecord&, std::int64_t seed) const;
    Bytes catalyst_effect(const contracts::TraceRecord&, std::int64_t seed) const;
    Bytes sensor_sound(const contracts::TraceRecord&, std::int64_t seed) const;
    Bytes vibration(const contracts::TraceRecord& source, const contracts::TraceRecord& travel) const;
    // A status effect of the player's own entity added or changed (flags: 1
    // ambient, 2 particles, 4 icon, 8 a new effect blending in), or removed.
    Bytes update_mob_effect(std::int32_t entity, std::int32_t effect, std::int32_t amplifier, std::int32_t duration,
                            std::uint8_t flags) const;
    Bytes remove_mob_effect(std::int32_t entity, std::int32_t effect) const;
    // A player's entity data, each entry when given, in index order: its
    // shared flags (index 0), its air supply (1), its pose (6), its frozen
    // ticks (7), its living flags (8), its health (9), its effect particles
    // (10), whether they are ambient (11), the embedded arrow count (12),
    // its absorption (15), the skin
    // parts it shows (17) and its main hand (18).
    // Snapshot for an equipped actor. A missing previous snapshot selects
    // client defaults, including resting limb rotations and duplication.
    struct EquippedData {
        contracts::GroundSpecies species{};
        contracts::StandPose pose{contracts::resting_pose};
        std::int64_t last_pose{};
        std::uint16_t variant{};
        std::uint8_t flags{};
        bool young{}, dancing{}, can_duplicate{true}, immune{}, charging{}, dashing{}, invisible{};
        std::uint16_t boost{};
        bool shivering{}, saddled{}, chested{}, quad_leash{}, standing_player{}, celebrating{};
        std::uint8_t casting{};
        bool pumpkin{true}, swimming{}, armor_present{}, covered{};
        std::uint8_t face{}, peek{}, color{16};
        std::int32_t invulnerable_ticks{}, phantom_size{}, beam_target{}, tongue_target{};
        std::optional<contracts::BlockPos> heart{};
        bool frozen{}, awake{}, crumbling{};
        contracts::wildlife::Data wildlife{};
        std::array<std::int32_t,3> heads{};
        std::uint8_t strength{};
        bool operator==(const EquippedData&) const = default;
    };
    struct PlayerData {
        std::optional<std::uint8_t> flags;
        std::optional<std::int32_t> pose; // index 6: 0 standing, 2 sleeping, 3 crawling, 5 crouching
        std::optional<float> health;
        std::optional<std::vector<gameplay::effects::Particle>> particles;
        std::optional<bool> ambient;
        std::optional<float> absorption;
        std::optional<std::uint8_t> skin_parts;
        std::optional<std::uint8_t> main_hand;
        std::optional<std::uint8_t> living; // index 8: 1 using an item, 2 in the off hand
        std::optional<std::int32_t> air;    // index 1
        std::optional<std::int32_t> frozen; // index 7
        // Absent leaves the field untouched. Present with no position clears it.
        std::optional<std::optional<WirePosition>> sleeping_at{};
        std::optional<std::int32_t> arrows{}; // index 12, including an explicit zero to clear it
        std::optional<bool> no_gravity{}; // index 5
        std::optional<std::uint8_t> mob_flags{}; // index 15 on a mob instead of player absorption
        std::optional<bool> zombie_baby{}, converting{}; // zombie indices 16 and 18
        // At index 16 skeletons report conversion and bogged report shearing.
        std::optional<bool> skeleton_converting{}, bogged_sheared{};
        std::optional<bool> silent{}; // shared flag at index 4
        std::optional<bool> from_bucket{}; // fish index 16
        // Fish index 17 holds salmon size, tropical pattern and colors, or pufferfish inflation.
        std::optional<std::int32_t> fish_variant{};
        std::optional<std::int8_t> swell_direction{}; // creeper index 16
        std::optional<bool> powered{}, ignited{}; // creeper indices 17 and 18
        std::optional<bool> climbing{}; // spider flags at index 16
        std::optional<bool> player_created{}; // iron golem flags at index 16
        std::optional<std::uint8_t> slime_size{}; // slime and magma cube VarInt at index 16
        std::optional<std::int32_t> carried_block{}; // enderman, zero explicitly clears the block
        std::optional<bool> aggressive{}, stared{}; // enderman indices 17 and 18
        std::optional<std::uint8_t> warden_anger{}; // index 16, VarInt
        std::optional<bool> blaze_charge{}, ghast_charge{}; // index 16, byte or boolean
        std::optional<bool> witch_drinking{}, kitten{};
        std::optional<std::uint8_t> pet_flags{}, cat_variant{}, collar{};
        std::optional<std::optional<Uuid>> pet_owner{};
        // A living merchant and an infected one carry the same registry
        // triple at different metadata indices. Merchant XP is menu data.
        std::optional<contracts::VillagerData> citizen{}, infected{};
        std::optional<std::uint8_t> refusal{};
        std::optional<bool> child{}, curing{};
        // A missing optional leaves the side alone. A null value clears it.
        using Shoulder = std::optional<std::shared_ptr<const Bytes>>;
        Shoulder left_shoulder{}, right_shoulder{};
        std::optional<std::int32_t> score{}; // of a player, index 16
    };
    // Append the complete tracked effect list at index 10. An empty list clears it.
    void write_particles(protocol::Writer& out, std::span<const gameplay::effects::Particle> particles) const;
    // An absent pointer leaves index 2 alone. An empty patch clears the name.
    // Index 3 can change independently, even on an unnamed mob.
    void write_name(protocol::Writer&, const contracts::ComponentPatch* name, std::optional<bool> visible) const;
    Bytes player_data(std::int32_t id, const PlayerData& d, const contracts::ComponentPatch* name = nullptr,
                      std::optional<bool> visible = {}, const EquippedData* actor = nullptr,
                      const EquippedData* previous = nullptr) const;
    // The entries status effects decide.
    Bytes effect_metadata(std::int32_t id, std::optional<std::uint8_t> flags,
                          const std::optional<std::vector<gameplay::effects::Particle>>& particles, std::optional<bool> ambient,
                          std::optional<float> absorption = std::nullopt) const {
        return player_data(id, {flags, std::nullopt, std::nullopt, particles, ambient, absorption, std::nullopt, std::nullopt, std::nullopt,
                                std::nullopt, std::nullopt});
    }
    // A player's attributes (client/attributes), in the order given: each
    // with a player's base and its modifiers; those the official servers
    // keep to themselves are left out.
    Bytes update_attributes(std::int32_t entity, std::span<const gameplay::attributes::Instance> attributes) const;
    // The ghost of a recipe that could not be placed, shown in a window's grid.
    Bytes place_ghost_recipe(std::int32_t window, const BookRecipe& recipe, const std::function<std::int32_t(std::uint16_t)>& item) const;
    // What item components may refer to on this protocol.
    [[nodiscard]] const protocol::ComponentContext& component_context() const noexcept { return components_ctx_; }
    [[nodiscard]] const protocol::ComponentCodec& components() const noexcept { return *components_; }
    Bytes horse_screen(std::int32_t window, std::int32_t entity, unsigned columns = 0) const;
    Bytes open_screen(std::int32_t window, std::int32_t menu_type, const protocol::nbt::Tag& title) const;
    Bytes merchant_offers(std::int32_t window, const contracts::VillageProfile&, int standing,
                          const std::function<WireStack(const contracts::ItemStack&)>& convert, unsigned hero = 0, bool regular = true) const;
    Bytes close_screen(std::int32_t window) const;
    Bytes play_disconnect(std::string_view reason) const;
    Bytes empty_commands() const;

    // Completion requests are read-only and do not enter the gameplay queue.
    struct Completion {
        std::int32_t transaction{};
        std::string text;
    };
    [[nodiscard]] bool is_completion(std::int32_t id) const noexcept;
    [[nodiscard]] protocol::Decoded<Completion> read_completion(protocol::Reader& fields) const;
    // Replacement ranges count UTF-16 units in the original query. Omit
    // tooltips or borrow one component pointer per match. Null means none.
    [[nodiscard]] Bytes suggestions(std::int32_t transaction, std::int32_t start, std::int32_t length,
                                    std::span<const std::string_view> matches,
                                    std::span<const protocol::nbt::Tag* const> tooltips = {}) const;

    // Parses a serverbound play packet; nullopt for packets the server ignores.
    // `work` limits the cost of the item components in a packet, see
    // ComponentCodec::read. Stacks beyond it are refused like invalid ones.
    std::expected<std::optional<Intent>, protocol::CodecError> parse_play(std::int32_t id, protocol::Reader& r,
                                                                          std::size_t* work = nullptr) const;

    // Without a tolerance every such part is an error.
    void tolerate(Tolerance tolerance) { tolerance_ = std::move(tolerance); }
    [[nodiscard]] const Tolerance& tolerance() const { return tolerance_; }

private:
    struct Ids;
    Bytes packet(std::int32_t id, const protocol::Writer& fields) const;

    void slot(protocol::Writer& w, const WireStack& s) const;

    std::int32_t protocol_;
    const protocol::PacketIds& ids_;
    std::shared_ptr<const Ids> id_;
    const protocol::ComponentCodec* components_;
    protocol::ComponentContext components_ctx_;
    protocol::ComponentContext admission_ctx_; // for components from a client
    Tolerance tolerance_{};
};

// Escapes text for a JSON string literal.
std::string json_escape(std::string_view text);

} // namespace circuit::server
