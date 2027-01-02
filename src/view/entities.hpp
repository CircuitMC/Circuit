// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "watchers.hpp"
#include "farm_heads.hpp"
#include "footsteps.hpp"
#include "trail.hpp"
#include <circuit/gameplay/animal_motion.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/trident.hpp>
#include <array>
#include <memory>

namespace circuit::view {

// One simulation-thread view of a world, recreated on restore. Legacy
// sessions reserve positive IDs below first_entity and number other
// actors per connection. Persistent players share one sequence with all
// actors, so observers agree on each living entity's network ID.
class EntityView {
public:
    using Target = std::pair<contracts::DimensionId, contracts::EntityId>;

    EntityView(const contracts::VersionBundle& bundle, std::int32_t first_entity,
               std::size_t soft_limit = std::numeric_limits<std::size_t>::max(),
               const std::vector<server::RegistryEntries>* standard = nullptr,
               ChunkProjection projection = ChunkProjection::current,
               std::string_view flat_biome = default_flat_biome, bool void_preset = false,
               gameplay::BiomeField::Handle biomes = {}, bool stored_biomes = false,
               const gameplay::GameData* data = nullptr);

    void game_data(const gameplay::GameData* data) noexcept { data_ = data; }
    // Percentage of each kind's range. Set before the first observer joins.
    void broadcast_range(std::int32_t percent) { range_percent_ = percent; }

    // The configured cap is a horizontal radius in blocks. Items in
    // current player worlds also respect the effective view radius.
    // The containing column must also have been sent to this connection.
    struct Camera {
        contracts::DimensionId dimension;
        contracts::Vec3 position;
        std::uint8_t view_distance;
        std::uint32_t tracking_distance;
        bool operator==(const Camera&) const = default;
    };
    // A login can stage the center before its first position correction.
    bool join(std::shared_ptr<net::Peer> peer, Camera camera, net::Outbox* initial = nullptr,
              net::RegistryLayout layout = net::RegistryLayout::standard);
    // A teleport to the same position also refreshes item tracking.
    void move(net::ConnId id, Camera camera);
    void send_center(net::ConnId id, net::Outbox& out) { chunks_.send_center(id, out); }
    void resend_chunks(net::ConnId id) { chunks_.resend(id); }
    void pace_chunks() { chunks_.pace(); }
    void received_chunks(net::ConnId id, float rate) { chunks_.received(id, rate); }
    void resend_chunk(net::ConnId id, contracts::ChunkKey key) { chunks_.resend(id, key); }
    // Hides everything this client was shown. The next pass over the
    // observers introduces what is in range again.
    void refresh(net::ConnId id, net::Outbox& out);
    // Decides whether an entity that cannot be shown is left out for now.
    using Fault = std::function<bool(const std::exception&, net::ConnId, const gameplay::Entity&)>;
    void recover(Fault fault) { fault_ = std::move(fault); }
    void tolerate(const server::Tolerance& tolerance) {
        wire_.tolerate(tolerance);
        chunks_.tolerate(tolerance);
    }
    void leave(net::ConnId id);

