// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_tags.hpp"
#include "anvil_player_body.hpp"
#include "anvil_locator.hpp"
#include "anvil_player_effects.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <set>
#include <string_view>
#include <utility>

namespace circuit::server::anvil::players {
namespace {
using protocol::nbt::Tag;
using Type = protocol::nbt::TagType;
using contracts::DimensionId;
using contracts::PlayerKey;
using contracts::Vec3;
using contracts::BlockPos;
using Inventory = gameplay::PlayerInventory;

struct Invalid { std::string reason; };

// Count every accepted key, with an independent budget on each compound.
// Unknown fields cannot silently vanish, even under block substitution.
class Fields {
    const Tag& value_;
    std::set<std::string_view> seen_;
    std::string path_;
public:
    Fields(const Tag& value, std::string path) : value_(value), path_(std::move(path)) {
        if (value.type() != Type::compound || value.keys().size() > 96) throw Invalid{"invalid " + path_ + " compound"};
    }
    [[noreturn]] void fail(std::string_view key) const {
        throw Invalid{"missing or invalid " + path_ + "." + std::string(key)};
    }
    bool has(std::string_view key) const { return value_.find(key) != nullptr; }
    const Tag& get(std::string_view key, Type type) {
        const auto* t = value_.find(key);
        if (!t || t->type() != type || !seen_.insert(key).second) fail(key);
        return *t;
    }
    void finish() const {
        for (const auto& key : value_.keys())
            if (!seen_.contains(key)) throw Invalid{"unsupported " + path_ + "." + key};
    }
    std::int32_t integer(std::string_view key, Type type = Type::int_) {
        return static_cast<std::int32_t>(get(key, type).integer());
    }
    template<class T> T number(std::string_view key, Type type = Type::int_) {
        const auto n = integer(key, type);
        if (!std::in_range<T>(n)) fail(key);
        return static_cast<T>(n);
    }
    bool flag(std::string_view key) {
        const auto n = integer(key, Type::byte_);
        if (n != 0 && n != 1) fail(key);
        return n != 0;
    }
    float real(std::string_view key) {
        const auto x = static_cast<float>(get(key, Type::float_).real());
        if (!std::isfinite(x)) fail(key);
        return x;
    }
    DimensionId dimension(std::string_view key) {
        const auto id = contracts::dimension_by_name(get(key, Type::string).text());
        if (!id) fail(key);
        return *id;
    }
    BlockPos pos(std::string_view key) {
        const auto& data = get(key, Type::int_array).array();
        if (data.size() != 3) fail(key);
        return {static_cast<std::int32_t>(data[0]), static_cast<std::int32_t>(data[1]), static_cast<std::int32_t>(data[2])};
    }
    Vec3 vector(std::string_view key) {
        const auto& list = get(key, Type::list);
        if (list.element() != Type::double_ || list.items().size() != 3) fail(key);
        const auto& v = list.items();
        Vec3 point{v[0].real(), v[1].real(), v[2].real()};
        if (!contracts::finite(point)) fail(key);
        return point;
    }
    PlayerKey identity(std::string_view key) {
        const auto& words = get(key, Type::int_array).array();
        if (words.size() != 4) fail(key);
        const auto pair = [&](unsigned i) {
            return (std::uint64_t{std::uint32_t(words[i])} << 32) | std::uint32_t(words[i + 1]);
        };
        PlayerKey id{pair(0), pair(2)};
        if (id == PlayerKey{}) fail(key);
        return id;
    }
};

Tag identity(PlayerKey key) {
    const auto word = [](std::uint64_t v) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(v)); };
    return Tag::int_array({word(key.hi >> 32), word(key.hi), word(key.lo >> 32), word(key.lo)});
}
Tag vector(Vec3 v) {
    auto values = Tag::list(Type::double_);
    for (double n : {v.x, v.y, v.z}) values.push(Tag::double_(n));
    return values;
}
Tag position(BlockPos v) { return Tag::int_array({v.x, v.y, v.z}); }
Tag dimension(DimensionId id) { return Tag::string(std::string(contracts::dimension_name(id))); }

