// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "bossbar.hpp"
#include "storage_command.hpp"
#include "entities.hpp"
#include "limits.hpp"
#include "../server/score_command.hpp"
#include "../server/score_projection.hpp"
#include <circuit/gameplay/attributes.hpp>
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/rng.hpp>
#include <array>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <tuple>
#include <variant>

namespace circuit::server { struct ServerData; struct CommandSource; }

namespace circuit::view {

struct AvatarView;
struct CommandHelp;
namespace ignition { struct Groups; }
enum class HudCommands { disabled, basic, with_completions, with_queries };
[[nodiscard]] net::Bytes local_command_tree(const contracts::VersionBundle& bundle,
                                            std::optional<std::uint8_t> difficulty = {}, bool include_seed = false,
                                            bool include_targets = false, bool include_scores = false,
                                            HudCommands hud = HudCommands::disabled, bool include_experience_and_kill = false);

// Play sessions owned by the simulation thread. The caller owns
// the command queue, chooses when to advance, and flushes the outbox.
class Sessions {
public:
    using Clock = std::chrono::steady_clock;
    struct Config {
        std::int32_t max_players;
        std::uint8_t view_distance, simulation_distance;
        std::uint32_t tracking_distance;
        // Reserve ticket pairs from this ID upwards for the lifetime of this world.
        std::uint32_t first_ticket;
        std::function<contracts::Vec3(const net::Identity&)> spawn;
        std::uint8_t initial_game_mode{}; // 0 survival, 1 creative, v15 also 2 adventure and 3 spectator
        std::size_t soft_limit{std::numeric_limits<std::size_t>::max()};
        std::chrono::milliseconds keep_alive_interval{10000};
        std::chrono::milliseconds keep_alive_timeout{30000};
        std::shared_ptr<const server::ServerData> data{};
        std::function<bool(protocol::Uuid)> entity_occupied{};
        bool allow_local_commands{};
        // Enable world spawn selection for a spawn callback that supplies
        // the shared world center instead of a per-player position.
        bool use_spawn_radius{};
        // Optional declaration framed once by this server's outbox. Embedders
        // can enable execution without advertising command completions.
        net::Frame local_command_tree{};
        // The server applies this setting again on startup, before player input.
        std::optional<std::uint8_t> difficulty{};
        bool hide_online_players{};
        // Set explicitly when playing a first-generation recording.
        ChunkProjection chunk_projection{ChunkProjection::current};
        // Wire-input playback can supply a fixed seed. Player histories
        // carry each wear stream. Earlier histories retain the decision.
        std::optional<std::uint64_t> tool_seed{};
        // Fixed overworld biome, resolved against this world's registry at startup.
        std::string flat_biome{default_flat_biome};
        // Set from the persisted generator. The same biome can have a floor.
        bool void_preset{};
        gameplay::BiomeField::Handle biomes{};
        bool stored_biomes{};
        // Opaque value shared by login and every respawn in the same world.
        std::int64_t hashed_seed{};
        // Exempt connections from the floating check without granting flight.
        bool allow_flight{};
        // Set only for the local operator interface. Never sent on login.
        std::optional<std::int64_t> local_seed{};
        // Supply even an empty description for current server sessions.
        // Embedded hosts and original wire recordings can omit it.
        std::optional<std::string> motd{};
        float spawn_angle{};
        // Only a host with a trusted, attached console supplies a reply sink.
        std::function<void(std::string_view)> console_reply{};
        std::shared_ptr<const CommandHelp> command_help{};
        bool force_game_mode{};
    };

    struct Ticking {
        float rate{20};
        bool frozen{};
        std::uint32_t steps{};
    };
    enum class TickNotice { none, state, steps };
    // The owner updates this after a command or a counted step.
    void ticking(Ticking state, TickNotice notice, net::Outbox& out);

    struct Player {
        net::ConnId id;
        server::PlayerListEntry profile;
        bool verified;
        std::string locale;
        std::uint8_t view_distance; // effective camera distance, independent of loading tickets
        std::uint8_t skin_parts, main_hand;
        bool allow_server_listings{};
        contracts::Vec3 position;
        std::uint32_t ticket;
        bool awaiting_position{true};
        bool presence_dirty{true};
        std::uint8_t held{};
        bool sneaking{};
        float yaw{}, pitch{};
        std::int32_t number{1};
        std::uint8_t chat_visibility{};
        std::uint32_t chat_index{}; // per connection, only on protocol 772
        // Position, tracking and the current view ticket share one dimension.
        contracts::DimensionId dimension{contracts::DimensionId::overworld};
        [[nodiscard]] contracts::PlayerKey key() const { return {profile.uuid.high, profile.uuid.low}; }
    };

    Sessions(const contracts::VersionBundle& bundle, Config config, contracts::CommandQueue& commands);