    // Includes chunk publication. Call after every tick, also when paused
    // for camera changes and unfinished batches. The caller owns the flush.
    // Blocks follow the chunk batches. The next tick's orb values precede
    // pickup events, including when the orb disappears in that tick.
    using Blocks = std::function<void(const ChunkWatchers::Changes&)>;
    // Owner identities outlive player numbers. Resolve only during
    // publication, after the current player visibility pass.
    using Shooter = std::function<std::optional<std::int32_t>(net::ConnId, contracts::PlayerKey)>;
    // The public engine still reflects the preceding tick while commands
    // are committed under a frozen clock. Keep the latest coats and
    // newborn entity images so a later subscriber sees the same objects.
    struct FrozenContact {
        float health{};
        contracts::Vec3 velocity{};
    };
    struct FrozenEntities {
        std::map<Target, gameplay::Entity> spawned;
        std::set<Target> captured;
        std::set<Target> ignited;
        std::map<Target, gameplay::Entity> carts;
        std::map<Target, std::uint8_t> colors;
        std::map<Target, FrozenContact> contacts;
        std::vector<Target> changed;
    };
    // The next publication belongs to the same turn of the server as the last
    // one. It tells what changed meanwhile, nobody's turn comes twice.
    void continue_turn() noexcept { again_next_ = true; }
    void publish(const runtime::Engine& engine, net::Outbox& out, const Blocks& blocks = {},
                 const std::function<void()>& events = {}, bool paused_after_tick = false,
                 const Shooter& shooter = {}, const FrozenEntities* frozen = nullptr);
    [[nodiscard]] const ChunkWatchers& columns() const { return chunks_; }
    [[nodiscard]] std::vector<contracts::EntityId> visible(net::ConnId id) const;
    std::int32_t allocate(net::ConnId id);
    // Call before joining the first persistent player, then once per join.
    std::int32_t allocate_shared();
    // Birth bundles precede the initial movement and repeated metadata.
    struct BirthUpdate {
        Target target;
        net::ConnId viewer;
        std::int32_t number;
        bool grounded;
        protocol::Bytes metadata;
        bool hatch{};
        protocol::Bytes attributes{};
        std::array<std::int16_t, 3> offset{};
        bool metadata_only{};
    };
    struct ShotUpdate {
        Target target;
        std::vector<BirthUpdate> rockets{};
    };
    void splash_effect(Target target, contracts::Tick due);
    void defer_fire_flag(Target target, contracts::Tick tick, bool previously_burning);
    void finish_shot(Target target, net::Outbox& out) const;
    void fishing_motion(std::span<const contracts::TraceRecord>, net::Outbox&, std::size_t& staged);
    void cart_hit(Target, float, net::Outbox&, std::size_t& staged);
    void cart_primed(Target, net::Outbox&, std::size_t& staged) const;
    void burst_throw(Target target, net::Outbox& out, std::size_t& staged, std::int8_t status = 3) const;
    void fade_shot(Target target, net::Outbox& out, std::size_t& staged);
    // Called when a body that somebody watches comes into water, or a step of
    // it is due. True when it took the step.
    using Hear = std::function<bool(const runtime::Engine&, contracts::DimensionId, const gameplay::Entity&,
                                    const footsteps::Gait::Turn&, net::Outbox&)>;
    void hear(Hear hear) { hear_ = std::move(hear); }
    // How a body fell until the turn before, if anybody watches it.
    [[nodiscard]] const footsteps::Gait* gait(Target target) const {
        const auto it = gaits_.find(target);
        return it == gaits_.end() ? nullptr : &it->second;
    }
    void finish_births(std::vector<BirthUpdate>& updates, net::Outbox& out);
    // Conversion inherits one frame of the old burn flag. The new
    // entity starts with a clear fire timer, including on disk.
    struct Conversion { bool burning{}; };
    // A load or a returning viewer receives a complete current snapshot.
    void announce(contracts::DimensionId dimension, const gameplay::Entity& entity, net::Outbox& out,
                  bool born = true, std::vector<BirthUpdate>* family = nullptr, const gameplay::Entity* reward = nullptr,
                  const Shooter& shooter = {}, std::optional<float> offspring_head = {},
                  std::optional<Conversion> conversion = {});
    // Drop all references now. Return the collector's old network ID
    // for later publication only if the item was still visible.
    using Removal = std::pair<net::ConnId, std::int32_t>;
    [[nodiscard]] std::optional<Removal> retire(Target target, net::Outbox& out, std::optional<net::ConnId> deferred);
    void stack(Target target, std::uint64_t packed, net::Outbox& out, bool told = true);
    // Preserve only the retiring crystal's viewer-specific network IDs
    // until the matching explosion packet closes the synchronous blast.
    void begin_crystal(const contracts::TraceRecord& source);
    [[nodiscard]] bool crystal_source(const contracts::TraceRecord& source) const;
    [[nodiscard]] int crystal_number(net::ConnId id) const;
    void finish_crystal() { crystal_.reset(); }
    // Primed TNT leaves its viewers before the wounds that name it.
    void spend(Target target);
    [[nodiscard]] std::int32_t blast_number(net::ConnId id, Target target) const;
    [[nodiscard]] entity::Uuid creeper_identity(net::ConnId, Target) const;
    void ignite_creeper(Target, net::Outbox&, std::size_t& staged);
    void animal_event(Target target, net::Outbox& out, std::size_t& staged, std::int8_t status,
                      std::optional<std::int32_t> damage_type = {}) const;
    void animal_animation(Target, std::uint8_t animation, net::Outbox&) const;
    [[nodiscard]] float fish_height(net::ConnId, Target, contracts::FishSpecies) const;
    void animal_hit(Target, const contracts::TraceRecord* direct, contracts::Tick, bool guarded, std::int32_t type,
                    const Shooter&, net::Outbox&, std::size_t& staged,
                    std::optional<contracts::Vec3> melee_velocity = {}, bool thrown = false,
                    std::optional<contracts::Vec3> origin = {});
    void dye_sound(Target target, std::optional<net::ConnId> dyer, std::int64_t seed,
                   net::Outbox& out, std::size_t& staged) const;
    void love_started(Target target, net::Outbox& out, std::size_t& staged) const {
        animal_event(target, out, staged, 18);
    }