Tag abilities(const Inventory& inv) {
    const auto mode = inv.avatar->game_mode;
    auto data = Tag::compound();
    data.set("flying", Tag::boolean(mode == 3 || inv.profile.flying));
    data.set("flySpeed", Tag::float_(.05f));
    data.set("walkSpeed", Tag::float_(.1f));
    data.set("mayfly", Tag::boolean(mode == 1 || mode == 3));
    data.set("instabuild", Tag::boolean(mode == 1));
    data.set("mayBuild", Tag::boolean(mode < 2));
    data.set("invulnerable", Tag::boolean(mode == 1 || mode == 3));
    return data;
}

void read_places(Fields& f, Inventory& inv, bool modern) {
    auto& a = *inv.avatar;
    a.dimension = f.dimension("Dimension");
    a.position = f.vector("Pos");
    const auto& facing = f.get("Rotation", Type::list);
    if (facing.element() != Type::float_ || facing.items().size() != 2) f.fail("Rotation");
    a.yaw = static_cast<float>(facing.items()[0].real());
    a.pitch = static_cast<float>(facing.items()[1].real());
    a.on_ground = f.flag("OnGround");
    a.fall_distance = modern ? f.get("fall_distance", Type::double_).real() : f.real("FallDistance");
    a.portal.cooldown = f.number<std::uint8_t>("PortalCooldown");
    a.seen_credits = f.flag("seenCredits");
    if (f.has("LastDeathLocation")) {
        Fields point(f.get("LastDeathLocation", Type::compound), "LastDeathLocation");
        a.last_death.emplace(gameplay::DeathLocation{point.dimension("dimension"), point.pos("pos")});
        point.finish();
    }
    if (modern && f.has("respawn")) {
        Fields point(f.get("respawn", Type::compound), "respawn");
        auto& spawn = a.respawn.emplace();
        if (point.has("dimension")) spawn.dimension = point.dimension("dimension");
        spawn.position = point.pos("pos");
        if (point.has("angle")) spawn.angle = point.real("angle");
        if (point.has("forced")) spawn.forced = point.flag("forced");
        point.finish();
    }
    if (!modern && f.has("SpawnX")) {
        auto& spawn = a.respawn.emplace();
        spawn.position = {f.integer("SpawnX"), f.integer("SpawnY"), f.integer("SpawnZ")};
        spawn.dimension = f.dimension("SpawnDimension");
        spawn.angle = f.real("SpawnAngle");
        spawn.forced = f.flag("SpawnForced");
    }
    if (modern && f.has("entered_nether_pos")) inv.profile.entered_nether = f.vector("entered_nether_pos");
    if (!modern && f.has("enteredNetherPosition")) {
        Fields pos(f.get("enteredNetherPosition", Type::compound), "enteredNetherPosition");
        inv.profile.entered_nether = Vec3{pos.get("x", Type::double_).real(), pos.get("y", Type::double_).real(),
                                         pos.get("z", Type::double_).real()};
        pos.finish();
    }
    if (f.has("SleepingX")) a.sleeping_at = BlockPos{f.integer("SleepingX"), f.integer("SleepingY"), f.integer("SleepingZ")};
    a.sleep_timer = f.number<std::uint8_t>("SleepTimer", Type::short_);
}

