// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "advancement_watch.hpp"
#include "bossbar.hpp"
#include <circuit/runtime/forced_chunks.hpp>
#include "storage_command.hpp"
#include "suggestions.hpp"
#include "entities.hpp"
#include "operation_labels.hpp"
#include "../server/sound_seed.hpp"
#include "trail.hpp"
#include "../server/function_reply.hpp"
#include "limits.hpp"
#include "recovery.hpp"
#include "../server/score_command.hpp"
#include "../server/score_projection.hpp"
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/rng.hpp>
#include <array>
#include <chrono>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <tuple>
#include <variant>

namespace circuit::server { struct ServerData; struct CommandSource; struct CommandFailure; struct EntityTarget; }
namespace circuit::server::selector { struct Selector; }

namespace circuit::runtime { struct BlockEffects; }
namespace circuit::auth { class ChatTrust; }
namespace circuit::server::access { class Book; }

namespace circuit::server { enum class NewPack; }

namespace circuit::view {

struct AvatarView;
struct CommandHelp;
class CommandEcho;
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
    using PackStatus = std::expected<void, std::string>;
    using PreparePacks = std::function<PackStatus(std::shared_ptr<const server::ServerData>)>;
    using ApplyPacks = std::function<PackStatus(std::uint64_t, const PreparePacks&)>;
    struct Config {
        std::int32_t max_players;
        std::uint8_t view_distance, simulation_distance;
        std::uint32_t tracking_distance;
        // Reserve ticket pairs from this ID upwards for the lifetime of this world.
        std::uint32_t first_ticket;
        std::function<contracts::Vec3(const net::Identity&)> spawn;
        std::uint8_t initial_game_mode{}; // 0 survival, 1 creative, v15 also 2 adventure and 3 spectator
        std::size_t soft_limit{std::numeric_limits<std::size_t>::max()};
        std::chrono::milliseconds keep_alive_interval{15000};
        std::chrono::milliseconds keep_alive_timeout{15000};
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
        bool difficulty_locked{};
        bool hide_online_players{};
        bool query_enabled{};
        // Set explicitly when playing a first-generation recording.
        ChunkProjection chunk_projection{ChunkProjection::current};
        // Let clients set the pace of their chunks. Synthetic peers that do
        // not answer the batches leave this off.
        bool chunk_feedback{};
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
        bool command_blocks{};
        // The structure in a file of the world, by its full name. The host
        // reads nothing outside the directory of such files.
        std::function<contracts::editor::TemplateHandle(std::string_view)> template_file{};
        // Set only for the local operator interface. Never sent on login.
        std::optional<std::int64_t> local_seed{};
        // Supply even an empty description for current server sessions.
        // Embedded hosts and original wire recordings can omit it.
        std::optional<std::string> motd{};
        std::vector<std::byte> icon{}; // the PNG file of the server, told with the description
        float spawn_angle{};
        // Only a host with a trusted, attached console supplies a reply sink.
        std::function<void(std::string_view)> console_reply{};
        std::shared_ptr<const CommandHelp> command_help{};
        bool force_game_mode{};
        // As given to the simulation (contracts::SetHostRules).
        contracts::HostRules host_rules{};
        bool verified_only{};
        std::shared_ptr<const auth::ChatTrust> chat_trust{};
        bool secure_chat{};
        std::shared_ptr<server::access::Book> access{};
        bool enforce_whitelist{};
        std::uint8_t op_level{4};
        // Operators in play read what the console changes.
        bool broadcast_console{true};
        // Percentage of every entity's tracking range.
        std::int32_t broadcast_range{100};
        // Only operators change or use blocks this close to the world spawn.
        // Without any operator the area is open.
        std::int32_t spawn_protection{};
        bool local_operators{};
        std::array<net::Frame, 5> permission_trees{};
        std::array<std::shared_ptr<const CommandHelp>, 5> permission_help{};
        std::function<bool(net::ConnId, std::string_view)> control_request{};
        // Set by a server that has to keep running. A mismatch between the
        // records of a turn and what their presentation expects is reported
        // here, once per kind, and the affected clients get the current
        // state. Without it the mismatch is thrown, as tests need it.
        std::function<void(std::string_view)> presentation_fault{};
        // Names and descriptions of the packs there are now, active or not.
        std::function<std::vector<std::pair<std::string, std::string>>()> find_packs{};
        std::vector<std::string> disabled_packs{}; // turned off by a player
        // Writes a new pack of that name into the folder of the world.
        std::function<server::NewPack(const std::string& name, const std::string& mcmeta)> create_pack{};
        std::function<std::future<ApplyPacks>(const std::vector<std::string>&)> reload{};
    };