    // Look up only currently visible non-player entities. A subsequent
    // interaction still needs the game's reach and permission checks.
    [[nodiscard]] std::optional<contracts::BlockPos> knot(net::ConnId viewer, std::int32_t number) const;
    [[nodiscard]] bool obstructs_brush(net::ConnId, const runtime::Engine&, contracts::Vec3 origin,
                                       contracts::Vec3 delta) const;
    [[nodiscard]] bool holding_lead(net::ConnId, contracts::PlayerKey) const;
    [[nodiscard]] std::optional<Target> resolve(net::ConnId id, std::int32_t network_id) const;
    // Visit visible filled frames once per audience member, without a
    // second scan over mobs, dropped items or loaded columns.
    using FrameVisitor = std::function<void(net::ConnId, Target, contracts::BlockPos, contracts::Direction,
                                            const contracts::ItemStack&)>;
    void map_frames(const FrameVisitor&) const;

    struct Transmitter {
        protocol::Uuid uuid{};
        std::string holder;
        contracts::Vec3 position{};
        contracts::LocatorSettings settings{};
        std::uint64_t revision{};
    };
    void watch_transmitters(const runtime::Engine&, bool active);
    void refresh_transmitter(Target, std::uint64_t admission);
    [[nodiscard]] const auto& transmitters() const { return transmitters_.value(); }
    [[nodiscard]] std::optional<std::pair<Target, std::uint8_t>>
        resolve_dragon(net::ConnId id, std::int32_t network_id) const;
    [[nodiscard]] std::optional<std::int32_t> network_id(net::ConnId id, Target target) const;

private:
    void update_transmitter(Target, const gameplay::Entity*);
    std::optional<std::map<Target, Transmitter>> transmitters_;
    enum class AnimalState : std::uint8_t { none, awaiting_speed, loaded_speed, current };
    struct PetDisplay {
        std::optional<contracts::PlayerKey> owner{};
        std::uint8_t collar{14}, variant{1}, flags{}, motion{};
        bool kitten{};
    };
    struct VillageDisplay {
        contracts::VillagerData data{};
        std::optional<contracts::BlockPos> bed{};
        std::uint8_t refusal{};
        bool child{}, curing{};
    };
    // Track velocities only for visible animals that move under gravity or walk.
    struct GearDisplay {
        server::Wire::EquippedData metadata{};
        std::array<contracts::ItemStack, contracts::gear_size> slots{};
    };
    struct Walk {
        contracts::Vec3 sent{};
        float yaw{}, head{}, pitch{};
        contracts::Tick tick{};
        gameplay::UndeadLoadout gear{};
        std::uint8_t mob_flags{}, using_item{}, fish_size{};
        std::int8_t swell_direction{-1};
        bool creeper{}, powered{}, ignited{}, climbing{};
        std::uint32_t carried{};
        bool stared{};
        std::uint8_t mob_pose{}, warden_anger{};
        bool charging{};
        gameplay::WitchDrink drink{};
        std::unique_ptr<PetDisplay> pet{};
        std::unique_ptr<VillageDisplay> village{};
        std::unique_ptr<GearDisplay> equipped{};
        bool gear_active{}, converting{}, sheared{}, angry_speed{}, flash_on_first_turn{};
        entity::Uuid identity{};
    };
    // Only wounded animals or animals with ongoing effects need this
    // presentation state. The equipment, timers and health remain authoritative.
    struct Wound {
        contracts::Vec3 sent{};
        std::optional<contracts::Vec3> melee_velocity{};
        // Only occupied between ordered delivery and the same publication's
        // movement pass when a sibling projectile hits a newly hatched chick.
        std::unique_ptr<protocol::Bytes> hatch_repeat{};
        std::vector<gameplay::effects::Particle> particles;
        gameplay::AnimalMotionEffects motion{};
        std::uint32_t motion_tick{};
        std::int32_t frozen{};
        std::int32_t count{};
        std::uint8_t flags{};
        bool ambient{}, direct{}, fresh{}, hit{}, thrown{}, refresh_effects{};
        void track_effects(const std::vector<gameplay::effects::Effect>&, bool fire, server::Wire::PlayerData&,
                           bool glowing = false);
    };
    struct Flight;
    struct DragonImage {
        contracts::Vec3 velocity;
        float yaw{}, pitch{};
        gameplay::DragonPhase phase{};
        bool dying{}, silent{}, disabled{};
        entity::Uuid identity{};
    };
    struct Candidate {
        entity::Uuid identity{};
        std::int32_t number{};
        float animal_health{};
        std::uint16_t pig_boost{};
        contracts::Vec3 position{};
        contracts::ItemStack stack{};
        std::int32_t value{};
        bool visible{}, grounded{}, cloud_waiting{};
        std::int32_t air{gameplay::damage::max_air};
        std::uint8_t coat{}, extras{};
        AnimalState animal{};
        std::unique_ptr<gameplay::AnimalName> name{};
        std::unique_ptr<Wound> wound{};
        std::unique_ptr<Walk> walk{};
        std::unique_ptr<Flight> flight{};
        std::unique_ptr<gameplay::CrystalPayload> crystal{};
        std::unique_ptr<DragonImage> dragon{};
    };
    struct Mount {
        std::vector<gameplay::BoatSeat> seats{};
        std::vector<std::int32_t> sent{};
    };
    struct Link {
        entity::Uuid holder{};
        std::optional<contracts::BlockPos> fence{};
        contracts::EntityId resolved{};
        std::int32_t sent{};
        bool large{};
    };
    struct WitherBar {
        protocol::Uuid key{};
        float progress{};
        contracts::ComponentPatch title{};
    };
    struct Observer {
        net::ConnId id;
        Camera camera;
        std::uint32_t next;
        bool moved{};
        std::uint8_t held_item_distance{};
        std::map<contracts::EntityId, Candidate> candidates{};
        std::map<std::int32_t, contracts::EntityId> visible{};
        std::map<contracts::EntityId, Mount> mounts{};
        std::set<contracts::EntityId> seated{}; // the creatures on them, which are not told of moves
        std::map<Target, WitherBar> withers{};
        std::map<contracts::EntityId, Link> links{};
        // What the client was last told of creatures with attributes of their own.
        std::map<contracts::EntityId, std::vector<contracts::SavedAttribute>> attributes{};
        std::map<contracts::BlockPos, std::int32_t> knots{};
        std::set<contracts::EntityId> quad{};
        // Entities left out after a fault, with the publication to try again.
        std::map<contracts::EntityId, std::uint64_t> refused{};
        // Component bytes shown lately, and entities that wait for room.
        std::size_t shown{};
        std::set<contracts::EntityId> waiting{};
    };
    void hide(Observer&, Candidate&, net::Outbox&);
    // Whether the viewer has room for the item data of an entity now. If not,
    // the entity is tried again in a later turn.
    [[nodiscard]] bool may_show(Observer&, const Candidate&, const gameplay::Entity&) const;
    Fault fault_{};
    void listen(const runtime::Engine&, Target, const gameplay::Entity&, net::Outbox&);
    std::map<Target, footsteps::Gait> gaits_{};
    Hear hear_{};
    using Slot = std::pair<std::uint16_t, std::uint32_t>;
    static Slot slot(net::ConnId id) { return {id.reactor, id.slot}; }