void write_places(Tag& root, const Inventory& inv, bool modern) {
    const auto& a = *inv.avatar;
    root.set("Dimension", dimension(a.dimension));
    root.set("Pos", vector(a.position));
    auto facing = Tag::list(Type::float_);
    facing.push(Tag::float_(a.yaw));
    facing.push(Tag::float_(a.pitch));
    root.set("Rotation", std::move(facing));
    root.set("OnGround", Tag::boolean(a.on_ground));
    if (modern) root.set("fall_distance", Tag::double_(a.fall_distance));
    else root.set("FallDistance", Tag::float_(static_cast<float>(a.fall_distance)));
    root.set("PortalCooldown", Tag::int_(a.portal.cooldown));
    root.set("seenCredits", Tag::boolean(a.seen_credits));
    if (const auto& point = a.last_death) {
        auto& death = root.set("LastDeathLocation", Tag::compound());
        death.set("dimension", dimension(point->dimension));
        death.set("pos", position(point->position));
    }
    if (const auto& spawn = a.respawn) {
        if (modern) {
            auto& point = root.set("respawn", Tag::compound());
            point.set("pos", position(spawn->position));
            if (spawn->angle != 0.f) point.set("angle", Tag::float_(spawn->angle));
            if (spawn->forced) point.set("forced", Tag::boolean(true));
            if (spawn->dimension != DimensionId::overworld) point.set("dimension", dimension(spawn->dimension));
        } else {
            root.set("SpawnX", Tag::int_(spawn->position.x));
            root.set("SpawnY", Tag::int_(spawn->position.y));
            root.set("SpawnZ", Tag::int_(spawn->position.z));
            root.set("SpawnAngle", Tag::float_(spawn->angle));
            root.set("SpawnForced", Tag::boolean(spawn->forced));
            root.set("SpawnDimension", dimension(spawn->dimension));
        }
    }
    if (const auto& pos = inv.profile.entered_nether) {
        if (modern) root.set("entered_nether_pos", vector(*pos));
        else {
            auto& field = root.set("enteredNetherPosition", Tag::compound());
            field.set("x", Tag::double_(pos->x));
            field.set("y", Tag::double_(pos->y));
            field.set("z", Tag::double_(pos->z));
        }
    }
    if (const auto& bed = a.sleeping_at) {
        root.set("SleepingX", Tag::int_(bed->x));
        root.set("SleepingY", Tag::int_(bed->y));
        root.set("SleepingZ", Tag::int_(bed->z));
    }
    root.set("SleepTimer", Tag::short_(a.sleep_timer));
}

void read_person(Fields& f, Inventory& inv, bool modern) {
    auto& a = *inv.avatar;
    auto& life = a.living;
    a.game_mode = f.number<std::uint8_t>("playerGameType");
    a.held = f.number<std::uint8_t>("SelectedItemSlot");
    const auto& powers = f.get("abilities", Type::compound);
    const auto* flying = powers.find("flying");
    if (a.game_mode == 1 && flying) inv.profile.flying = flying->integer() != 0;
    if (powers.keys().size() != 7 || protocol::nbt::canonical(powers) != protocol::nbt::canonical(abilities(inv)))
        throw Invalid{"incompatible abilities for playerGameType"};
    inv.xp_level = f.integer("XpLevel");
    inv.xp_seed = f.integer("XpSeed");
    inv.xp_progress = f.real("XpP");
    inv.xp_total = f.integer("XpTotal");
    inv.profile.score = f.integer("Score");
    a.food = f.integer("foodLevel");
    a.food_timer = f.integer("foodTickTimer");
    a.saturation = f.real("foodSaturationLevel");
    a.exhaustion = f.real("foodExhaustionLevel");
    life.health = f.real("Health");
    life.dead = life.health == 0.f;
    life.absorption = f.real("AbsorptionAmount");
    life.air = f.integer("Air", Type::short_);
    life.fire_ticks = f.integer("Fire", Type::short_);
    if (f.has("TicksFrozen")) life.frozen_ticks = f.integer("TicksFrozen");
    gameplay::PlayerArrival cold;
    const auto velocity = f.vector("Motion");
    if (f.flag("FallFlying")) {
        a.glide.emplace(gameplay::GlideState{velocity});
        a.vertical_motion = std::clamp(velocity.y, -4., 0.);
    } else {
        cold.velocity = velocity;
        if (!a.on_ground) a.vertical_motion = std::clamp(velocity.y, -4., 0.);
    }
    cold.hurt_by = f.integer("HurtByTimestamp");
    cold.hurt_time = f.number<std::uint8_t>("HurtTime", Type::short_);
    cold.death_time = f.number<std::uint8_t>("DeathTime", Type::short_);
    inv.profile.set_arrival(cold);
    auto& contact = inv.profile.contact;
    if (modern && f.has("last_hurt_by_player")) {
        contact.player = f.identity("last_hurt_by_player");
        contact.credit = f.number<std::uint8_t>("last_hurt_by_player_memory_time");
    }
    if (modern && f.has("last_hurt_by_mob")) {
        const auto key = f.identity("last_hurt_by_mob");
        contact.attacker = {key.hi, key.lo};
        contact.elapsed = f.integer("ticks_since_last_hurt_by_mob");
    }
    if (f.has("warden_spawn_tracker")) {
        Fields tracker(f.get("warden_spawn_tracker", Type::compound), "warden_spawn_tracker");
        inv.profile.warning_ticks = tracker.integer("ticks_since_last_warning");
        inv.profile.warning_cooldown = tracker.integer("cooldown_ticks");
        inv.profile.warning_level = tracker.integer("warning_level");
        tracker.finish();
    }
    if (f.has("Brain")) {
        Fields brain(f.get("Brain", Type::compound), "Brain");
        if (!brain.get("memories", Type::compound).keys().empty()) throw Invalid{"unsupported player Brain.memories"};
        brain.finish();
    }
    for (const auto* key : {"Invulnerable", "ignore_fall_damage_from_current_explosion", "spawn_extra_particles_on_fall"})
        if (f.has(key) && f.flag(key)) throw Invalid{"unsupported active player state " + std::string(key)};
    if (f.has("current_impulse_context_reset_grace_time") && f.integer("current_impulse_context_reset_grace_time"))
        throw Invalid{"unsupported player impulse grace period"};
}