    struct Ticking {
        float rate{20};
        bool frozen{};
        std::uint32_t steps{};
    };
    enum class TickNotice { none, state, steps };
    // The owner updates this after a command or a counted step.
    void ticking(Ticking state, TickNotice notice, net::Outbox& out);
    // How long the last tick took, in nanoseconds: in all, for the world, for
    // what ran ahead of it, and waiting. Operators can ask for these samples.
    void sample_tick(std::array<std::int64_t, 4> parts, net::Outbox& out);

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
        // Turns left in which the client may still load the surroundings of a
        // new body, and whether the simulation has yet to learn of them.
        std::uint8_t loading{};
        bool loading_changed{};
        bool loading_kept{}; // the world still holds turns of an earlier session
        std::uint32_t chat_index{}; // per connection, only on protocol 772
        std::string remote_address{};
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
    // Under strain, connections and operators' controls of the clock are
    // served as ever, and everything that would add to the tick is refused.
    void strain(bool on) noexcept { strained_ = on; }
    // Whether players left whose last commands found no room in the queue.
    // Each further tick admits some of them.
    [[nodiscard]] bool departures_wait() const noexcept { return !releases_.empty(); }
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
    // Once per frozen player turn, after any early teleport publications.
    void prepare_frozen();
    // The border has moved further than the engine knows.
    [[nodiscard]] bool border_waits();
    void prepare_frozen_players(const runtime::Engine&);
    // Restore the pending block-event parameters alongside a restored engine.
    void restore(const gameplay::WorldDump& state);
    // No player source or network permission is inherited by this entry.
    void console_score(std::string_view command, net::Outbox& out);
    void console_transfer(std::string_view text, net::Outbox& out);
    void console_admin(std::string_view text, net::Outbox& out);
    // After publication, with no borrowed engine or player references.
    void apply_pack_request(net::Outbox& out, bool saving = true);
    [[nodiscard]] bool can_control(net::ConnId sender, std::string_view root) const;
    void control_reply(net::ConnId recipient, const protocol::nbt::Tag&, net::Outbox&) const;
    // A change made by a player follows the same feedback rules as an
    // immediate command, even when the reply waits for a checkpoint.
    void control_feedback(net::ConnId sender, const protocol::nbt::Tag&, net::Outbox&) const;
    // What the console did, told to the operators as the official servers do.
    void server_feedback(const protocol::nbt::Tag&, net::Outbox&) const;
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
    // For a second publish() in one turn of the server: see EntityView.
    void continue_turn() noexcept { view_.continue_turn(); }
    // The rules decide whether the attempted pickup succeeds.
    // The `scale` attribute of this player, as last published.
    [[nodiscard]] float scale(const Player&) const;
    bool pickup(net::ConnId id, const gameplay::Entity& entity);

private:
    friend struct SessionViewProbe;
    std::uint64_t consume(net::Inbox&, net::Outbox&, const Dispatch&, Clock::time_point, const runtime::Engine*);
    void join(net::ConnId id, net::JoinRequest request, net::Outbox& out, const runtime::Engine* engine, int waited = 0);
    [[nodiscard]] bool avatars() const { return contracts::has_player_rules(bundle_.rules->id); }
    [[nodiscard]] bool projects(contracts::DimensionId dimension) const {
        return dimension == contracts::DimensionId::overworld ||
               (bundle_.rules->id == contracts::portal_rules && config_.chunk_projection == ChunkProjection::current);
    }
    // Mixed embedders retain the original roster behavior for profiles
    // whose identity or signing session they manage themselves.
    // Live tab lists also carry the hat flag under the default player rules.
    // Chat and commands keep their own restriction to managed rosters.
    [[nodiscard]] bool current_roster(const Player& player, bool live_tab = false) const {
        return (live_tab || avatars() || config_.verified_only) && config_.chunk_projection == ChunkProjection::current &&
               (config_.verified_only ? player.verified : !player.verified && player.profile.properties.empty());
    }
    bool rider_camera(Player&, const gameplay::PlayerAvatar&, bool switched, net::Outbox&, const runtime::Engine&);
    void expel(std::span<const net::ConnId> lost, net::Outbox& out);
    void update_avatars(const runtime::Engine& engine, net::Outbox& out);
    void teleport_level(Player&, contracts::DimensionId, contracts::Vec3,
                        std::optional<std::pair<float, float>>, const runtime::Engine&);
    bool transfer_player(Player&, const gameplay::PlayerAvatar&, const runtime::Engine&, net::Outbox&, bool respawn,
                         bool own_angles);
    struct MotionReport {
        std::uint64_t admission;
        net::ConnId id;
        contracts::Vec3 destination;
        gameplay::player::Stance pose;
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
    void message_command(Player&, std::string_view text, net::Outbox&,
                         const server::signed_chat::Delivery* verified = nullptr);
    void update_chat_key(Player&, protocol::Reader&, net::Outbox&);
    void acknowledge_chat(Player&, protocol::Reader&, net::Outbox&);
    bool authenticated_chat(Player&, const server::Intent&, net::Outbox&);
    void send_signed(Player& recipient, const Player& sender, const server::signed_chat::Delivery&,
                     const protocol::nbt::Tag& display, net::Outbox&,
                     std::optional<server::Wire::CommandChat> kind = {},
                     const protocol::nbt::Tag* target = nullptr, const protocol::nbt::Tag* decorated = nullptr);
    bool chat(Player&, const server::Intent&, net::Outbox&);
    protocol::nbt::Tag display_name(const Player&, bool modern) const;
    // The yellow line that tells everyone of an arrival or a departure.
    protocol::Bytes presence(const Player&, std::string_view key) const;
    [[nodiscard]] net::Bytes difficulty_packet() const;
    void difficulty_command(const Player&, std::string_view input, net::Outbox&);
    // An operator's choice in the game menu. False when it cannot be queued.
    bool choose_difficulty(const Player&, std::uint8_t value, net::Outbox&);
    // A packet outside ordinary play. Nothing when it is another kind, else
    // the reason to close the connection, empty when there is none.
    [[nodiscard]] std::optional<std::string> rare_packet(Player&, std::string_view name, protocol::Reader&, net::Outbox&,
                                                         const runtime::Engine*);
    [[nodiscard]] net::Bytes tag_answer(std::int32_t transaction, const protocol::nbt::Tag& record) const;
    void send_settings(const Player& player, bool live, net::Outbox& out) const;
    void send_ticking(net::ConnId id, net::Outbox& out) const;
    void directory_command(const Player&, std::string_view text, net::Outbox&) const;
    bool misread(const Player& sender, std::string_view text, net::Outbox& out);
    void local_command(Player& p, std::string_view text, net::Outbox& out, const runtime::Engine& engine,
                       std::optional<std::size_t> reward = {});
    void run_reward_functions(const runtime::Engine&, net::Outbox&);
    // Commands that read entities while other commands of the same tick are
    // still to run. They and what their sender types next wait for a tick.
    struct WaitingCommand {
        net::ConnId sender{};
        std::string text{};
        int turns{};
        // Behind "execute summon": what remains, and the births it waits for.
        std::shared_ptr<const server::Suspension> rest{};
        std::vector<std::uint64_t> births{};
        std::vector<std::optional<server::EntityTarget>> born{};
    };
    static constexpr std::size_t max_waiting_commands = 256;
    static constexpr int max_waiting_turns = 20;
    std::vector<WaitingCommand> waiting_commands_{};
    struct PackRequest {
        net::ConnId sender;
        std::future<ApplyPacks> ready;
    };
    std::optional<PackRequest> pack_request_{};
    bool packs_changed_{};
    std::map<std::string, std::string> pack_descriptions_{};
    std::vector<std::string> pack_catalogue_{};
    bool packs_scanned_{};
    void scan_packs();
    struct PackAnswer;
    PackAnswer plan_pack(std::string_view text, std::size_t at, int permission, const server::text::Source* texts = nullptr);
    void request_packs(net::ConnId, std::vector<std::string>, net::Outbox&);
    // False when the command has to read the world first.
    bool pack_command(const Player&, std::string_view, net::Outbox&);
    [[nodiscard]] std::vector<std::string> pack_list(bool enabled) const;
    // The description of an enchantment that a pack adds or replaces.
    [[nodiscard]] std::optional<protocol::nbt::Tag> pack_enchantment(const std::string& name) const;
    std::optional<int> resuming_{}; // the turns of the one that runs now
    const WaitingCommand* suspended_{}; // likewise, if it has begun already
    void settle_births(const runtime::Engine&);
    void resume_commands(const runtime::Engine&, net::Outbox&);
    std::vector<std::pair<contracts::PlayerKey, std::size_t>> pending_reward_functions_{};
    // A suggestion request whose answer waits for pending changes.
    struct CommandHint {
        std::int32_t transaction;
        std::string text;
    };
    struct StorageReply {
        net::Bytes message;
        net::Bytes context{};
        [[nodiscard]] std::size_t size() const { return message.size() + context.size(); }
    };
    // A storage query after a deferred placement is evaluated against
    // the projection at the admission where it was requested.
    struct StorageRead { std::string text; };
    using HudQuery = std::variant<server::ScoreQuery, CommandHint, BossRead, StorageReply, StorageRead>;
    [[nodiscard]] StorageReply storage_message(std::string_view text,
        const std::expected<StorageAnswer, command_feedback::CommandError>& answer) const;
    void read_storage(std::optional<net::ConnId>, const StorageRead&, net::Outbox&);
    void placement_commit(const runtime::PlacementUpdate&, net::Outbox&);
    void data_storage(Player&, std::string_view, std::span<const std::string_view>,
                      const server::CommandSource&, net::Outbox&);
    void storage_commit(const runtime::StorageUpdate&);
    void read_hud(std::optional<net::ConnId>, HudQuery, net::Outbox&, const runtime::Engine* = nullptr);
    void reply_hud(std::optional<net::ConnId>, const HudQuery&, net::Outbox&, const runtime::Engine* = nullptr);
    void complete_command(net::ConnId, const server::Wire::Completion&, const runtime::Engine*, net::Outbox&);
    void suggest_command(const Player&, const CommandHint&, const runtime::Engine*, net::Outbox&);
    struct NamesRead {
        bool live{};          // from the engine of this moment
        std::size_t visits{}; // entities looked at
    };
    [[nodiscard]] std::vector<std::string> names_for(const Player&, NameList, std::string_view subject,
                                                     const runtime::Engine*, NamesRead&) const;
    [[nodiscard]] std::vector<std::string> tags_of(const Player&, std::string_view target, const runtime::Engine&,
                                                   std::size_t& visits) const;
    std::vector<menu_detail::Node> plain_tree_{}; // for hosts without a command tree
    void score_command(std::optional<net::ConnId>, std::string_view, net::Outbox&);
    [[nodiscard]] protocol::Uuid bar_display(const std::string& key);
    void bar_join(const Player&, net::Outbox&);
    void bar_command(const Player&, std::string_view, net::Outbox&);
    void bar_read(net::ConnId, const BossRead&, net::Outbox&) const;
    void bar_commit(const runtime::BossUpdate&, net::Outbox&);
    static void check_releases(std::span<const runtime::ScoreRelease>, std::size_t before, std::size_t updates);
    void publish_hud(const runtime::Engine&, net::Outbox&, bool advanced);
    void score_reply(std::optional<net::ConnId>, net::Outbox&, std::string text, bool error = false) const;
    // Replies in the words of the official server. Hosts without the full
    // command set keep the short English texts.
    [[nodiscard]] bool official_scores() const;
    [[nodiscard]] protocol::nbt::Tag holder_name(std::string_view holder, const runtime::Engine* engine) const;
    void score_read(std::optional<net::ConnId>, net::Outbox&, const server::ScoreQuery&, const runtime::Engine*) const;
    bool extra_command(Player&, std::string_view, const std::vector<std::string_view>&, net::Outbox&, const runtime::Engine&);
    [[nodiscard]] bool experience_settled() const;
    // Leaves a component that reads the world to the command planner.
    bool component_command(Player&, std::string_view, net::Outbox&);
    // Answers a command that the caller's own command tree does not name.
    bool unknown_command(const Player& sender, std::string_view text, net::Outbox& out) const;
    // Applies sendCommandFeedback to the replies of one command.
    [[nodiscard]] CommandEcho echo(net::ConnId caller, net::Outbox& out) const;
    void title_reply(const Player& sender, std::string_view verb, const Player* single, std::size_t count, net::Outbox&);
    void audience_reply(const Player& sender, std::string key, const Player* single, std::size_t count, net::Outbox&);
    struct TickProfile {
        bool active{};
        net::ConnId owner{};
        Clock::time_point start{};
        std::uint64_t first{};
    };
    bool profile_command(const Player&, std::string_view, net::Outbox&);
    protocol::nbt::Tag profile_reply(TickProfile&, std::string_view name);
    void finish_profile(net::Outbox&);
    TickProfile debug_{}, perf_{};
    std::uint64_t advanced_{}; // ticks since the start of the server
    [[nodiscard]] const gameplay::Scoreboard* selector_scores(std::string_view text) const;
    [[nodiscard]] std::vector<server::CommandPlayer> command_roster(std::string_view expression = {}) const;
    [[nodiscard]] Player* command_target(Player& sender, std::string_view name);
    // The players a command names. A selector can read every option.
    [[nodiscard]] std::vector<contracts::PlayerKey> audience(const Player& sender, std::string_view token) const;
    // Players and entities of a selector, or nothing while it cannot be told.
    [[nodiscard]] std::optional<std::vector<server::EntityTarget>> selected(const Player& sender, std::string_view token,
                                                                            const server::selector::Selector&) const;
    // The text of a message with its selectors replaced by names. It is empty
    // when the message has none.
    [[nodiscard]] std::expected<std::optional<protocol::nbt::Tag>, server::CommandFailure> named_message(
        const Player& sender, std::string_view text, std::size_t start) const;
    // Answers a malformed or misplaced selector as the official servers do.
    bool refuse_target(const Player& sender, std::string_view text, std::span<const std::string_view> words, net::Outbox&) const;
    const runtime::Engine* selecting_{}; // while a client's packets or commands run
    class Selecting {
    public:
        Selecting(const runtime::Engine*& slot, const runtime::Engine& engine) : slot_(slot), before_(std::exchange(slot, &engine)) {}
        ~Selecting() { slot_ = before_; }
        Selecting(const Selecting&) = delete;
        Selecting& operator=(const Selecting&) = delete;
    private:
        const runtime::Engine*& slot_;
        const runtime::Engine* before_;
    };
    mutable std::uint64_t selections_{};
    bool request_respawn(Player&, const runtime::Engine&);
    void raise_guards(const runtime::Engine&);
    std::optional<contracts::Tick> guards_raised_{};
    bool avatar_action(Player&, const server::Intent&, net::Outbox&, const runtime::Engine&);
    void spyglass_sound(const Player&, bool opening, net::Outbox&);
    void start_instrument(const Player&, std::uint8_t slot, const contracts::ItemStack&, net::Outbox&);
    void finish_timed_use(const Player&, bool complete, net::Outbox&);
    void frozen_hand(const Player&, AvatarView&, net::Outbox&);
    void avatar_prepare(Player&, const runtime::Engine&);
    void start_brush(const Player&, std::uint8_t slot, const runtime::Engine&);
    void brush_turn(const Player&, const runtime::Engine&);
    [[nodiscard]] std::optional<contracts::BlockHit> brush_target(const Player&, const runtime::Engine&) const;
    void consumption_sound(contracts::Vec3, contracts::DimensionId, const protocol::Bytes&, net::Outbox&);
    struct FrozenAvatarNotice;
    void avatar_publish(Player&, const gameplay::PlayerInventory&, const runtime::Engine&, net::Outbox&,
                        const FrozenAvatarNotice* frozen = nullptr);
    void avatar_finish(Player&, net::Outbox&);
    bool tread(const runtime::Engine&, contracts::DimensionId, const gameplay::Entity&, const footsteps::Gait::Turn&, net::Outbox&);
    void splash(const Player&, const gameplay::PlayerAvatar&, double fall, net::Outbox&);
    // A landing: the dust for everybody, the sounds for those who did not fall.
    void dust(contracts::Vec3, contracts::DimensionId, gameplay::BlockState floor, std::int32_t count, net::Outbox&);
    void floor_sound(const runtime::Engine&, contracts::Vec3, contracts::DimensionId, server::Wire::SoundCategory, net::Outbox&,
                     const Player* fallen = nullptr);
    void fall_sounds(const runtime::Engine&, const gameplay::Entity&, contracts::DimensionId, bool big, net::Outbox&);
    void land(const runtime::Engine&, contracts::DimensionId, const gameplay::Entity&, double fallen, net::Outbox&);
    void footstep(const Player&, const gameplay::PlayerAvatar&, const runtime::Engine&, net::Outbox&);
    std::map<net::ConnId, Trail::Update> trail_updates();
    void avatar_observe(Player& subject, net::ConnId viewer, std::int32_t number, const protocol::Bytes& bundle, net::Outbox&);
    void avatar_strike(std::span<const contracts::TraceRecord>&, net::Outbox&);
    void melee_contact(std::span<const contracts::TraceRecord>, const EntityView::Shooter&, net::Outbox&,
                       std::size_t& staged);
    void melee_finish(std::span<const contracts::TraceRecord>, std::uint8_t broken_slot, net::Outbox&);
    void spawn_egg_call_sound(std::optional<contracts::AnimalSpecies>, bool young, contracts::Vec3,
                              contracts::DimensionId, net::Outbox&, server::Wire::HostileVoice);
    static server::Wire::HostileVoice variant_voice(bool archer) {
        return archer ? server::Wire::HostileVoice::wither_skeleton : server::Wire::HostileVoice::husk;
    }
    static server::Wire::HostileVoice undead_voice(bool drowned, bool submerged, contracts::SkeletonSpecies,
                                                  bool zombified_piglin);
    void golem_sound(server::Wire::GolemSound, contracts::Vec3, contracts::DimensionId, net::Outbox&, float pitch = 1.f);
    void slime_cue(server::Wire::SlimeSound, std::uint8_t size, bool magma, contracts::Vec3, contracts::DimensionId,
                   net::Outbox&, float pitch = 0);
    void slime_action(const contracts::TraceRecord&, net::Outbox&);
    void ground_pain(contracts::GroundSpecies, float before, float after, bool silent, contracts::Vec3,
                     contracts::DimensionId, net::Outbox&, bool young = false);
    void animal_pain(contracts::AnimalSpecies, bool death, bool young, contracts::Vec3,
                     contracts::DimensionId, net::Outbox&,
                     server::Wire::HostileVoice = server::Wire::HostileVoice::endermite);
    void emit_fish_sound(contracts::FishSpecies, server::Wire::FishSound, contracts::Vec3,
                         contracts::DimensionId, net::Outbox&, float pitch = 0,
                         std::optional<net::ConnId> except = {});
    void fish_capture(const contracts::TraceRecord&, net::Outbox&);
    void fish_release(const contracts::TraceRecord&, const gameplay::Entity&, net::Outbox&,
                      std::vector<EntityView::BirthUpdate>&);
    void protected_hit(Player&, contracts::OrderKey, net::Outbox&);
    void avatar_events(const runtime::Engine&, net::Outbox&, const FrozenAvatarNotice* frozen = nullptr);
    void direct_effect(const Player&, const contracts::TraceRecord&, net::Outbox&);
    void avatar_damage(Player&, contracts::Vec3, std::uint64_t, contracts::BlockPos, net::Outbox&, bool cauldron = false);
    void direct_hit(const runtime::Engine&, std::span<const contracts::TraceRecord>,
                    const EntityView::Shooter&, net::Outbox&);
    void animal_arrow_feedback(const runtime::Engine&, std::span<const contracts::TraceRecord>, const EntityView::Shooter&, net::Outbox&,
                               std::size_t& staged);
    void embedded(Player&, net::Outbox&);
    void combat_damage(const Player&, net::Outbox&, bool living_source);
    void avatar_death(const Player&, gameplay::Harm, bool, const Player*, net::Outbox&,
                      std::optional<protocol::Uuid> source = {},
                      std::optional<gameplay::EntityKind> source_kind = {}, bool owned_fang = false);
    void avatar_hide(Player&, bool expired, net::Outbox&);
    void avatar_velocity(Player&, net::Outbox&);
    void send_position(Player& p, net::Outbox& out, std::optional<contracts::Vec3> seat = {});
    // Tells the riders of each vehicle that a command moved where both are now.
    void carry_riders(const runtime::Engine& engine, net::Outbox& out);
    [[nodiscard]] bool teleport_ready(const Player&) const;
    [[nodiscard]] bool teleport_group(std::span<const contracts::Command> admitted) const;
    void default_mode_command(const Player&, std::string_view input, net::Outbox&);
    void mode_command(Player& sender, std::string_view token, std::uint8_t mode, net::Outbox&);
    void mode_frames(const Player&, std::uint8_t mode, std::uint8_t flags, net::Outbox&);
    void publish_world_spawn(const contracts::SetWorldSpawn&, net::Outbox&);
    void publish_messages(const runtime::BlockEffects&, net::Outbox&);
    void answer_editor(net::ConnId, contracts::editor::Answer, const std::string& name, net::Outbox&);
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
        contracts::EntityId cart{}, merchant{};
        bool sent_offers{};
        [[nodiscard]] std::optional<contracts::BlockPos> location() const {
            if (cart.value || merchant.value) return {};
            return pos;
        }
        [[nodiscard]] int size() const { return leading + (menu == 17 ? 0 : 36) + (menu == 7 ? 1 : 0); }
    };
    // Live 772 clients track player UUIDs independently of the entity stream.
    struct Locator {
        struct State {
            contracts::BlockPos position;
            std::uint8_t distance;
            bool spectator, absent, hidden;
            double x, z, y, transmit, receive;
            contracts::LocatorIcon icon;
            std::uint64_t revision;
            bool operator==(const State&) const = default;
        };
        contracts::BlockPos position{};
        bool spectator{}, absent{}, concealed{}, relocated{};
        std::optional<State> previous;
        bool distant{};
        contracts::Vec3 feet{};
        contracts::LocatorSettings settings{};
        contracts::LocatorIcon icon{};
        std::uint64_t revision{};
        struct Marker {
            std::variant<std::monostate, contracts::BlockPos, contracts::ChunkPos, float> position;
            contracts::LocatorIcon icon{};
            protocol::Uuid uuid{};
            std::uint64_t revision{};
        };
        std::map<net::ConnId, Marker> visible;
        std::map<EntityView::Target, Marker> actors;
        void sample(const gameplay::PlayerInventory&, bool teleport);
        [[nodiscard]] State state(const Player&) const;
        [[nodiscard]] bool camera_changed(const State&) const;
    };
    struct Client {
        Clock::time_point sent; // the last question that keeps the connection alive
        Clock::time_point active{};
        contracts::Statistics sent_statistics{};
        // Columns to send again, once a mismatch made this view unreliable.
        std::optional<std::set<contracts::ChunkKey>> stale{};
        std::uint64_t refreshed{};
        bool portal_effect{}, transfer_slot{}, dismount{}, sampling{};
        std::optional<protocol::Uuid> dragon_bar{};
        float dragon_progress{};
        std::optional<protocol::Uuid> raid_bar{};
        float raid_progress{};
        unsigned raid_label{};
        struct Transfer {
            contracts::DimensionId destination;
            std::optional<std::pair<float, float>> turn;
        };
        std::optional<Transfer> transfer{};
        bool live_settings{};
        std::optional<Locator> locator{};
        struct Conversation {
            server::signed_chat::History history;
            std::optional<server::signed_chat::Chain> chain;
        };
        std::unique_ptr<Conversation> conversation{};
        std::shared_ptr<AvatarView> avatar{};
        std::optional<contracts::ChunkPos> world_spawn_column{};
        std::optional<contracts::SetWorldSpawn> announced_spawn{};
        std::optional<std::int64_t> challenge{};
        std::int32_t teleport{1};
        bool sprinting{}, moving{}, correction{}, awaiting_resume{}, turn_after_load{}, committed_position{};
        std::optional<contracts::PlayerMove> motion{};
        std::optional<Trail> trail{}; // what the viewers of this player know
        float head{}; // the yaw of the tick before
        // Where the last request of `motion` sets off, and the reports held
        // back because the blocks of the last tick seem to refuse it. The
        // inbox bounds them. The receipt of that request releases or drops
        // them at the end of the turn.
        struct Departure {
            contracts::Vec3 position;
            bool on_ground{}, landed{};
        };
        std::optional<Departure> departure{};
        std::vector<server::intent::Move> withheld{};
        // A key change is immediate for movement. The eye height on an
        // entity use is sampled before this entire inbound prefix.
        std::optional<bool> sneak_before_key{}, reported_sneak{};
        std::uint8_t held_keys{}; // see input::Sneak::keys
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
        std::size_t turn_work{}; // decoding work since the last tick
        std::size_t shown{};     // component bytes sent lately, see limits.cpp
        std::uint32_t chatter{}; // what recent chat and commands add up to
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
        bool advancement_sync{};
        std::set<std::size_t> visible_advancements{};
        std::optional<contracts::Tick> criterion_tick{};
        contracts::DimensionId criterion_dimension{contracts::DimensionId::overworld};
        std::vector<std::pair<std::uint8_t, std::int32_t>> criterion_effects{};
        std::vector<gameplay::Criterion> criteria{};
        CriterionWatch criterion_watch{};
        std::optional<std::size_t> advancement_tab{};
        std::array<contracts::ItemStack, contracts::player_slots - 5> book_items{};
        std::vector<std::size_t> used{};
        std::vector<std::uint64_t> returned{};
        struct SentMap {
            std::vector<gameplay::MapMarker> markers;
            std::shared_ptr<const std::vector<std::uint8_t>> colors; // null until the first packet
        };
        std::map<int, SentMap> maps{};
        std::optional<contracts::Tick> levelup{};
        std::map<net::ConnId, std::int32_t> others{};
        struct Dig {
            contracts::DimensionId dimension;
            contracts::BlockPos at;
            contracts::Tick start;
            bool delayed{};
            std::int32_t stage{-1}; // last shown to the others
        };
        std::optional<Dig> digging{};
        std::array<contracts::ItemStack, contracts::player_slots> items{};
        contracts::ItemStack cursor{};
        struct Highlight {
            std::int32_t index;
            server::WireStack bag;
            bool inserting{};
        };
        std::map<int, Highlight> highlights{};
        [[nodiscard]] int bag_slot(int slot) const;
        [[nodiscard]] const server::WireStack* remote_bag(int key) const;
        void swap_bags(int first, int second);
        bool dragging{}, refresh_hands{};
        // An admitted prefix can move a tool before its use. Keep the
        // published inventory intact for corrections and never grant an
        // unknown stack the attributes of its predecessor.
        struct Hands {
            std::uint64_t through{};
            std::array<std::optional<contracts::ItemStack>, contracts::player_slots> slots{};
            std::array<contracts::ItemStack, contracts::extra_equipment_slots> extra_equipment{};
            std::optional<contracts::ItemStack> cursor{};
            std::optional<bool> dragging{};
            void click(const server::intent::ContainerClick&, bool creative, bool bundles);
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
        bool dropped{}, orb{}, experience_command{}, teleport{}, use_on{}, local_teleport{};
        enum class Closing : std::uint8_t { none, track_returns, empty_cursor } closing{};
        std::uint64_t previous_wear{};
        bool using_other_hand{};
        std::uint8_t replace_slot{}; // Personal slot, or zero for other actions.
        enum class Summon : std::uint8_t { none, errors, all } summon{};
        std::optional<contracts::LootGrant::Mode> loot_reply{};
        std::optional<contracts::BlockPos> loot_at{};
        std::optional<std::string> command_edit{};
        std::string editor_name{}; // of a structure block, for the answer
        contracts::EntityId cart{};
        contracts::EntityId boat_move{};
    };
    void track_summon(std::uint64_t admission, net::ConnId sender);
    static std::pair<contracts::Vec3, contracts::Vec3> throw_from(
        const Player&, const contracts::PlayerMove* rotation = nullptr);
    void open_cart(const Player&, contracts::EntityId, const runtime::Engine&, net::Outbox&);
    // Bounds on one connection's share of a turn, see limits.cpp.
    [[nodiscard]] std::size_t work_allowance(const Client&) const;
    void spend_work(Client&, std::size_t work, std::size_t bytes);
    // Whether the turn has room to answer a suggestion request, which it then takes.
    [[nodiscard]] bool may_suggest(Client&, std::size_t text);
    // The same for reading the components of the item an action uses.
    [[nodiscard]] bool may_use(const Player&, const server::Intent&, const runtime::Engine*);
    [[nodiscard]] std::size_t station_bytes(const Player&, const server::Intent&, const runtime::Engine&) const;
    void count_chat(net::ConnId id);
    [[nodiscard]] bool chats_too_much(const Player& player) const;
    // Room for component or text payloads in the next tick's log record.
    [[nodiscard]] bool payload_fits(std::size_t bytes, std::size_t copies = 1) const;
    [[nodiscard]] bool reserve_payload(std::size_t bytes, std::size_t copies = 1);
    // The fields and the structure file of an edit, as the log holds them.
    [[nodiscard]] bool reserve_edit(const contracts::EditEditor&);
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
    static void limit_names(std::vector<gameplay::MapMarker>&);
    // Sends a merchant's trades. False when they have to wait for a later turn.
    [[nodiscard]] bool send_offers(net::ConnId, Client&, std::int32_t window, const contracts::VillageProfile&,
                                   int standing, unsigned hero, bool regular, net::Outbox&);
    void end_turn();
    void release(contracts::DimensionId, std::vector<contracts::CommandBody>);
    void settle_releases();
    void refuse(Player&, const server::Intent&, net::Outbox&);
    void open_window(const Player&, contracts::BlockPos, const runtime::Engine&, net::Outbox&);
    void close_window(const Player&, net::Outbox&, bool notify);
    bool spectator_action(Player&, const server::Intent&, const runtime::Engine&, net::Outbox&);
    void follow(const runtime::Engine&, net::Outbox&);
    void bundle_pulse(const Player&);
    void crossbow_input(const Player&, std::uint8_t slot, const contracts::ItemStack&,
                        gameplay::PlayerInventory&, float yaw, float pitch);
    void crossbow_command(const Player&, std::uint8_t slot, std::uint16_t ticks, float yaw, float pitch);
    void crossbow_latch(const Player&);
    void release_crossbow(const Player&, net::Outbox&);
    void crossbow_turn(const Player&, AvatarView&, net::Outbox&);
    void crossbow_result(net::ConnId, std::uint64_t admission, bool accepted);
    void crossbow_cue(const Player&, server::Wire::CrossbowSound, float pitch, net::Outbox&);
    void crossbow_loaded(const contracts::TraceRecord&, net::Outbox&);
    void select_bundle(Client&, const server::intent::BundleSelection&);
    int bundle_click(Client&, const server::intent::ContainerClick&);
    void sync_bundles(Client&) const;
    void bundle_feedback(const contracts::TraceRecord&, bool spawned, net::Outbox&);
    bool menu_action(const Player&, const server::Intent&, bool pending, net::Outbox&);
    void open_merchant(const Player&, Client&, const gameplay::PlayerInventory&, const runtime::Engine&, net::Outbox&);
    void sync_window(const Player&, Client&, const gameplay::PlayerInventory&, const runtime::Engine&, net::Outbox&);
    void pulse(net::Outbox& out);
    [[nodiscard]] bool locator_enabled() const;
    void begin_waypoints(const Player&, Client&, const gameplay::PlayerInventory*, net::Outbox&);
    bool waypoint(const Player& viewer, Locator& receiver, const Player& subject, net::Outbox&, bool before_motion = false);
    bool mark_waypoint(const Player&, const Locator&, Locator::Marker&, protocol::Uuid, contracts::Vec3,
                       const contracts::LocatorIcon&, bool relocated, std::uint64_t revision, net::Outbox&);
    void publish_transmitters(const runtime::Engine&, net::Outbox&);
    void retire_waypoints(const Player&, bool replace, net::Outbox&);
    void publish_waypoints(std::span<const net::ConnId> changed, bool enabled, net::Outbox&);
    void initial_inventory(const Player&, Client&, const gameplay::PlayerInventory&, net::Outbox&);
    void first_vitals(const Player&, Client&, const gameplay::PlayerInventory&, const runtime::Engine&, net::Outbox&);
    const net::Bytes& recipe_data();
    std::int32_t item_number(std::uint16_t) const;
    bool has_book() const;
    void send_recipes(net::ConnId, std::span<const std::pair<std::size_t, std::uint8_t>> shown, bool replace, net::Outbox&);
    void book_start(const Player&, Client&, const gameplay::PlayerInventory&, net::Outbox&);
    [[nodiscard]] protocol::nbt::Tag advancement_name(const server::BookAdvancement&) const;
    void announce_advancement(const Player&, const server::BookAdvancement&, net::Outbox&);
    void advancement_update(const Player&, Client&, net::Outbox&, bool notify = true);
    void advancement_tab(const Player&, std::string_view, net::Outbox&);
    void known(const Player&, const std::vector<std::size_t>&, bool add);
    void unlocks(const Player&, const server::Unlocks&, net::Outbox&, bool notify = true);
    void learn_from_book(const Player&, const contracts::ItemStack&, net::Outbox&);
    [[nodiscard]] bool camera_alive(net::ConnId) const;
    void reset_camera(Player&, net::Outbox&);
    void arrive_camera(const Player&, const Player&, std::int32_t, net::Outbox&);
    void clear_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&, net::Outbox&);
    void refresh_result(net::ConnId, net::Outbox&);
    // `read` names what the new stack was computed from.
    void replace_slot(const Player&, std::uint8_t slot, const contracts::ItemStack&, std::optional<contracts::SlotRead> read = {});
    void loot_command(Player&, std::string_view, std::span<const std::string_view>, net::Outbox&);
    void loot_reply(net::ConnId, const contracts::TraceRecord*, const runtime::Engine&,
                    std::optional<contracts::BlockPos>, net::Outbox&);
    void give_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&, net::Outbox&);
    void item_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&, net::Outbox&);
    [[nodiscard]] std::optional<gameplay::PlayerInventory> command_inventory(
        const Player&, const runtime::Engine&, bool reading = false) const;
    // The first admission that the readable world does not hold yet. Without a
    // value neither blocks nor entities can be read before the next publication.
    [[nodiscard]] std::optional<std::uint64_t> settled() const;
    // Whether the open prefix is followed by the queue alone. Otherwise a
    // group already left the queue and waits for the next world tick.
    [[nodiscard]] bool prefix_current() const;
    // No admitted step of this player waits, in a frozen world as well.
    [[nodiscard]] bool standing_still(const Player&, const runtime::Engine&) const;
    [[nodiscard]] std::optional<gameplay::player::Attributes> player_attributes(const Player&, const runtime::Engine&) const;
    void transfer_command(Player*, std::string_view, net::Outbox&);
    void admin_command(Player*, std::string_view, net::Outbox&);
    [[nodiscard]] std::uint8_t permission(const Player&) const;
    // The square in which this player may not change blocks, if there is one.
    [[nodiscard]] std::optional<contracts::SpawnGuard> spawn_guard(const Player& player, const runtime::Engine& engine) const;
    void permission_update(const Player&, net::Outbox&, bool send_level) const;
    void waypoint_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&,
                          net::Outbox&);
    void attribute_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&,
                           net::Outbox&);
    // The modifiers a target has; false for any other part of the command.
    bool attribute_matches(Player&, const server::Wire::Completion&, const runtime::Engine&, net::Outbox&);
    void spectate_command(Player&, std::string_view, std::span<const std::string_view>, const runtime::Engine&,
                          net::Outbox&);
    void advancement_command(const Player&, std::string_view, const std::vector<std::string_view>&, net::Outbox&, std::int32_t* preview = nullptr);
    void recipe_command(const Player&, std::string_view, const std::vector<std::string_view>&, net::Outbox&, std::int32_t* preview = nullptr);
    bool book_action(const Player&, const server::Intent&, net::Outbox&);
    void recipe_event(const contracts::TraceRecord&, net::Outbox&);
    void book_tick(const Player&, Client&, net::Outbox&, const runtime::Engine&);
    void book_events(const Player&, Client&, net::Outbox&, const runtime::Engine&);
    void play_criteria(const Player&, Client&, const runtime::Engine&, std::span<const contracts::ItemStack>, net::Outbox&);
    net::Bytes recipes_;
    std::array<std::vector<std::optional<std::size_t>>, 4> displays_;
    std::map<std::size_t, std::pair<std::uint8_t, std::uint32_t>> rules_;
    std::map<protocol::Uuid, server::PlayerBook> books_;
    // Books of players who left, as the simulation will hold them once every
    // admitted change is committed. The entry of `books_` goes then, and is
    // read back from there on a return. After `looks` ticks it stays instead.
    struct ParkedBook { contracts::Knowledge saved; std::uint8_t looks{200}; };
    std::map<protocol::Uuid, ParkedBook> parked_books_;
    void park_book(const protocol::Uuid&);
    void drop_saved_books(const runtime::Engine&);
    void broadcast(const net::Bytes& packet, net::Outbox& out) const;
    std::map<std::string, std::int32_t> game_rules_;
    // The world border at the present moment (world_border.cpp). The engine
    // follows with the milliseconds that its queue receives.
    contracts::WorldBorder border_{};
    std::optional<Clock::time_point> border_since_;
    std::int64_t border_due_{};
    void pass_border_time();
    void prepare_border();
    [[nodiscard]] const contracts::WorldBorder& present_border();
    [[nodiscard]] bool inside_border(contracts::DimensionId, contracts::BlockPos);
    void accept_border(const contracts::WorldBorder&);
    void border_command(const Player&, std::string_view input, contracts::Vec3 origin, net::Outbox&);
    std::array<bool, contracts::dimension_count> save_forced_chunks_{true, true, true};
    void forceload_command(const Player&, contracts::DimensionId, contracts::Vec3 origin, std::string_view input, net::Outbox&);
    using ForcedColumns = runtime::ForcedColumns;
    std::array<ForcedColumns, contracts::dimension_count> forced_;
    void gamerule_command(const Player&, std::string_view input, net::Outbox&);
    [[nodiscard]] bool rule_set(std::string_view name) const;
    // Clients keep their own copy of three rules. Every write tells them,
    // also one that changes nothing.
    void announce_rule(const contracts::SetGameRule&, net::Outbox&);
    void calendar_command(const Player&, const std::vector<std::string_view>&, net::Outbox&, const runtime::Engine&);
    void clock_sync(const runtime::Engine&, net::Outbox&);
    void weather(const runtime::Engine&, net::Outbox&);
    using MapKey = std::variant<net::ConnId, std::pair<contracts::BlockPos, bool>, std::string>;
    struct ChartMarks {
        std::vector<std::pair<MapKey, gameplay::MapMarker>> entries;
        std::set<std::string> pins;
        std::vector<contracts::ComponentPatch> read; // of the items that are there now
        // The map as of the last tick somebody saw it, shared by everyone
        // who was sent it.
        std::shared_ptr<const std::vector<std::uint8_t>> colors;
    };
    std::map<int, ChartMarks> chart_marks_;
    void maps(const runtime::Engine&, net::Outbox&);
    std::optional<contracts::Tick> last_clock_;
    std::uint64_t settled_admission_{};
    std::optional<std::int64_t> day_time_;
    std::optional<bool> daylight_;
    gameplay::Weather weather_{};
    gameplay::Rng spawn_rng_{0};
    std::int32_t spawn_radius_{};
    std::optional<contracts::SetWorldSpawn> published_spawn_{};
    // Of the last admitted world spawn that no tick has published yet.
    std::optional<contracts::ChunkPos> admitted_spawn_{};
    // Where the start ticket will be when the next command runs.
    [[nodiscard]] std::optional<contracts::ChunkPos> spawn_column(net::ConnId id) const {
        return admitted_spawn_ ? admitted_spawn_ : clients_.at(id).world_spawn_column;
    }
    contracts::Vec3 spawn_point(contracts::Vec3 home, const runtime::Engine& engine);
    void retire(Player&);
    // Where the world takes players without a point of their own.
    struct Landing {
        contracts::Vec3 feet;
        bool loaded{true}; // false: only the column is known yet
    };
    Landing world_home(contracts::Vec3 home, const runtime::Engine& engine);
    bool load_landing(const Landing&);
    // Wait for a landing column or for the previous body's last command.
    struct WaitingJoin {
        net::ConnId id;
        net::JoinRequest request;
        int turns;
        std::optional<contracts::Tick> after{};
    };
    static constexpr int max_landing_turns = 5;
    std::vector<WaitingJoin> waiting_joins_;

    Client::Hands& project_hands(net::ConnId id, std::uint64_t admission);
    // No value means the tool cannot mine this block. Zero progress
    // still represents a permitted attempt on an unbreakable state.
    std::optional<float> dig_progress(const Player&, gameplay::BlockState, const runtime::Engine&);
    void dig_stage(const Player&, contracts::BlockPos, std::int32_t stage, net::Outbox&);
    // `turns` counts the tick of the start as one.
    [[nodiscard]] static std::int32_t dig_stage_after(float progress, contracts::Tick turns);
    void dig_stages(const runtime::Engine&, net::Outbox&);
    void cancel_dig(const Player&, contracts::BlockPos, net::Outbox&);
    // The middle mouse button (pick.cpp).
    void pick(Player&, const server::intent::Pick&, const runtime::Engine&, net::Outbox&);
    void take_pick(Player&, contracts::ItemStack, const runtime::Engine&, net::Outbox&);
    [[nodiscard]] contracts::ItemStack block_pick(const Player&, contracts::BlockPos, bool data, const runtime::Engine&);
    [[nodiscard]] contracts::ItemStack entity_pick(const Player&, std::int32_t number, const runtime::Engine&) const;
    // Finished by the server itself during this tick's preparation.
    struct DugBlock { net::ConnId digger; contracts::BlockPos at; std::int32_t stage; };
    std::vector<DugBlock> dug_{};
    void handle(std::uint64_t arrival, Player& p, const server::Intent& intent, net::Outbox& out,
                const runtime::Engine& engine, const Dispatch& fallback);
    // Until the client says that it has loaded, for 60 turns at most, nothing
    // harms a new body and its hands and feet are ignored (travel/loading).
    void await_client(Player&) noexcept;
    void client_loaded(Player&);
    void announce_loading(Player&);
    [[nodiscard]] static bool needs_surroundings(const server::Intent&) noexcept;
    void pass_loading();
    void admit(contracts::CommandBody body, Action&& action, std::optional<gameplay::BlockState> mined = {});
    void correct(const runtime::Engine& engine, net::Outbox& out, net::ConnId to, contracts::BlockPos at);
    struct InteractionUpdate {
        runtime::ChangeFeed::Block block;
        std::uint64_t root;
        bool first;
    };
    using InteractionUpdates = std::map<std::pair<contracts::DimensionId, contracts::BlockPos>, InteractionUpdate>;
    [[nodiscard]] InteractionUpdates interaction_updates(const runtime::Engine& engine, const ignition::Groups& groups) const;
    [[nodiscard]] static float evaporation_pitch(const contracts::TraceRecord&);
    void mud_splashes(const contracts::TraceRecord&, net::Outbox&, const std::function<void()>& reserve);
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
    void hand_window(net::ConnId, Client&, net::Outbox&);
    void present(const runtime::Engine& engine, net::Outbox& out, const Observe& observe);
    // True if the error is a mismatch that this host recovers from. Reports
    // the first of its kind and closes the bundles that were left open.
    bool recover(const std::exception& e, std::string_view stage,
                 std::span<const contracts::TraceRecord> events = {}, std::size_t at = 0);
    void report_fault(std::string_view what, std::string_view stage, std::span<const contracts::TraceRecord> events = {},
                      std::size_t at = 0);
    // The same for one part of a packet, which then goes out without its data.
    bool tolerate(const std::exception& e, std::string_view part, std::string_view effect = "It is shown without its data.");
    bool first_fault(std::string kind);
    void stale(std::span<const contracts::TraceRecord> events);
    void stale_blocks(const runtime::Engine& engine);
    void stale(net::ConnId id);
    void settle(const contracts::TraceRecord& verdict);
    void refresh_stale(net::Outbox& out);
    void prefix_shown();
    void settle_prefix();
    void catch_up(std::span<const contracts::TraceRecord> root, std::size_t shown, const runtime::Engine&, net::Outbox&);
    void acknowledge(const contracts::TraceRecord& verdict, const Action&, const runtime::Engine&, net::Outbox&);
    [[nodiscard]] static const contracts::TraceRecord* loot_receipt(std::span<const contracts::TraceRecord> events, std::size_t i);
    void summon_failure(net::ConnId, net::Outbox&);
    [[nodiscard]] protocol::Bytes summon_success(const gameplay::Entity& born) const;
    void arrive(net::ConnId, contracts::DimensionId, contracts::Vec3 at, net::Outbox&);
    void dismiss(net::ConnId, contracts::EntityId merchant, net::Outbox&);
    recovery::Bundles* bundles_{}; // during a recoverable publish()
    std::set<std::string> faults_;
    std::uint64_t publications_{};
    void ordered(const runtime::Engine& engine, net::Outbox& out, const Observe& observe, PickupRemovals& after_slots,
                 std::span<const PistonAction> pistons, const CageUpdates& cages,
                 const EntityView::Shooter& shooter, std::vector<EntityView::ShotUpdate>& volley,
                 std::vector<EntityView::BirthUpdate>& released);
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
    void publish_raids(const runtime::Engine&, net::Outbox&);
    void publish_dragon(const runtime::Engine&, net::Outbox&);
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
    bool difficulty_locked_{config_.difficulty_locked};
    struct Carried {
        EntityView::Target vehicle;
        // Where the command says it looks. A cart forgets the pitch in the
        // same tick, and its riders hear it all the same (vehicles/told).
        std::optional<contracts::MoveActors::Look> look{};
    };
    std::vector<Carried> carried_;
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
    Clock::time_point latency_told_{};
    // An old connection can leave before its last commands reach the
    // simulation. Carry the selected slot, mode and need for a position
    // verdict across this boundary, never the proposed coordinates.
    struct Departure { std::uint8_t held, mode; bool movement, changing_body; };
    std::map<protocol::Uuid, Departure> departures_;
    std::map<protocol::Uuid, std::set<gameplay::attributes::Attribute>> known_attributes_;
    std::map<net::ConnId, Client> clients_;
    std::size_t turn_work_{}, shown_{}; // sums over all clients
    std::size_t payload_{}; // admitted since the last world tick
    bool strained_{};
    // Structure files read since then by their names, also those not found.
    static constexpr std::size_t max_offers = 64;
    std::map<std::string, contracts::editor::TemplateHandle, std::less<>> offers_{};
    std::deque<std::pair<contracts::DimensionId, std::vector<contracts::CommandBody>>> releases_;
    std::set<net::ConnId> moved_;
    std::set<net::ConnId> resized_;
    [[nodiscard]] double player_range(std::uint8_t radius) const;
    std::map<net::ConnId, std::set<net::ConnId>> followers_;
    std::map<contracts::ChunkKey, std::set<net::ConnId>> cameras_;
    std::map<net::ConnId, std::vector<std::int32_t>> departed_;
    std::set<net::ConnId> changed_world_;
    std::map<std::uint64_t, Action> actions_;
    std::vector<MotionReport> reports_;
    // One receipt per consecutive admission range. Only the initiating
    // connection owns the reply, even when a target disconnects.
    struct PlayerNotice {
        enum class Kind { kill, grant, points, mode, spawnpoint, item, clear, default_mode, give, waypoint };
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
        EntityView::Target transmitter{};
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
        bool removing{}; // "remove" is stored as a negative addition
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
    struct PlacementRequest {
        std::uint64_t admission;
        std::optional<net::ConnId> sender;
        contracts::StoredPlacement expected;
        bool fork;
        server::FunctionReply function{};
        command_feedback::OperationLabels labels{};
    };
    std::deque<PlacementRequest> placement_requests_;
    struct LateReply {
        PlacementRequest request;
        contracts::StoredPlacement command;
        gameplay::PlacementResult result;
    };
    std::vector<LateReply> late_replies_;
    struct LateLine {
        net::ConnId peer{};
        net::Bytes packet;
        int wait{}; // publications to pass first
    };
    std::vector<LateLine> late_lines_;
    [[nodiscard]] std::optional<protocol::nbt::Tag> summon_line(const runtime::Engine&, std::uint64_t admission) const;
    void placement_reply(const PlacementRequest&, const contracts::StoredPlacement&, const gameplay::PlacementResult&, net::Outbox&);
    void late_replies(net::Outbox&);
    std::size_t placement_scores_{}, placement_storage_{};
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
    struct BundleNotice {
        contracts::TraceRecord feedback;
        EntityView::Target target;
    };
    struct CrossbowNotice {
        std::uint64_t admission;
        bool accepted;
        std::vector<contracts::TraceRecord> effects{};
    };
    void frozen_crossbow(const CrossbowNotice&, const EntityView::Shooter&, net::Outbox&,
                         std::vector<EntityView::ShotUpdate>& volley);
    void crossbow_report(const contracts::TraceRecord&, net::Outbox&);
    void trident_report(const contracts::TraceRecord&, net::Outbox&);
    void start_spin(const contracts::TraceRecord&, const contracts::TraceRecord&, net::Outbox&);
    struct BlockUseNotice {
        std::uint64_t admission{};
        bool accepted{};
        std::optional<contracts::TraceRecord> cue{};
        std::vector<EntityView::Target> drops{};
        bool inserted{};
        bool excavated{};
    };
    void play_brush(const contracts::TraceRecord&, net::Outbox&, bool excavated = false);
    void check_brush(const contracts::Command&, std::span<const contracts::TraceRecord>,
                     std::span<const gameplay::Entity>&, std::map<EntityView::Target, gameplay::Entity>&,
                     BlockUseNotice&) const;
    void check_surface_use(const contracts::Command&, std::span<const contracts::TraceRecord>,
                        std::span<const gameplay::Entity>&, std::map<EntityView::Target, gameplay::Entity>&,
                        BlockUseNotice&) const;
    void check_flower_pot(const contracts::Command&, std::span<const contracts::TraceRecord>,
                          std::span<const gameplay::Entity>&, std::map<EntityView::Target, gameplay::Entity>&,
                          BlockUseNotice&) const;
    void check_block_drop(const contracts::Command&, std::span<const contracts::TraceRecord>,
                          std::span<const gameplay::Entity>&, std::map<EntityView::Target, gameplay::Entity>&,
                          BlockUseNotice&) const;
    void check_jukebox(const contracts::Command&, std::span<const contracts::TraceRecord>,
                       std::span<const gameplay::Entity>&, std::map<EntityView::Target, gameplay::Entity>&,
                       BlockUseNotice&) const;
    void check_pot_use(const contracts::Command&, std::span<const contracts::TraceRecord>, BlockUseNotice&) const;
    void check_trial_use(const contracts::Command&, std::span<const contracts::TraceRecord>, BlockUseNotice&) const;
    void play_scaffold(const contracts::TraceRecord&, net::Outbox&);
    void play_sign(const contracts::TraceRecord&, net::Outbox&);
    void play_catalyst(const contracts::TraceRecord&, net::Outbox&);
    void play_campfire(const contracts::TraceRecord&, net::Outbox&);
    void play_conduit(const contracts::TraceRecord&, net::Outbox&);
    // Who hears the sound of a block, and its packet; nobody without one.
    std::pair<std::vector<net::ConnId>, net::Bytes> block_sound(const contracts::TraceRecord&, std::int64_t seed, const runtime::Engine&) const;
    void play_note(contracts::DimensionId, contracts::BlockPos, gameplay::BlockState, net::Outbox&);
    void play_trial(const contracts::TraceRecord&, net::Outbox&);
    void play_bulb(const contracts::TraceRecord&, net::Outbox&);
    void play_dried_ghast(const contracts::TraceRecord&, net::Outbox&);
    void play_bell(const contracts::TraceRecord&, net::Outbox&);
    void play_sponge(const contracts::TraceRecord&, net::Outbox&);
    void play_pot(const contracts::TraceRecord&, net::Outbox&);
    void play_hook(const contracts::TraceRecord&, net::Outbox&);
    void jukebox_play(const contracts::TraceRecord&, net::Outbox&);
    void frozen_block_use(const BlockUseNotice&, const runtime::Engine&, net::Outbox&,
                        std::vector<EntityView::BirthUpdate>&);
    struct RocketNotice {
        std::uint64_t admission;
        std::optional<EntityView::Target> target;
        std::optional<std::uint8_t> boost_debit;
    };
    struct GlideNotice {
        contracts::PlayerKey actor;
        contracts::DimensionId dimension;
        bool active;
    };
    struct FrozenAvatarNotice {
        contracts::PlayerKey player;
        gameplay::PlayerInventory inventory;
        std::vector<contracts::TraceRecord> events;
        std::vector<gameplay::Entity> drops;
        std::vector<gameplay::food::Protection> protections;
    };
    void frozen_avatar(const FrozenAvatarNotice&, const runtime::Engine&, const EntityView::Shooter&, net::Outbox&);
    struct TridentNotice {
        std::uint64_t admission;
        contracts::PlayerKey actor;
        std::uint8_t remaining{};
        bool tick{};
        std::optional<contracts::TraceRecord> cue{}, impulse{};
        std::vector<contracts::TraceRecord> impacts{};
    };
    void frozen_trident(const TridentNotice&, const EntityView::Shooter&, net::Outbox&);
    void spin_pose(contracts::PlayerKey, std::uint8_t turns, bool release, net::Outbox&);
    void frozen_contact(const TridentNotice&, const EntityView::Shooter&, net::Outbox&);
    void frozen_vitals(net::Outbox&);
    struct IgniteNotice {
        contracts::PlayerKey player;
        contracts::TraceRecord fuse;
    };
    void creeper_ignition(const IgniteNotice&, net::Outbox&, std::size_t& staged);

    struct MenuNotice {
        std::uint64_t admission{};
        contracts::PlayerKey player{};
        contracts::EntityId open{};
        bool attack{};
        std::vector<contracts::TraceRecord> events;
    };
    struct CartUpdate {
        std::map<std::size_t, std::uint64_t> slots;
        std::optional<gameplay::CartType> kind;
        std::optional<std::pair<std::string, bool>> edit;
        bool primed{};
        bool inventory{};
        std::optional<gameplay::EntityKind> vehicle;
        std::optional<std::uint8_t> paddles;
        std::optional<std::uint8_t> rail_input;
        std::optional<contracts::PlayerBoat> motion;
        std::map<std::uint64_t, std::uint64_t> crossed; // creatures of a boat, and the column each came over
        std::optional<contracts::PlayerMount> ride;
        std::optional<std::uint16_t> rod_boost;
        std::optional<unsigned> pack_width;
        std::optional<std::int64_t> pose;
        bool mount{};
        std::map<contracts::PlayerKey, bool> aboard;
        std::optional<float> damage;
        std::optional<contracts::BlockPos> pos;
    };
    using CartUpdates = std::map<EntityView::Target, CartUpdate>;
    [[nodiscard]] std::optional<gameplay::Entity> cart_image(const runtime::Engine&, EntityView::Target) const;
    void check_cart(const contracts::Command&, const MenuNotice&, std::span<const gameplay::Entity>&,
                    CartUpdates&, std::set<EntityView::Target>&,
                    std::map<EntityView::Target, gameplay::Entity>&) const;
    void check_carts(const runtime::CommandPrefix&, const CartUpdates&) const;
    void mount_event(const contracts::TraceRecord&, const runtime::Engine&, net::Outbox&, std::size_t&);
    void frozen_menu(const MenuNotice&, const runtime::Engine&, net::Outbox&,
                     std::vector<EntityView::BirthUpdate>&, std::size_t&);
    struct RodNotice {
        std::uint64_t admission;
        std::vector<contracts::TraceRecord> events;
    };
    void fishing_sound(const contracts::TraceRecord&, net::Outbox&);
    void fishing_particles(const contracts::TraceRecord& sound, const contracts::TraceRecord& point, net::Outbox&);
    void frozen_rod(const RodNotice&, const EntityView::Shooter&, net::Outbox&,
                    std::vector<EntityView::BirthUpdate>&, std::size_t&);

    struct FishNotice {
        std::uint64_t admission;
        bool survival{};
        std::optional<contracts::TraceRecord> effect;
        std::vector<EntityView::Target> births;
    };
    struct FishChanges {
        std::map<contracts::BlockPos, gameplay::BlockState> blocks;
        std::set<EntityView::Target> captured;
        std::set<std::uint64_t> roots;
    };
    using FrozenNotice = std::variant<AnimalNotice, BundleNotice, CrossbowNotice, RocketNotice, TridentNotice, FishNotice,
                                      GlideNotice, FrozenAvatarNotice, IgniteNotice, RodNotice, MenuNotice, BlockUseNotice>;
    void check_rod(const contracts::PlayerFishing&, std::span<const contracts::TraceRecord>,
                   std::span<const gameplay::Entity>&, std::set<EntityView::Target>&,
                   std::map<EntityView::Target, gameplay::Entity>&) const;
    void check_fish(const contracts::Command&, std::span<const contracts::TraceRecord>,
                    std::span<const gameplay::Entity>&, FishChanges&,
                    std::map<EntityView::Target, gameplay::Entity>&, std::vector<FrozenNotice>&) const;
    void frozen_fish(const FishNotice&, net::Outbox&, std::vector<EntityView::BirthUpdate>&,
                     std::vector<EntityView::BirthUpdate>&);
    struct CommittedPrefix {
        contracts::Tick target{};
        std::uint64_t roots{}, admission{};
        std::size_t records{};
        contracts::TraceRecord last{};
        bool pending{};
        // Nothing but the players' own turns so far: every block and every
        // other entity is as the last world tick left it.
        bool own_turns{true};
        std::map<SlotKey, contracts::ItemStack> slots;
        // Transient effects belong to the next publication only. Store
        // simulation identities and resolve each live audience at delivery.
        std::vector<FrozenNotice> notices;
        std::vector<contracts::TraceRecord> verdicts;
        EntityView::FrozenEntities snapshot;
        std::set<std::uint64_t> spin_roots;
        std::set<std::uint64_t> fish_roots, fishing_roots, block_use_roots;
        std::set<std::uint64_t> avatar_roots;
        std::map<contracts::PlayerKey, gameplay::PlayerInventory> turned;
        std::map<contracts::PlayerKey, gameplay::MerchantSession> trades;
        std::map<contracts::PlayerKey, gameplay::PlayerAvatar> riders;
        runtime::RecipeGrants recipe_grants;
        std::map<contracts::PlayerKey, contracts::Knowledge> journals;
        // Preserve the last write across bucket and placement commands
        // until the next simulation tick makes the column image visible.
        using Cell = std::pair<contracts::DimensionId, contracts::BlockPos>;
        std::map<Cell, runtime::ChangeFeed::Block> blocks;
        std::set<Cell> updates;
        std::map<Cell, contracts::PassiveSpawner> cages;
        std::map<Cell, gameplay::SignRecord> signs;
        std::map<Cell, contracts::Blob> banners;
        std::map<Cell, std::optional<entity::Uuid>> conduits;
        std::map<Cell, contracts::trial::Record> trials;
        std::map<Cell, contracts::editor::Record> editors;
        std::map<Cell, contracts::Brushable> excavations;
        std::map<Cell, std::vector<contracts::ItemStack>> campfires;
        std::map<contracts::PlayerKey, runtime::SpinVitals> spin_vitals;
        std::vector<runtime::ScoreRelease> releases;
        std::size_t releases_sent{};
        std::vector<runtime::ScoreUpdate> scores;
        std::size_t scores_sent{};
        std::vector<runtime::BossUpdate> bossbars;
        std::size_t bars_sent{};
        std::vector<runtime::StorageUpdate> storage;
        std::size_t storage_sent{};
        std::vector<runtime::PlacementUpdate> placements;
        std::size_t placements_sent{};
        std::size_t storage_bytes{};
    };
    std::optional<CommittedPrefix> prefix_;
    // What the checks of a receipt derive from its records.
    struct PrefixImages {
        std::vector<FrozenNotice> notices{};
        std::map<EntityView::Target, gameplay::Entity> spawned{};
        std::set<EntityView::Target> captured{};
        std::set<std::uint64_t> spin_roots{}, fish_roots{}, fishing_roots{}, block_use_roots{}, avatar_roots{};
        std::map<CommittedPrefix::Cell, runtime::ChangeFeed::Block> blocks{};
        std::map<CommittedPrefix::Cell, contracts::PassiveSpawner> cages{};
        std::map<EntityView::Target, EntityView::FrozenContact> contacts{};
        CoatChanges dyes{};
        bool whole{true}; // false when a part of the receipt could not be shown
    };
    [[nodiscard]] PrefixImages check_prefix(std::span<const contracts::Command>, const runtime::CommandPrefix&) const;
    [[nodiscard]] PrefixImages bare_prefix(const runtime::CommandPrefix&) const;
    void store_prefix(std::span<const contracts::Command>, const runtime::CommandPrefix&, PrefixImages);
    [[nodiscard]] std::optional<gameplay::PlayerInventory> inventory_at(const runtime::Engine& engine,
                                                                       contracts::PlayerKey key) const;
    [[nodiscard]] bool published_slot(const Client&, std::size_t index, const contracts::TraceRecord&) const;
    std::optional<contracts::Tick> published_;
    Clock::time_point now_{};
    // What the last command_wound record says about the hurt that follows.
    struct CommandWound {
        contracts::Phase phase{};
        std::uint64_t root{};
        gameplay::Harm type{};
        // The records of one command follow each other.
        [[nodiscard]] bool covers(const contracts::TraceRecord& e) const { return e.key.phase == phase && e.key.root == root; }
        std::optional<protocol::nbt::Tag> attacker{};
        std::optional<contracts::Vec3> origin{}; // of a block's blast
        const gameplay::GameData::PackDamage* own{}; // the type of a pack
    };
    std::optional<CommandWound> command_wound_{};
    // The same by victim, until its death is announced after the events.
    std::map<net::ConnId, CommandWound> named_wounds_{};
    [[nodiscard]] CommandWound wound_of(const runtime::Engine&, const contracts::TraceRecord&) const;
    void read_wounds(const runtime::Engine&);
    std::uint64_t nonce_{};
    // A client picks the variant of a sound with this seed. Its generator
    // gives neighboring seeds the same variant, so the count is scattered.
    class SoundSeed {
    public:
        std::uint64_t operator++(int) noexcept { return server::scatter(count_++); }
        void operator+=(std::uint64_t sounds) noexcept { count_ += sounds; }
        [[nodiscard]] std::uint64_t count() const noexcept { return count_; }

    private:
        std::uint64_t count_{};
    };
    SoundSeed sound_seed_{};
    std::vector<std::pair<contracts::DimensionId, contracts::Vec3>> dusted_{}; // landings that the simulation reported this turn
    std::uint64_t animal_sound_state_{};
};

} // namespace circuit::view