    [[nodiscard]] bool in_range(const Camera& camera, const gameplay::Entity& entity) const;
    void unsubscribe(net::ConnId id, Target target);
    void clear(Observer& observer);
    using Lookup = std::function<const std::optional<gameplay::Entity>&(Target)>;
    void leashes(Observer&, net::Outbox&, const Shooter&, const Lookup&);
    std::int32_t number_for(Observer& observer, Target target, unsigned parts = 0);
    [[nodiscard]] static std::int32_t projectile_owner(const Observer&, entity::Uuid, contracts::PlayerKey, const Shooter&);
    void own_attributes(Observer&, std::int32_t number, const gameplay::Entity&, net::Outbox&, bool appeared);
    void undead_gear(net::ConnId, int number, Walk&, const gameplay::Entity&, net::Outbox&, bool initial);
    void equipped_gear(net::ConnId, int number, Walk&, const gameplay::Entity&, net::Outbox&,
                       const server::Wire::EquippedData&);
    void display_cart(Observer&, Candidate&, const gameplay::Entity&, net::Outbox&,
                      std::span<const gameplay::CartStep>, bool summoned, std::vector<BirthUpdate>*);
    void display_boat(Observer&, Candidate&, const gameplay::Entity&, net::Outbox&, bool summoned,
                      std::vector<BirthUpdate>*);
    void passengers(Observer&, net::Outbox&, const Shooter&) const;
    void display_crystal(Observer&, Candidate&, const gameplay::Entity&, net::Outbox&, bool, std::vector<BirthUpdate>*);
    void display_dragon(Observer&, Candidate&, const gameplay::Entity&, net::Outbox&, bool, std::vector<BirthUpdate>*);
    void display_fireball(Observer&, Candidate&, const gameplay::Entity&, net::Outbox&, bool,
                          std::vector<BirthUpdate>*, const Shooter&);
    void display_cloud(Observer&, Candidate&, const gameplay::Entity&, net::Outbox&, bool, std::vector<BirthUpdate>*);
    void wither_bar(Observer&, const gameplay::Entity&, net::Outbox&);
    void display_living(Observer&, Candidate&, const gameplay::Entity&, net::Outbox&, bool, std::vector<BirthUpdate>*,
                         std::optional<Conversion> = {}, const Shooter& = {});
    void show_extras(net::ConnId, Candidate&, const gameplay::Entity&, net::Outbox&);
    void display(Observer& observer, Candidate& candidate, const gameplay::Entity& entity,
                 net::Outbox& out, bool born = false, const contracts::Vec3* mate = nullptr,
                 std::vector<BirthUpdate>* family = nullptr, bool defer_updates = false,
                 const Shooter& shooter = {}, std::optional<float> offspring_head = {},
                 std::span<const gameplay::CartStep> path = {});