    // Take exactly one global prefix, including during a freeze. Dispatch
    // decoded gameplay intents synchronously at their place in that prefix.
    // Persistent player sessions require process() and its engine snapshot.
    // References passed to the callback are valid only during the call.
    // An exception (including command exhaustion) is fatal to the loop:
    // the prefix is detached and earlier events may already be applied.
    using Dispatch = std::function<void(std::uint64_t arrival, const Player&, const server::Intent&)>;
    std::uint64_t take(net::Inbox& inbox, net::Outbox& out, const Dispatch& dispatch, Clock::time_point now = Clock::now());
    // Run the built-in intent handlers in admission order. Delegate other
    // gameplay to the caller, including movement under the legacy rules.
    std::uint64_t process(net::Inbox& inbox, net::Outbox& out, const runtime::Engine& engine,
                          const Dispatch& fallback = {}, Clock::time_point now = Clock::now());
    [[nodiscard]] std::size_t size() const { return players_.size(); }
    [[nodiscard]] std::uint64_t next_ticket() const { return next_ticket_; }
    [[nodiscard]] bool save_forced_chunks() const { return save_forced_chunks_.front(); }
    [[nodiscard]] auto forced_chunk_saves() const { return save_forced_chunks_; }
    [[nodiscard]] const Player* find(net::ConnId id) const;

    // Call after publish(), even during a freeze. A null result keeps
    // the previous immutable snapshot. The caller owns a status-only RNG.
    [[nodiscard]] std::shared_ptr<const net::PlayerListing> refresh_listing(
        std::mt19937& random, Clock::time_point now = Clock::now());