void write_person(Tag& root, const Inventory& inv, bool modern) {
    const auto& a = *inv.avatar;
    const auto& life = a.living;
    root.set("playerGameType", Tag::int_(a.game_mode));
    root.set("SelectedItemSlot", Tag::int_(a.held));
    root.set("abilities", abilities(inv));
    root.set("XpLevel", Tag::int_(inv.xp_level));
    root.set("XpSeed", Tag::int_(inv.xp_seed));
    root.set("XpP", Tag::float_(inv.xp_progress));
    root.set("XpTotal", Tag::int_(inv.xp_total));
    root.set("Score", Tag::int_(inv.profile.score));
    root.set("foodLevel", Tag::int_(a.food));
    root.set("foodTickTimer", Tag::int_(a.food_timer));
    root.set("foodSaturationLevel", Tag::float_(a.saturation));
    root.set("foodExhaustionLevel", Tag::float_(a.exhaustion));
    root.set("Health", Tag::float_(life.health));
    root.set("AbsorptionAmount", Tag::float_(life.absorption));
    root.set("Air", Tag::short_(static_cast<std::int16_t>(life.air)));
    root.set("Fire", Tag::short_(static_cast<std::int16_t>(life.fire_ticks)));
    if (life.frozen_ticks) root.set("TicksFrozen", Tag::int_(life.frozen_ticks));
    const auto* cold = inv.profile.arrival();
    const auto& source = inv.profile.contact;
    root.set("FallFlying", Tag::boolean(a.glide.has_value()));
    root.set("Motion", vector(a.glide ? a.glide->motion : cold ? cold->velocity : Vec3{0., a.vertical_motion, 0.}));
    const auto stamp = source.attacker == entity::Uuid{} ? 0 :
        std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(life.ticks_alive) - static_cast<std::uint32_t>(source.elapsed));
    root.set("HurtByTimestamp", Tag::int_(cold ? cold->hurt_by : stamp));
    const auto hurt = cold ? int{cold->hurt_time} : std::max(0, life.hurt_cooldown - 10);
    root.set("HurtTime", Tag::short_(static_cast<std::int16_t>(hurt)));
    root.set("DeathTime", Tag::short_(cold ? cold->death_time : 0));
    if (modern && source.player != PlayerKey{}) {
        root.set("last_hurt_by_player", identity(source.player));
        root.set("last_hurt_by_player_memory_time", Tag::int_(source.credit));
    }
    if (modern && source.attacker != entity::Uuid{}) {
        root.set("last_hurt_by_mob", identity({source.attacker.high, source.attacker.low}));
        root.set("ticks_since_last_hurt_by_mob", Tag::int_(source.elapsed));
    }
    auto tracker = Tag::compound();
    tracker.set("ticks_since_last_warning", Tag::int_(inv.profile.warning_ticks));
    tracker.set("cooldown_ticks", Tag::int_(inv.profile.warning_cooldown));
    tracker.set("warning_level", Tag::int_(inv.profile.warning_level));
    root.set("warden_spawn_tracker", std::move(tracker));
    auto brain = Tag::compound();
    brain.set("memories", Tag::compound());
    root.set("Brain", std::move(brain));
    root.set("Invulnerable", Tag::boolean(false));
    root.set("ignore_fall_damage_from_current_explosion", Tag::boolean(false));
    root.set("spawn_extra_particles_on_fall", Tag::boolean(false));
    root.set("current_impulse_context_reset_grace_time", Tag::int_(0));
}