    // A tracked shot has one update interval shared by all viewers. Keep
    // each viewer's last transmitted velocity and flags separately.
    struct Flight {
        contracts::Vec3 velocity{};
        float yaw{}, pitch{};
        bool burning{}, critical{}, stuck{};
        std::optional<std::int32_t> color{};
        std::uint8_t pierce{}, loyalty{}, paddles{};
        bool returning{}, glint{}, biting{}, cart_reversed{}, cart_lit{}, begun{};
        std::uint64_t born{};
        contracts::CommandRecord program{};
    };
    struct DrawRelease {
        net::ConnId viewer;
        Target target;
        std::int32_t number;
    };
    std::vector<DrawRelease> releases_;
    void finish_shot(net::ConnId, const Candidate&, net::Outbox&) const;
    void shot_motion(net::ConnId, Candidate&, const gameplay::Entity&, float yaw, float pitch, net::Outbox&) const;
    void display_line(Observer&, Candidate&, const gameplay::Entity&, net::Outbox&, bool, const Shooter&);
    void display_trident(Observer&, Candidate&, const gameplay::Entity&, net::Outbox&, bool, const Shooter&);
    void display_arrow(Observer& observer, Candidate& candidate, const gameplay::Entity& entity,
                       net::Outbox& out, bool born, const Shooter& shooter);
    // A thrown item shares its previous completed movement across viewers.
    // A viewer joining mid-flight starts at the current position instead.
    std::set<Target> throws_;
    template<class Projectile>
    void display_throw(Observer&, Candidate&, const gameplay::Entity&, const Projectile&,
                       net::Outbox&, bool born, std::vector<BirthUpdate>*, const Shooter&);
    void forget_projectile(Target target);
    // Loose items, orbs, lit TNT and displays. All their viewers share one
    // trail, so a packet is encoded once for a crowd.
    struct Track {
        Trail trail;
        Trail::Pose pose;
        entity::Uuid identity;
        contracts::Vec3 told{}; // the last velocity the viewers got
        std::uint64_t start, shown; // publications: turns are counted from the first one
        unsigned interval;
        bool stirred{}; // waits in stirred_ for its turn
        bool urgent{};  // and does so no longer
    };
    std::map<Target, Track> tracks_;
    std::vector<Target> stirred_;
    // Takes note of the present place. None for kinds with an own display.
    Track* follow(Target, const gameplay::Entity&, bool born = false);
    void tell_tracks(net::Outbox&);
    // Creatures, boats, minecarts and eyes of ender are told of their moves
    // in turns that all viewers share (seen/walkers). The first one is a
    // tick after the body appeared. A change of data does not wait for it.
    // A new body has made its first step when this view shows it, which
    // official servers tell in the second tick after the appearance.
    static constexpr std::uint64_t first_step = 2;
    struct Beat {
        entity::Uuid identity;
        contracts::Vec3 at;            // the place the viewers know
        std::uint64_t start, told;     // publications
        std::uint64_t full;            // of the last full position
        unsigned interval, extra{};    // updates out of turn since then
        std::uint64_t checked{}, waits{};
        bool whole{};                  // the full position is due now
    };
    struct Turn {
        bool told{true}, regular{true}; // send moves now; also those of the head
        bool rest{}, full{};            // even a move by nothing; the whole position
        Beat* beat{};
    };
    std::map<Target, Beat> beats_;
    std::array<std::set<Target>, 60> rests_;
    std::map<std::uint64_t, std::vector<Target>> waiting_;
    Turn take_turn(const Observer&, const gameplay::Entity&, unsigned interval, bool urgent, bool born = false);
    void told(const Turn&, contracts::Vec3 at, bool full);
    // Where a new viewer sees a body: where the others know it to be.
    contracts::Vec3 known_place(const Turn&, contracts::Vec3 present);
    void seat(Observer&, const gameplay::Entity& carrier);
    void roll(const Observer&, Candidate&, const gameplay::Entity&, const Turn&, float yaw, float pitch, net::Outbox&);
    // How a body got from the place that a viewer knows to the present one.
    struct Place {
        contracts::Vec3 at;
        float yaw{}, pitch{};
        bool grounded{};
    };
    void move_throw(net::ConnId, Candidate&, const Place& now, contracts::Vec3 velocity, const Turn&, net::Outbox&);
    protocol::Bytes travel(const Turn&, Candidate&, float yaw, float pitch, const Place& now, contracts::Vec3 velocity,
                           bool seated = false);
    static constexpr std::size_t arrow_interval = 20;
    static constexpr unsigned bobber_interval = 5;
    std::map<Target, std::uint64_t> arrow_starts_;
    std::array<std::set<Target>, arrow_interval> arrow_updates_;
    std::uint64_t publication_{60}; // the turns; a multiple of all intervals, so that older starts exist
    bool again_{}, again_next_{};