    // Only pass positions accepted by the movement rules. Raw client
    // movement never moves a player's tickets or camera by itself.
    bool position(net::ConnId id, contracts::Vec3 accepted);
    void prepare_tick(); // immediately before draining commands for a real advance
    // Include touch pickups against the last published snapshot.
    void prepare_tick(const runtime::Engine& engine);
    // Restore the pending block-event parameters alongside a restored engine.
    void restore(const gameplay::WorldDump& state);
    // No player source or network permission is inherited by this entry.
    void console_score(std::string_view command, net::Outbox& out);
    // The owner has committed the complete admitted group for the next
    // tick. Publish once with the last closed snapshot before another
    // group or advance. Keep all command verdicts for ordered().
    void commit_prefix(std::span<const contracts::Command> admitted, const runtime::CommandPrefix& receipt);
    // A normal 20 TPS owner may commit one complete, local teleport
    // group after prepare_tick. After persisting and applying it, pass
    // the exact admitted group and engine receipt and flush only its
    // corrections. Advance and publish the tick before taking more input.
    [[nodiscard]] bool can_commit_teleports() const;
    void commit_teleports(std::span<const contracts::Command> admitted,
                          const runtime::CommandPrefix& receipt, net::Outbox& out);
    // The observer sees every G12 record at its exact position. It can
    // drive additional player systems without requiring a diagnostic trace.
    using Observe = std::function<void(const contracts::TraceRecord&)>;
    void publish(const runtime::Engine& engine, net::Outbox& out, const Observe& observe = {});
    // The rules decide whether the attempted pickup succeeds.
    bool pickup(net::ConnId id, const gameplay::Entity& entity);

private:
    friend struct SessionViewProbe;
    std::uint64_t consume(net::Inbox&, net::Outbox&, const Dispatch&, Clock::time_point, const runtime::Engine*);
    void join(net::ConnId id, net::JoinRequest request, net::Outbox& out, const runtime::Engine* engine);
    [[nodiscard]] bool avatars() const { return contracts::has_player_rules(bundle_.rules->id); }
    [[nodiscard]] bool projects(contracts::DimensionId dimension) const {
        return dimension == contracts::DimensionId::overworld ||
               (bundle_.rules->id == contracts::portal_rules && config_.chunk_projection == ChunkProjection::current);
    }
    [[nodiscard]] bool offline_roster(const Player& player) const {
        return avatars() && config_.chunk_projection == ChunkProjection::current &&
               !player.verified && player.profile.properties.empty();
    }
    void update_avatars(const runtime::Engine& engine, net::Outbox& out);
    void teleport_level(Player&, contracts::DimensionId, contracts::Vec3,
                        std::optional<std::pair<float, float>>, const runtime::Engine&);
    bool transfer_player(Player&, const gameplay::PlayerAvatar&, const runtime::Engine&, net::Outbox&, bool respawn);
    struct MotionReport {
        std::uint64_t admission;
        net::ConnId id;
        contracts::Vec3 destination;
        std::int32_t pose;
        bool flight; // counts toward the hovering check
    };
    // A client's own position report. Only the first refused report of a
    // turn is answered, the ones after it wait for the confirmation.
    void report_move(Player& player, const server::intent::Move& move, const runtime::Engine&);
    void request_move(Player& player, const server::intent::Move& move, bool reported = false);
    void request_animal(Player&, const server::intent::Interact&, const runtime::Engine&);
    void flight_report(const runtime::Engine&, const MotionReport&);
    bool grounded_departure(const runtime::Engine&, const AvatarView&) const;
    static bool flight_expired(AvatarView&, const gameplay::PlayerAvatar&);
    bool relocate_camera(Player& player, contracts::Vec3 accepted);
    // A cross-world notification follows an accepted engine transition.
    // The caller owns the ticket change and the client's respawn packet.
    bool relocate_camera(Player& player, contracts::Vec3 accepted, contracts::DimensionId destination);
    void leave(net::ConnId id, net::Outbox& out);
    void spawnpoint_command(Player&, std::string_view, std::span<const std::string_view>, contracts::DimensionId,
                            contracts::Vec3 origin, float yaw, float pitch, net::Outbox&);
    void effect_command(Player&, std::string_view text, std::span<const std::string_view>,
                        float yaw, float pitch, net::Outbox&);
    void message_command(Player&, std::string_view text, net::Outbox&);
    bool chat(Player&, const server::Intent&, net::Outbox&);
    static protocol::nbt::Tag display_name(const Player&, bool modern);
    [[nodiscard]] net::Bytes difficulty_packet() const;
    void difficulty_command(const Player&, std::string_view input, net::Outbox&);
    void send_settings(const Player& player, bool live, net::Outbox& out) const;
    void send_ticking(net::ConnId id, net::Outbox& out) const;
    void directory_command(const Player&, std::string_view text, net::Outbox&) const;
    void local_command(Player& p, std::string_view text, net::Outbox& out, const runtime::Engine& engine);
    struct BarCompletion {
        std::int32_t transaction, start;
        std::string prefix;
        enum class Domain { ids, get_fields, set_fields, recipients } domain{Domain::ids};
    };
    struct StorageReply {
        net::Bytes message;
        net::Bytes context{};
        [[nodiscard]] std::size_t size() const { return message.size() + context.size(); }
    };
    using HudQuery = std::variant<server::ScoreQuery, BarCompletion, BossRead, StorageReply>;
    void data_storage(Player&, std::string_view, std::span<const std::string_view>,
                      const server::CommandSource&, net::Outbox&);
    void storage_commit(const runtime::StorageUpdate&);
    void read_hud(std::optional<net::ConnId>, HudQuery, net::Outbox&);
    void reply_hud(std::optional<net::ConnId>, const HudQuery&, net::Outbox&);
    void complete_command(net::ConnId, const server::Wire::Completion&, net::Outbox&);
    void bar_matches(net::ConnId, const BarCompletion&, net::Outbox&) const;
    void score_command(std::optional<net::ConnId>, std::string_view, net::Outbox&);
    [[nodiscard]] protocol::Uuid bar_display(const std::string& key);
    void bar_join(const Player&, net::Outbox&);
    void bar_command(const Player&, std::string_view, net::Outbox&);
    void bar_read(net::ConnId, const BossRead&, net::Outbox&) const;
    void bar_commit(const runtime::BossUpdate&, net::Outbox&);
    void publish_hud(const runtime::Engine&, net::Outbox&, bool advanced);
    void score_reply(std::optional<net::ConnId>, net::Outbox&, std::string text, bool error = false) const;
    void score_read(std::optional<net::ConnId>, net::Outbox&, const server::ScoreQuery&) const;
    bool extra_command(Player&, std::string_view, const std::vector<std::string_view>&, net::Outbox&, const runtime::Engine&);
    [[nodiscard]] bool experience_settled() const;
    void component_command(Player&, std::string_view, net::Outbox&);
    [[nodiscard]] const gameplay::Scoreboard* selector_scores(std::string_view text) const;
    [[nodiscard]] std::vector<server::CommandPlayer> command_roster(std::string_view expression = {}) const;
    [[nodiscard]] Player* command_target(Player& sender, std::string_view name);
    bool request_respawn(Player&, const runtime::Engine&);
    bool avatar_action(Player&, const server::Intent&, net::Outbox&, const runtime::Engine&);
    void spyglass_sound(const Player&, bool opening, net::Outbox&);
    void start_instrument(const Player&, std::uint8_t slot, const contracts::ItemStack&, net::Outbox&);
    void stop_instrument(const Player&, bool complete, net::Outbox&);
    void frozen_instrument(const Player&, AvatarView&, net::Outbox&);
    void avatar_prepare(Player&, const runtime::Engine&);
    void avatar_publish(Player&, const gameplay::PlayerInventory&, const runtime::Engine&, net::Outbox&);
    void avatar_finish(Player&, net::Outbox&);
    void avatar_observe(Player& subject, net::ConnId viewer, std::int32_t number, net::Outbox&);
    void avatar_strike(std::span<const contracts::TraceRecord>&, net::Outbox&);
    void melee_contact(std::span<const contracts::TraceRecord>, const EntityView::Shooter&, net::Outbox&,
                       std::size_t& staged);
    void melee_finish(std::span<const contracts::TraceRecord>, bool broken, net::Outbox&);
    void spawn_egg_call_sound(std::optional<contracts::AnimalSpecies>, contracts::Vec3, contracts::DimensionId, net::Outbox&);
    void animal_pain(contracts::AnimalSpecies, bool death, bool young, contracts::Vec3,
                     contracts::DimensionId, net::Outbox&);
    void avatar_events(const runtime::Engine&, net::Outbox&);
    void avatar_damage(Player&, contracts::Vec3, std::uint64_t, contracts::BlockPos, net::Outbox&, bool cauldron = false);
    void direct_hit(const runtime::Engine&, std::span<const contracts::TraceRecord>,
                    const EntityView::Shooter&, net::Outbox&);
    void animal_arrow_feedback(std::span<const contracts::TraceRecord>, const EntityView::Shooter&, net::Outbox&,
                               std::size_t& staged);
    void embedded(Player&, net::Outbox&);
    void combat_damage(const Player&, net::Outbox&, bool living_source);
    void avatar_death(const Player&, gameplay::Harm, bool, const Player*, net::Outbox&,
                      std::optional<protocol::Uuid> source = {}, bool splash = false);
    void avatar_hide(Player&, bool expired, net::Outbox&);
    void avatar_velocity(Player&, net::Outbox&);
    void send_position(Player& p, net::Outbox& out);
    [[nodiscard]] bool teleport_ready(const Player&) const;
    [[nodiscard]] bool teleport_group(std::span<const contracts::Command> admitted) const;
    void default_mode_command(const Player&, std::string_view input, net::Outbox&);
    void mode_command(Player& sender, std::string_view token, std::uint8_t mode, net::Outbox&);
    void mode_frames(const Player&, std::uint8_t mode, std::uint8_t flags, net::Outbox&);
    std::uint8_t publish_mode(Player&, std::uint8_t mode, net::Outbox&, bool deferred = false);
    void packet(net::InboundEvent&, net::Outbox&, const Dispatch&, const runtime::Engine*);
    void play_packet(net::InboundEvent&, net::Outbox&, const Dispatch&, const runtime::Engine*);
    void tickets(const Player& player, contracts::ChunkPos center, bool moving);