std::expected<void, std::string> validate(const Inventory& inv, const contracts::VersionBundle& bundle) {
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return std::unexpected("player files require v15");
    if (!inv.avatar || inv.player == PlayerKey{}) return std::unexpected("player needs a nonzero UUID and persistent avatar");
    if (!inv.valid_profile())
        return std::unexpected("invalid player profile, flight, warning or attacker data");
    if (inv.xp_total < 0 || inv.xp_level < 0 || !(inv.xp_progress >= 0 && inv.xp_progress <= 1))
        return std::unexpected("invalid player experience");
    const auto& a = *inv.avatar;
    if (!gameplay::living::valid(a)) return std::unexpected("unsupported player location, motion, spawn, health or hunger");
    if (!a.locator.read().valid(true) || (bundle.protocol != 772 && a.locator.read().active()))
        return std::unexpected("unsupported player locator");
    if (a.awaiting_credits) return std::unexpected("cannot save a player awaiting end credits");
    if (!inv.pearls.empty()) return std::unexpected("player has active saved ender pearls");
    if (bundle.protocol == 769 && double(static_cast<float>(a.fall_distance)) != a.fall_distance)
        return std::unexpected("player FallDistance would lose precision in protocol 769");
    return {};
}
} // namespace

std::expected<Inventory, std::string> read_body(const Tag& source, const contracts::VersionBundle& bundle,
                                               std::optional<PlayerKey> local) {
    try {
        auto marker = locator::read(source, bundle.protocol, true);
        if (!marker) return std::unexpected(marker.error());
        const auto& root = marker->body(source);
        Fields f(root, "player");
        // Data.Player can inherit the enclosing world's DataVersion and
        // receive an explicit local UUID when absent. Neither may override
        // a conflicting field or apply to a standalone player file.
        if ((!local || f.has("DataVersion")) && f.integer("DataVersion") != bundle.data_version)
            return std::unexpected("incompatible player DataVersion");
        Inventory inv;
        inv.player = local && !f.has("UUID") ? *local : f.identity("UUID");
        if (local && inv.player != *local) return std::unexpected("Data.Player UUID differs from the local player");
        auto& a = inv.avatar.emplace();
        if (marker->settings.active()) a.locator.edit() = std::move(marker->settings);
        read_places(f, inv, bundle.protocol == 772);
        read_person(f, inv, bundle.protocol == 772);
        for (const auto* key : {"Inventory", "EnderItems", "attributes", "active_effects"})
            if (f.has(key)) f.get(key, Type::list);
        for (const auto* key : {"recipeBook", "equipment"})
            if (f.has(key)) f.get(key, Type::compound);
        if (f.has("Tags")) {
            auto tags = read_entity_tags(f.get("Tags", Type::list));
            if (!tags) return std::unexpected("unsupported player tags");
            a.labels = std::move(*tags);
        }
        f.finish();
        if (auto ok = read_effects(a.living, root, bundle); !ok) return std::unexpected(ok.error());
        if (auto ok = validate(inv, bundle); !ok) return std::unexpected(ok.error());
        return inv;
    } catch (const Invalid& failure) {
        return std::unexpected(failure.reason);
    }
}

std::expected<Tag, std::string> write_body(const Inventory& inv, const contracts::VersionBundle& bundle, bool embedded) {
    if (auto ok = validate(inv, bundle); !ok) return std::unexpected(ok.error());
    auto root = Tag::compound();
    if (!embedded) root.set("DataVersion", Tag::int_(bundle.data_version));
    root.set("UUID", identity(inv.player));
    write_places(root, inv, bundle.protocol == 772);
    write_person(root, inv, bundle.protocol == 772);
    write_effects(inv, root, bundle);
    write_entity_tags(root, inv.avatar->labels);
    locator::write(root, inv.avatar->locator.read());
    return root;
}
} // namespace circuit::server::anvil::players