    // Hold a committed change for at most one viewer update. The
    // primary packet can be metadata or a movement. An optional
    // precursor precedes it, and a wound can bracket both with motion.
    struct AnimalUpdate {
        net::ConnId viewer;
        Target target;
        std::int32_t number;
        protocol::Bytes primary;
        protocol::Bytes motion{}, precursor{};
        bool lead_motion{true};
        protocol::Bytes attributes{};
    };
    struct InitialSpeed {
        net::ConnId viewer;
        Target target;
        std::int32_t number;
        double speed;
    };

    ChunkWatchers chunks_;
    server::Wire wire_;
    const protocol::ContentTables& tables_;
    const evidence::ContentMapping& mapping_;
    std::optional<server::BlockPalette> falling_blocks_;
    std::uint32_t first_, shared_last_{};
    bool item_tracking_limits_, portal_view_;
    std::int32_t range_percent_{100};
    const gameplay::GameData* data_;
    struct CrystalBlast {
        contracts::TraceRecord origin;
        std::map<net::ConnId, std::int32_t> viewers{};
    };
    std::optional<CrystalBlast> crystal_{};
    std::pair<Target, std::map<net::ConnId, std::int32_t>> spent_{}; // the last TNT that went off
    std::map<Target, std::int32_t> shared_numbers_;
    std::map<Slot, Observer> observers_;
    // Also track out-of-range candidates in sent columns. A camera change
    // can reveal them even with no engine changes and no new chunk data.
    std::map<Target, std::set<net::ConnId>> subscribers_;
    // The heads of farm animals with nothing to do, the same for all viewers.
    std::map<Target, FarmHead> heads_;
    const FarmHead& farm_head(Target, const gameplay::Entity&);
    std::map<Target, std::pair<contracts::BlockPos, contracts::Direction>> frames_;
    std::map<Target, std::int32_t> pending_orb_values_;
    struct Embedded {
        std::int32_t count{};
        contracts::Tick started{}, due{};
    };
    std::map<Target, Embedded> embedded_;
    std::set<std::pair<contracts::Tick, Target>> expiry_;
    std::vector<InitialSpeed> initial_speeds_;
    std::vector<AnimalUpdate> animal_updates_;
    std::map<Target, contracts::Tick> splash_updates_;
    struct FireUpdate { contracts::Tick tick; bool previous; };
    std::map<Target, FireUpdate> fire_updates_;
    std::optional<contracts::Tick> published_;
};

} // namespace circuit::view