    struct Window {
        std::int32_t id{}, state{};
        contracts::DimensionId dimension;
        contracts::BlockPos pos;
        std::int32_t menu{};
        std::vector<contracts::BlockPos> parts;
        std::uint8_t leading{};
        std::vector<std::optional<server::WireStack>> remote{};
        std::optional<server::WireStack> carried{};
        std::array<std::optional<std::int32_t>, 10> data{};
        bool resync{};
        [[nodiscard]] int size() const { return leading + (menu == 17 ? 0 : 36) + (menu == 7 ? 1 : 0); }
    };
    // Live 772 clients track player UUIDs independently of the entity stream.
    struct Locator {
        struct State {
            contracts::BlockPos position;
            std::uint8_t distance;
            bool spectator, absent, hidden;
            double x, z;
            bool operator==(const State&) const = default;
        };
        contracts::BlockPos position{};
        bool spectator{}, absent{}, concealed{}, relocated{};
        std::optional<State> previous;
        bool distant{};
        contracts::Vec3 feet{};
        using Marker = std::variant<contracts::BlockPos, contracts::ChunkPos, float>;
        std::map<net::ConnId, Marker> visible;
        void sample(const gameplay::PlayerInventory&, bool teleport);
        [[nodiscard]] State state(const Player&) const;
        [[nodiscard]] bool camera_changed(const State&) const;
    };
    struct Client {
        Clock::time_point sent;
        bool portal_effect{}, transfer_slot{};
        struct Transfer {
            contracts::DimensionId destination;
            std::optional<std::pair<float, float>> turn;
        };
        std::optional<Transfer> transfer{};
        bool live_settings{};
        std::optional<Locator> locator{};
        std::shared_ptr<AvatarView> avatar{};
        std::optional<contracts::ChunkPos> world_spawn_column{};
        std::optional<std::int64_t> challenge{};
        std::int32_t teleport{1};
        bool sprinting{}, moving{}, correction{}, awaiting_resume{}, turn_after_load{}, committed_position{};
        std::optional<contracts::PlayerMove> motion{};
        // Where the last request of `motion` sets off, and the reports held
        // back because the blocks of the last tick seem to refuse it. The
        // inbox bounds them. The receipt of that request releases or drops
        // them at the end of the turn.
        struct Departure {
            contracts::Vec3 position;
            bool on_ground{};
        };
        std::optional<Departure> departure{};
        std::vector<server::intent::Move> withheld{};
        // A key change is immediate for movement. The eye height on an
        // entity use is sampled before this entire inbound prefix.
        std::optional<bool> sneak_before_key{}, reported_sneak{};
        std::optional<std::tuple<float, std::int32_t, float>> health{};
        std::vector<std::int32_t> acknowledgements{};
        struct Hit {
            contracts::Tick tick;
            std::uint8_t slot;
            std::uint16_t item;
            contracts::BlockHit block;
        };
        std::optional<Hit> hit{};
        std::int32_t state{};
        std::map<int, std::optional<server::WireStack>> predictions{};
        std::set<int> dirty{};
        // Menu-zero slots whose components did not fit into a turn. The
        // client shows the bare item until a later turn sends them.
        std::set<int> postponed{};
        struct Turn { std::size_t work{}, shown{}; } turn{};
        std::map<int, contracts::ItemStack> hidden_slots{};
        std::size_t grid_resends{};
        std::int32_t next_window{1};
        std::optional<Window> window{};
        struct AnimalCamera {
            EntityView::Target target;
            protocol::Uuid uuid;
            std::int32_t number;
            bool operator==(const AnimalCamera&) const = default;
        };
        struct Camera {
            std::variant<net::ConnId, AnimalCamera> subject;
            bool command{};
        };
        std::optional<Camera> camera{};
        struct PendingCamera {
            net::ConnId sender, subject;
            contracts::DimensionId dimension;
        };
        std::optional<PendingCamera> pending_camera{};
        std::optional<std::int32_t> published_level{};
        bool resync{}, experience{}, initialized{};
        bool first_vitals{}, health_after_slots{}, collected_orb{};
        std::size_t advancements{};
        std::array<contracts::ItemStack, contracts::player_slots - 5> book_items{};
        std::vector<std::size_t> used{};
        std::vector<std::uint64_t> returned{};
        struct SentMap {
            std::vector<gameplay::MapMarker> markers;
            std::vector<std::uint8_t> colors;
        };
        std::map<int, SentMap> maps{};
        std::optional<contracts::Tick> levelup{};
        std::map<net::ConnId, std::int32_t> others{};
        struct Dig {
            contracts::DimensionId dimension;
            contracts::BlockPos at;
            contracts::Tick start;
            bool delayed{};
        };
        std::optional<Dig> digging{};
        std::array<contracts::ItemStack, contracts::player_slots> items{};
        contracts::ItemStack cursor{};
        bool dragging{}, refresh_hands{};
        // An admitted prefix can move a tool before its use. Keep the
        // published inventory intact for corrections and never grant an
        // unknown stack the attributes of its predecessor.
        struct Hands {
            std::uint64_t through{};
            std::array<std::optional<contracts::ItemStack>, contracts::player_slots> slots{};
            std::optional<contracts::ItemStack> cursor{};
            std::optional<bool> dragging{};
            void click(const server::intent::ContainerClick&, bool creative);
            void returned(bool recipe);
        };
        std::unique_ptr<Hands> pending_hands{};
        // Bounds follow the stack across swaps. Component-bearing tools
        // also link to the pending actions that can change the estimate.
        struct Wear {
            struct Slot {
                std::uint64_t last{};
                std::uint16_t attempts{};
            };
            std::uint64_t through{};
            std::array<Slot, contracts::player_slots - contracts::hotbar_first> slots{};
            bool may_break{};
        } pending_wear{};
        const contracts::ItemStack& tool(std::uint8_t slot) const;
        Hands& hands(std::uint64_t admission);
    };
    struct Action {
        net::ConnId id;
        std::vector<contracts::BlockPos> correct{};
        std::optional<contracts::EntityId> collected{};
        std::int32_t count{};
        std::optional<server::intent::ContainerClick> click{};
        std::optional<std::pair<int, server::WireStack>> creative_slot{};
        std::optional<std::uint8_t> hand{};
        bool dropped{}, orb{}, experience_command{}, teleport{}, use_on{}, local_teleport{}, mobile_summon{};
        enum class Closing : std::uint8_t { none, track_returns, empty_cursor } closing{};
        std::uint64_t previous_wear{};
        bool using_other_hand{};
        std::uint8_t replace_slot{}; // Personal slot, or zero for other actions.
    };
    static std::pair<contracts::Vec3, contracts::Vec3> throw_from(const Player&);
    // Bounds on one connection's share of a turn, see limits.cpp.
    [[nodiscard]] std::size_t work_allowance(const Client&) const;
    void spend_work(Client&, std::size_t work, std::size_t bytes);
    // Room for component or text payloads in the next tick's log record.
    [[nodiscard]] bool reserve_payload(std::size_t bytes, std::size_t copies = 1);
    [[nodiscard]] bool may_show(Client&, std::size_t bytes);
    // Sends one slot or the carried stack (slot `player_slots` of window 0).
    // False when its components have to wait for a later turn.
    [[nodiscard]] bool send_slot(net::ConnId, Client&, std::int32_t window, std::int32_t state, int slot,
                                 server::WireStack, net::Outbox&);
    // Sends a full window, large components left out when they do not fit.
    // Returns their slots, the carried stack counted last. Menu zero also
    // keeps them in `postponed`.
    std::vector<std::size_t> send_contents(net::ConnId, Client&, std::int32_t window, std::int32_t state,
                                           std::vector<server::WireStack>, server::WireStack carried, net::Outbox&);
    void end_turn();
    void release(contracts::DimensionId, std::vector<contracts::CommandBody>);
    void settle_releases();
    void refuse(Player&, const server::Intent&, net::Outbox&);
    void open_window(const Player&, contracts::BlockPos, const runtime::Engine&, net::Outbox&);
    void close_window(const Player&, net::Outbox&, bool notify);
    bool spectator_action(Player&, const server::Intent&, const runtime::Engine&, net::Outbox&);
    void follow(const runtime::Engine&, net::Outbox&);
    bool menu_action(const Player&, const server::Intent&, bool pending, net::Outbox&);
    void sync_window(const Player&, Client&, const gameplay::PlayerInventory&, const runtime::Engine&, net::Outbox&);
    void pulse(net::Outbox& out);
    [[nodiscard]] bool locator_enabled() const;
    void begin_waypoints(const Player&, Client&, const gameplay::PlayerInventory*, net::Outbox&);
    bool waypoint(const Player& viewer, Locator& receiver, const Player& subject, net::Outbox&, bool before_motion = false);
    void retire_waypoints(const Player&, bool replace, net::Outbox&);
    void publish_waypoints(std::span<const net::ConnId> changed, bool enabled, net::Outbox&);
    void initial_inventory(const Player&, Client&, const gameplay::PlayerInventory&, net::Outbox&);
    void first_vitals(const Player&, Client&, const gameplay::PlayerInventory&, const runtime::Engine&, net::Outbox&);
    const net::Bytes& recipe_data();
    std::int32_t item_number(std::uint16_t) const;
    bool has_book() const;
    void book_start(const Player&, const gameplay::PlayerInventory&, net::Outbox&);
    void known(const Player&, const std::vector<std::size_t>&, bool add);
    void unlocks(const Player&, const server::Unlocks&, net::Outbox&);
    void learn_from_book(const Player&, const contracts::ItemStack&, net::Outbox&);
    [[nodiscard]] bool camera_alive(net::ConnId) const;
    void reset_camera(Player&, net::Outbox&);
    void arrive_camera(const Player&, const Player&, std::int32_t, net::Outbox&);
    void clear_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&, net::Outbox&);
    void refresh_result(net::ConnId, net::Outbox&);
    void replace_slot(const Player&, std::uint8_t slot, const contracts::ItemStack&);
    void give_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&, net::Outbox&);
    void item_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&, net::Outbox&);
    [[nodiscard]] std::optional<gameplay::PlayerInventory> command_inventory(const Player&, const runtime::Engine&) const;
    [[nodiscard]] std::optional<gameplay::attributes::Instance> player_attribute(
        const Player&, gameplay::attributes::Attribute, const runtime::Engine&) const;
    void attribute_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&,
                           net::Outbox&);
    void attribute_matches(Player&, const server::Wire::Completion&, const runtime::Engine&, net::Outbox&);
    void spectate_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&,
                          net::Outbox&);
    void recipe_command(const Player&, std::string_view, const std::vector<std::string_view>&, net::Outbox&);
    bool book_action(const Player&, const server::Intent&);
    void recipe_event(const contracts::TraceRecord&, net::Outbox&);
    void book_tick(const Player&, Client&, net::Outbox&, const runtime::Engine&);
    net::Bytes recipes_;
    std::array<std::vector<std::optional<std::size_t>>, 4> displays_;
    std::map<std::size_t, std::pair<std::uint8_t, std::uint32_t>> rules_;
    std::map<protocol::Uuid, server::PlayerBook> books_;
    void broadcast(const net::Bytes& packet, net::Outbox& out) const;
    std::map<std::string, std::int32_t> game_rules_;
    std::array<bool, contracts::dimension_count> save_forced_chunks_{true, true, true};
    void forceload_command(const Player&, std::string_view input, net::Outbox&);
    // Query order is the signed packed column key, with Z in the high half.
    struct ForcedOrder {
        bool operator()(contracts::ChunkPos a, contracts::ChunkPos b) const {
            if (a.z != b.z) return a.z < b.z;
            return static_cast<std::uint32_t>(a.x) < static_cast<std::uint32_t>(b.x);
        }
    };
    using ForcedColumns = std::map<contracts::ChunkPos, std::vector<std::uint32_t>, ForcedOrder>;
    std::array<ForcedColumns, contracts::dimension_count> forced_;
    void gamerule_command(const Player&, std::string_view input, net::Outbox&);
    void calendar_command(const Player&, const std::vector<std::string_view>&, net::Outbox&, const runtime::Engine&);
    void clock_sync(const runtime::Engine&, net::Outbox&);
    void weather(const runtime::Engine&, net::Outbox&);
    void maps(const runtime::Engine&, net::Outbox&);
    std::optional<contracts::Tick> last_clock_;
    std::uint64_t settled_admission_{};
    std::optional<std::int64_t> day_time_;
    std::optional<bool> daylight_;
    gameplay::Weather weather_{};
    gameplay::Rng spawn_rng_{0};
    std::int32_t spawn_radius_{};
    contracts::Vec3 spawn_point(contracts::Vec3 home, const runtime::Engine& engine);

    Client::Hands& project_hands(net::ConnId id, std::uint64_t admission);
    // No value means the tool cannot mine this block. Zero progress
    // still represents a permitted attempt on an unbreakable state.
    std::optional<float> dig_progress(const Player&, gameplay::BlockState, const runtime::Engine&);
    void handle(std::uint64_t arrival, Player& p, const server::Intent& intent, net::Outbox& out,
                const runtime::Engine& engine, const Dispatch& fallback);
    void admit(contracts::CommandBody body, Action&& action, std::optional<gameplay::BlockState> mined = {});
    void correct(const runtime::Engine& engine, net::Outbox& out, net::ConnId to, contracts::BlockPos at);
    struct InteractionUpdate {
        runtime::ChangeFeed::Block block;
        std::uint64_t root;
        bool first;
    };
    using InteractionUpdates = std::map<std::pair<contracts::DimensionId, contracts::BlockPos>, InteractionUpdate>;
    [[nodiscard]] InteractionUpdates interaction_updates(const runtime::Engine& engine, const ignition::Groups& groups) const;
    void predictions(const runtime::Engine& engine, net::Outbox& out, const ChunkWatchers::Changes& delivered,
                     InteractionUpdates& interactions, ignition::Groups& groups);
    void participants(const ChunkWatchers::Changes& changes, net::Outbox& out);
    void inventories(const runtime::Engine& engine, net::Outbox& out);
    using PickupRemovals = std::vector<EntityView::Removal>;
    struct PistonAction {
        std::size_t event;
        contracts::Direction facing;
        std::uint8_t code;
        std::vector<std::pair<std::vector<net::ConnId>, net::Frame>> after;
    };
    // A change of delay alone doesn't notify viewers. Only the last
    // explicit reset for this cell carries the final data for the tick.
    struct CageUpdate {
        std::size_t event;
        std::vector<net::ConnId> viewers;
    };
    using CageUpdates = std::map<std::pair<contracts::DimensionId, contracts::BlockPos>, CageUpdate>;
    static void short_pulses(const runtime::Engine&, std::span<PistonAction>);
    void ordered(const runtime::Engine& engine, net::Outbox& out, const Observe& observe, PickupRemovals& after_slots,
                 std::span<const PistonAction> pistons, const CageUpdates& cages,
                 const EntityView::Shooter& shooter);
    using BucketUpdates = std::vector<std::pair<net::ConnId, net::Frame>>;
    void blocks(const runtime::Engine& engine, net::Outbox& out, const ChunkWatchers::Changes& delivered,
                std::vector<PistonAction>& pistons, CageUpdates& cages, BucketUpdates& buckets);
    // Hold only the public terrain update until the next observer pass.
    // The world change and the sound/particles already happened.
    struct Pasture {
        std::vector<net::ConnId> viewers;
        std::vector<runtime::ChangeFeed::Block> cells;
    };
    std::map<std::pair<contracts::ChunkKey, int>, Pasture> pastures_;
    void publish_pastures(const runtime::Engine&, net::Outbox&);
    void relocate(const Player&, std::optional<contracts::ChunkKey> next);
    [[nodiscard]] std::vector<net::ConnId> nearby(contracts::Vec3 center, double distance,
        contracts::DimensionId dimension = contracts::DimensionId::overworld) const;
    [[nodiscard]] server::WireStack stack(const contracts::ItemStack& item) const;
    [[nodiscard]] const server::BlockPalette& palette();

    const contracts::VersionBundle& bundle_;
    const protocol::ContentTables& tables_;
    const evidence::ContentMapping& mapping_;
    std::optional<server::BlockPalette> palette_;
    Config config_;
    std::optional<std::uint8_t> difficulty_{config_.difficulty};
    contracts::CommandQueue& commands_;
    server::Wire wire_;
    net::Bytes server_data_{};
    Ticking ticking_{};
    EntityView view_;
    std::int32_t dimension_type_;
    std::uint64_t next_ticket_, cutoff_{};
    std::map<std::pair<std::uint16_t, std::uint32_t>, std::uint32_t> latest_;
    std::map<net::ConnId, Player> players_;
    std::map<protocol::Uuid, net::ConnId> online_;
    // Connection IDs can be reused and do not record admission order.
    std::vector<net::ConnId> listing_order_;
    std::optional<Clock::time_point> listed_at_;
    // An old connection can leave before its last commands reach the
    // simulation. Carry the selected slot, mode and need for a position
    // verdict across this boundary, never the proposed coordinates.
    struct Departure { std::uint8_t held, mode; bool movement; };
    std::map<protocol::Uuid, Departure> departures_;
    std::map<protocol::Uuid, std::set<gameplay::attributes::Attribute>> known_attributes_;
    std::map<net::ConnId, Client> clients_;
    Client::Turn turn_{}; // sum over all clients
    std::size_t payload_{}; // admitted since the last world tick
    std::deque<std::pair<contracts::DimensionId, std::vector<contracts::CommandBody>>> releases_;
    std::set<net::ConnId> moved_;
    std::map<net::ConnId, std::set<net::ConnId>> followers_;
    std::map<contracts::ChunkKey, std::set<net::ConnId>> cameras_;
    std::map<net::ConnId, std::vector<std::int32_t>> departed_;
    std::set<net::ConnId> changed_world_;
    std::map<std::uint64_t, Action> actions_;
    std::vector<MotionReport> reports_;
    // One receipt per consecutive admission range. Only the initiating
    // connection owns the reply, even when a target disconnects.
    struct PlayerNotice {
        enum class Kind { kill, grant, points, mode, spawnpoint, item, clear, default_mode, give };
        std::uint64_t next{}, last{};
        net::ConnId sender{};
        net::Bytes reply;
        Kind kind{};
        bool applied{};
        // Mode changes also notify the affected player, if still connected.
        net::ConnId target{};
        std::uint8_t mode{}, flags{};
        bool deferred{};
        bool rejected{};
        std::vector<net::ConnId> results{}; // Menu-zero result refreshes for /clear.
        struct ForcedMode { net::ConnId id; std::uint8_t flags; };
        std::vector<ForcedMode> forced{};
    };
    void player_receipts(const runtime::Engine&, net::Outbox&, bool after_slots);
    void mode_result(const PlayerNotice&, net::Outbox&);
    std::deque<PlayerNotice> player_notices_;
    bool defer_modes_{};
    using BlockKey = std::tuple<contracts::DimensionId, contracts::BlockPos, std::uint64_t, std::uint64_t>;
    std::map<BlockKey, std::deque<std::uint8_t>> queued_;
    // A frozen tick may leave a score write pending across many turns.
    static constexpr std::size_t score_reply_limit = 4096;
    struct ScoreRequest {
        std::uint64_t admission;
        std::optional<net::ConnId> sender;
        std::optional<HudQuery> query;
        bool silent{}; // shared ordering point for a function's writes
        std::size_t receipts{1}; // consecutive receipts ending at admission
        std::size_t sources{1}; // final receipt of each target contributes to the sum
    };
    std::optional<server::ScoreProjection> scores_;
    std::deque<ScoreRequest> score_requests_;
    struct BarRequest {
        std::uint64_t admission;
        net::ConnId sender;
        contracts::BossMutation expected;
        std::vector<protocol::nbt::Tag> audience;
    };
    gameplay::BossBars bars_;
    std::optional<std::uint64_t> bar_domain_;
    std::uint64_t next_bar_{};
    std::map<std::string, protocol::Uuid, std::less<>> bar_displays_;
    std::deque<BarRequest> bar_requests_;
    std::size_t pending_bar_names_{};
    struct StorageRequest {
        std::uint64_t admission;
        contracts::CommandStorage expected;
        std::optional<contracts::StorageValue> live;
    };
    StorageView storage_;
    std::optional<StorageView> pending_storage_;
    std::deque<StorageRequest> storage_requests_;
    std::size_t storage_bytes_{};
    // The latest durable stacks for one open command phase. A new
    // connection to this world inherits its own inventory by player key.
    using SlotKey = std::pair<contracts::PlayerKey, std::uint8_t>;
    struct AnimalNotice {
        contracts::EntityId target;
        std::optional<contracts::PlayerKey> dyer{};
    };
    using CoatChanges = std::map<EntityView::Target, std::uint8_t>;
    static void read_dye(std::span<const contracts::TraceRecord> events, CoatChanges& changes,
                         const CoatChanges* prior = nullptr);
    void dye_sound(EntityView::Target target, contracts::PlayerKey dyer, net::Outbox& out, std::size_t& staged);
    struct CommittedPrefix {
        contracts::Tick target{};
        std::uint64_t roots{}, admission{};
        std::size_t records{};
        contracts::TraceRecord last{};
        bool pending{};
        std::map<SlotKey, contracts::ItemStack> slots;
        // Transient effects belong to the next publication only. Store
        // simulation identities and resolve each live audience at delivery.
        std::vector<AnimalNotice> animals;
        EntityView::FrozenCoats coats;
        std::vector<runtime::ScoreUpdate> scores;
        std::size_t scores_sent{};
        std::vector<runtime::BossUpdate> bossbars;
        std::size_t bars_sent{};
        std::vector<runtime::StorageUpdate> storage;
        std::size_t storage_sent{};
        std::size_t storage_bytes{};
    };
    std::optional<CommittedPrefix> prefix_;
    [[nodiscard]] std::optional<gameplay::PlayerInventory> inventory_at(const runtime::Engine& engine,
                                                                       contracts::PlayerKey key) const;
    [[nodiscard]] bool published_slot(const Client&, std::size_t index, const contracts::TraceRecord&) const;
    std::optional<contracts::Tick> published_;
    Clock::time_point now_{};
    std::uint64_t nonce_{}, sound_seed_{};
    std::uint64_t animal_sound_state_{};
};

} // namespace circuit::view
