// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "watchers.hpp"
#include <circuit/gameplay/animal_motion.hpp>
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
               gameplay::BiomeField::Handle biomes = {}, bool stored_biomes = false);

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
    // are committed under a frozen clock. Keep final colors for snapshots
    // and revisit only viewers of animals changed since the last delivery.
    struct FrozenCoats {
        std::map<Target, std::uint8_t> colors;
        std::vector<Target> changed;
    };
    void publish(const runtime::Engine& engine, net::Outbox& out, const Blocks& blocks = {},
                 const std::function<void()>& events = {}, bool paused_after_tick = false,
                 const Shooter& shooter = {}, const FrozenCoats* coats = nullptr);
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
    };
    void splash_effect(Target target, contracts::Tick due);
    void defer_fire_flag(Target target, contracts::Tick tick, bool previously_burning);
    void finish_shot(Target target, net::Outbox& out) const;
    void burst_throw(Target target, net::Outbox& out, std::size_t& staged) const;
    void fade_shot(Target target, net::Outbox& out, std::size_t& staged);
    void finish_births(std::vector<BirthUpdate>& updates, net::Outbox& out);
    // A load or a returning viewer receives a complete current snapshot.
    void announce(contracts::DimensionId dimension, const gameplay::Entity& entity, net::Outbox& out,
                  bool born = true, std::vector<BirthUpdate>* family = nullptr, const gameplay::Entity* reward = nullptr,
                  const Shooter& shooter = {}, float first_head = 0);
    // Drop all references now. Return the collector's old network ID
    // for later publication only if the item was still visible.
    using Removal = std::pair<net::ConnId, std::int32_t>;
    [[nodiscard]] std::optional<Removal> retire(Target target, net::Outbox& out, std::optional<net::ConnId> deferred);
    void stack(Target target, std::uint64_t packed, net::Outbox& out);
    void animal_event(Target target, net::Outbox& out, std::size_t& staged, std::int8_t status,
                      std::optional<std::int32_t> damage_type = {}) const;
    void animal_animation(Target, std::uint8_t animation, net::Outbox&) const;
    void animal_hit(Target, const contracts::TraceRecord* direct, contracts::Tick, bool guarded, std::int32_t type,
                    const Shooter&, net::Outbox&, std::size_t& staged,
                    std::optional<contracts::Vec3> melee_velocity = {}, bool thrown = false);
    void dye_sound(Target target, std::optional<net::ConnId> dyer, std::int64_t seed,
                   net::Outbox& out, std::size_t& staged) const;
    void love_started(Target target, net::Outbox& out, std::size_t& staged) const {
        animal_event(target, out, staged, 18);
    }

    // Look up only currently visible non-player entities. A subsequent
    // interaction still needs the game's reach and permission checks.
    [[nodiscard]] std::optional<Target> resolve(net::ConnId id, std::int32_t network_id) const;
    [[nodiscard]] std::optional<std::int32_t> network_id(net::ConnId id, Target target) const;

private:
    enum class AnimalState : std::uint8_t { none, awaiting_speed, current };
    // Track velocities only for visible animals that move under gravity or walk.
    struct Walk {
        contracts::Vec3 sent{};
        float yaw{}, head{}, pitch{};
        contracts::Tick tick{};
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
        std::int32_t count{};
        std::uint8_t flags{};
        bool ambient{}, direct{}, fresh{}, hit{}, thrown{}, refresh_effects{};
        void track_effects(const std::vector<gameplay::effects::Effect>&, bool fire, server::Wire::PlayerData&);
    };
    struct Flight;
    struct Candidate {
        std::int32_t number{};
        float animal_health{};
        contracts::Vec3 position{};
        contracts::ItemStack stack{};
        std::int32_t value{};
        bool visible{}, grounded{};
        std::uint8_t coat{};
        AnimalState animal{};
        std::unique_ptr<Wound> wound{};
        std::unique_ptr<Walk> walk{};
        std::unique_ptr<Flight> flight{};
    };
    struct Observer {
        net::ConnId id;
        Camera camera;
        std::uint32_t next;
        bool moved{};
        std::uint8_t held_item_distance{};
        std::map<contracts::EntityId, Candidate> candidates{};
        std::map<std::int32_t, contracts::EntityId> visible{};
    };
    using Slot = std::pair<std::uint16_t, std::uint32_t>;
    static Slot slot(net::ConnId id) { return {id.reactor, id.slot}; }

    [[nodiscard]] bool in_range(const Camera& camera, const gameplay::Entity& entity) const;
    void unsubscribe(net::ConnId id, Target target);
    void clear(Observer& observer);
    std::int32_t number_for(Observer& observer, Target target);
    void display_endermite(Observer&, Candidate&, const gameplay::Entity&, net::Outbox&, bool, std::vector<BirthUpdate>*);
    void display(Observer& observer, Candidate& candidate, const gameplay::Entity& entity,
                 net::Outbox& out, bool born = false, const contracts::Vec3* mate = nullptr,
                 std::vector<BirthUpdate>* family = nullptr, bool defer_updates = false,
                 const Shooter& shooter = {}, float first_head = 0);

    // A tracked shot has one update interval shared by all viewers. Keep
    // each viewer's last transmitted velocity and flags separately.
    struct Flight {
        contracts::Vec3 velocity{};
        float yaw{}, pitch{};
        bool burning{}, critical{}, stuck{};
        std::optional<std::int32_t> color{};
    };
    void display_arrow(Observer& observer, Candidate& candidate, const gameplay::Entity& entity,
                       net::Outbox& out, bool born, const Shooter& shooter);
    // A thrown item shares its previous completed movement across viewers.
    // A viewer joining mid-flight starts at the current position instead.
    struct ThrownItemView {
        contracts::Vec3 position, velocity;
        float yaw{}, pitch{};
        bool grounded{};
        std::uint64_t start{};
    };
    std::map<Target, ThrownItemView> throws_;
    void display_throw(Observer&, Candidate&, const gameplay::Entity&, const gameplay::SnowballThrow&,
                       net::Outbox&, bool born, std::vector<BirthUpdate>*, const Shooter&);
    void move_throws(net::Outbox&);
    void forget_projectile(Target target);
    static constexpr std::size_t arrow_interval = 20;
    std::map<Target, std::uint64_t> arrow_starts_;
    std::array<std::set<Target>, arrow_interval> arrow_updates_;
    std::uint64_t publication_{};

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
    };
    struct InitialSpeed {
        net::ConnId viewer;
        Target target;
        std::int32_t number;
        float speed;
    };

    ChunkWatchers chunks_;
    server::Wire wire_;
    const protocol::ContentTables& tables_;
    const evidence::ContentMapping& mapping_;
    std::optional<server::BlockPalette> falling_blocks_;
    std::uint32_t first_, shared_last_{};
    bool item_tracking_limits_, portal_view_;
    std::map<Target, std::int32_t> shared_numbers_;
    std::map<Slot, Observer> observers_;
    // Also track out-of-range candidates in sent columns. A camera change
    // can reveal them even with no engine changes and no new chunk data.
    std::map<Target, std::set<net::ConnId>> subscribers_;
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
