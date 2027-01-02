// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_test.hpp"
#include "entity_selector.hpp"
#include "functions.hpp"
#include "item_argument.hpp"
#include "item_predicate.hpp"
#include "nbt_path.hpp"
#include "reward_tables.hpp"
#include "wire.hpp"
#include "../gameplay/block_ray.hpp"
#include "../gameplay/hive.hpp"
#include "../gameplay/mount.hpp"
#include "../gameplay/patrol_captain.hpp"
#include <circuit/contracts/boat.hpp>
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/trace_format.hpp>
#include <circuit/gameplay/actor_items.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/sky.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/runtime/engine.hpp>
#include <circuit/runtime/structures.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace circuit::server {
using namespace contracts;
using auth::Json;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

std::vector<gameplay::BoatSeat> seats_of(const gameplay::Entity& e) {
    std::vector<gameplay::BoatSeat> out;
    if (e.is_vehicle()) {
        for (const auto& seat : e.vehicle_ride().read().seats) if (seat.occupied()) out.push_back(seat);
        return out;
    }
    if (gameplay::detail::mounts::rideable(e.kind))
        for (const auto& key : gameplay::detail::mounts::passengers(e)) if (key != PlayerKey{}) out.push_back({key, {}});
    if (e.uses_mob_payload() && e.mob().equipped().jockey.value) out.push_back({{}, e.mob().equipped().jockey});
    return out;
}

// Up to 101.68 blocks and less than 101.75 (probe progress/event_facts).
std::optional<gameplay::Entity> gaze(const runtime::Engine& engine, const VersionBundle& bundle, DimensionId level,
                                     Vec3 eye, float yaw, float pitch, EntityId vehicle) {
    constexpr double reach = 101.7, degrees = std::numbers::pi / 180.;
    const auto near = engine.entities_near(level, block_of(eye), 120);
    if (!near) return {};
    const double y = yaw * degrees, p = pitch * degrees;
    const std::array<double, 3> from{eye.x, eye.y, eye.z}, way{-std::sin(y) * std::cos(p), -std::sin(p), std::cos(y) * std::cos(p)};
    const gameplay::Entity* found{};
    double best = reach;
    for (const auto* body : *near) {
        if (body->id == vehicle || body->kind == gameplay::EntityKind::item || body->kind == gameplay::EntityKind::experience_orb) continue;
        const auto box = gameplay::entity_bounds(*body);
        const std::array<double, 3> low{box.min_x, box.min_y, box.min_z}, high{box.max_x, box.max_y, box.max_z};
        double enter = 0, leave = best;
        for (std::size_t i = 0; i < 3; ++i) {
            if (std::abs(way[i]) < 1e-9) {
                if (from[i] < low[i] || from[i] > high[i]) enter = reach + 1;
                continue;
            }
            const double a = (low[i] - from[i]) / way[i], b = (high[i] - from[i]) / way[i];
            enter = std::max(enter, std::min(a, b));
            leave = std::min(leave, std::max(a, b));
        }
        if (enter > leave || (found && enter == best && found->id < body->id)) continue;
        best = enter;
        found = body;
    }
    if (!found) return {};
    const Vec3 end{eye.x + way[0] * best, eye.y + way[1] * best, eye.z + way[2] * best};
    const auto read = [&](BlockPos at) { return engine.block(level, at).value_or(gameplay::blocks::air()); };
    if (!gameplay::detail::clear_view(eye, end, bundle, read)) return {};
    return *found;
}

namespace {
using Kind = Json::Kind;

// The world does not tell. Neither the test nor its opposite holds.
struct Unknown {};
struct Broken { std::string reason; };
[[noreturn]] void broken(std::string reason) { throw Broken{std::move(reason)}; }

bool known_data(std::string_view kind, std::int32_t protocol) {
    constexpr std::string_view always[]{"minecraft:lightning", "minecraft:fishing_hook", "minecraft:player", "minecraft:slime",
                                        "minecraft:raider", "minecraft:sheep"};
    constexpr std::string_view looks[]{"minecraft:axolotl", "minecraft:fox", "minecraft:mooshroom", "minecraft:rabbit", "minecraft:horse",
        "minecraft:llama", "minecraft:villager", "minecraft:parrot", "minecraft:salmon", "minecraft:tropical_fish", "minecraft:painting",
        "minecraft:cat", "minecraft:frog", "minecraft:wolf"};
    return std::ranges::contains(always, kind) || (protocol == 769 && std::ranges::contains(looks, kind));
}
void require(bool known) { if (!known) throw Unknown{}; }
template<class T> const T& need(const std::optional<T>& value) {
    require(value.has_value());
    return *value;
}

std::string full(std::string_view id) { return (id.contains(':') ? "" : "minecraft:") + std::string(id); }
std::string_view local(std::string_view id) { return id.starts_with("minecraft:") ? id.substr(10) : id; }

bool in_range(const Json& test, double n) {
    if (test.kind() == Kind::number) return n == test.as_number();
    const auto* low = test.find("min");
    const auto* high = test.find("max");
    return (!low || n >= low->as_number()) && (!high || n <= high->as_number());
}

// Names of the variants that a save stores as numbers.
constexpr std::string_view axolotls[]{"lucy", "wild", "gold", "cyan", "blue"},
    horses[]{"white", "creamy", "chestnut", "brown", "black", "gray", "dark_brown"},
    llamas[]{"creamy", "white", "brown", "gray"}, parrots[]{"red_blue", "blue", "green", "yellow_blue", "gray"},
    rabbits[]{"brown", "white", "black", "white_splotched", "gold", "salt"},
    dyes[]{"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
           "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"},
    small_fish[]{"kob", "sunstreak", "snooper", "dasher", "brinely", "spotty"},
    large_fish[]{"flopper", "stripey", "glitter", "blockfish", "betty", "clayfish"};
template<std::size_t N> std::string named(const std::string_view (&names)[N], std::int64_t i) {
    return i >= 0 && i < static_cast<std::int64_t>(N) ? std::string(names[i]) : std::string{};
}

constexpr std::string_view modes[]{"survival", "creative", "adventure", "spectator"};

struct Place {
    DimensionId level{};
    Vec3 at{};
};

struct Body {
    EntityTarget ref{};
    std::string_view type{};
    std::string holder{};
    Vec3 position{};
    const CommandPlayer* user{};                    // one of these two
    std::optional<gameplay::Entity> actor{};
    std::optional<gameplay::PlayerInventory> own{}; // of a player
};

class Tester {
    const PredicateWorld& world;
    Vec3 origin; // distances count from here

    [[nodiscard]] bool modern() const { return world.bundle.protocol == 772; }

    bool listed(std::string_view registry, const Json& test, std::string_view id) const {
        const auto one = [&](const Json& entry) {
            const std::string_view name = entry.as_string();
            if (!name.starts_with('#')) return full(name) == id;
            const auto* members = world.packs.tag(registry, full(name.substr(1)));
            return members && std::ranges::contains(*members, id);
        };
        return test.kind() == Kind::array ? std::ranges::any_of(test.items(), one) : one(test);
    }

    std::optional<Body> body(const EntityTarget& ref) const {
        Body out{.ref = ref};
        if (ref.id.value) {
            out.actor = world.engine.entity(ref.dimension, ref.id);
            if (!out.actor || out.actor->uuid != ref.uuid) return {};
            out.type = command_entity_type(*out.actor, world.bundle.protocol);
            out.position = out.actor->position;
            out.holder = ref.uuid.text();
            return out;
        }
        const PlayerKey key{ref.uuid.high, ref.uuid.low};
        const auto found = std::ranges::find(world.players, key, &CommandPlayer::key);
        if (found == world.players.end()) return {};
        out.user = &*found;
        out.ref.dimension = found->dimension;
        out.type = "minecraft:player";
        out.position = found->position;
        out.holder = found->name;
        out.own = world.engine.player(key);
        return out;
    }

    // A saved field, or nothing when the entity has none.
    std::optional<Tag> field(const Body& who, std::string_view name) const {
        PredicateWorld::Field root;
        if (who.user) {
            require(static_cast<bool>(world.read_player));
            root = world.read_player(who.user->key, name);
        } else {
            require(static_cast<bool>(world.read_entity));
            root = world.read_entity(*who.actor, name);
        }
        const auto* value = need(root).find(name);
        return value ? std::optional(*value) : std::nullopt;
    }
    std::int64_t whole(const Body& who, std::string_view name) const {
        const auto value = field(who, name);
        return value ? value->integer() : 0;
    }
    std::string word(const Body& who, std::string_view name) const {
        const auto value = field(who, name);
        return value && value->type() == TagType::string ? std::string(value->text()) : std::string{};
    }

    bool item(const Json& test, const ItemStack& stack) const {
        const auto program = compile_item_test(test, world.game, world.packs, *protocol::ContentTables::for_protocol(world.bundle.protocol),
                                               world.wire.components(), world.wire.component_context());
        require(static_cast<bool>(program));
        return program(stack);
    }

    ItemStack carried(const Body& who, int slot) const {
        if (who.actor) return gameplay::actor_item(*who.actor, slot).value_or(ItemStack{});
        const auto& own = need(who.own);
        require(own.avatar.has_value());
        const auto* stack = ItemSlot{slot, slot >= 105 && slot < 200}.read(own, own.avatar->held);
        return stack ? *stack : ItemStack{};
    }

    bool worn(const Json& test, const Body& who) const {
        constexpr std::pair<std::string_view, int> slots[]{{"mainhand", 98}, {"offhand", 99}, {"feet", 100}, {"legs", 101},
                                                          {"chest", 102}, {"head", 103}, {"body", 105}};
        // A saddle has no test: 1.21.8 reads over it (talk_predicates).
        for (const auto& [name, slot] : slots)
            if (const auto* asked = test.find(name); asked && !item(*asked, carried(who, slot))) return false;
        return true;
    }

    // One stack of each range has to fit.
    bool held(const Json& test, const Body& who) const {
        for (const auto& [name, asked] : test.members()) {
            const auto range = parse_item_slots(name, modern());
            require(range.has_value());
            bool hit = false;
            for (int slot = range->first; !hit && slot <= range->last; ++slot) hit = item(asked, carried(who, slot));
            if (!hit && range->extra && range->first == 100) hit = item(asked, carried(who, 105));
            if (!hit) return false;
        }
        return true;
    }

    bool affected(const Json& test, const Body& who) const {
        struct Effect { std::string name; std::int64_t amplifier, duration; bool ambient, visible; };
        std::vector<Effect> active;
        if (who.user) {
            const auto& own = need(who.own);
            require(own.avatar.has_value());
            for (const auto& e : own.avatar->living.effects)
                if (!e.levels.empty() && e.id < gameplay::effects::names().size()) {
                    const auto& top = e.levels.front();
                    active.push_back({std::string(gameplay::effects::names()[e.id]), top.amplifier, top.duration, top.ambient, top.particles});
                }
        } else if (const auto list = field(who, "active_effects"); list && list->type() == TagType::list) {
            for (const auto& e : list->items()) {
                const auto number = [&](std::string_view key, std::int64_t normal) { const auto* v = e.find(key); return v ? v->integer() : normal; };
                const auto* id = e.find("id");
                require(id && id->type() == TagType::string);
                active.push_back({std::string(id->text()), number("amplifier", 0) & 255, number("duration", 0),
                                  number("ambient", 0) != 0, number("show_particles", 1) != 0});
            }
        }
        for (const auto& [id, asked] : test.members()) {
            const auto found = std::ranges::find_if(active, [&](const Effect& e) { return full(e.name) == full(id); });
            if (found == active.end()) return false;
            const auto* level = asked.find("amplifier");
            const auto* time = asked.find("duration");
            const auto* ambient = asked.find("ambient");
            const auto* visible = asked.find("visible");
            if ((level && !in_range(*level, static_cast<double>(found->amplifier))) ||
                (time && !in_range(*time, static_cast<double>(found->duration))) ||
                (ambient && ambient->as_bool() != found->ambient) || (visible && visible->as_bool() != found->visible)) return false;
        }
        return true;
    }

    bool young(const Body& who) const {
        if (who.user) return false;
        // Boats match both answers; see advancement_predicate.cpp.
        if (const auto baby = field_or_none(who, "IsBaby")) return baby->integer() != 0;
        const auto age = field_or_none(who, "Age");
        return age && who.actor->kind != gameplay::EntityKind::item && who.actor->kind != gameplay::EntityKind::experience_orb && age->integer() < 0;
    }
    // A kind without the field reads as nothing at all.
    std::optional<Tag> field_or_none(const Body& who, std::string_view name) const {
        if (!who.actor || !world.read_entity) return {};
        const auto root = world.read_entity(*who.actor, name);
        const auto* value = root ? root->find(name) : nullptr;
        return value ? std::optional(*value) : std::nullopt;
    }

    bool flags(const Json& test, const Body& who) const {
        const auto* avatar = who.own && who.own->avatar ? &*who.own->avatar : nullptr;
        if (who.user) require(avatar != nullptr);
        for (const auto& [name, asked] : test.members()) {
            bool now{};
            if (name == "is_on_ground") now = avatar ? avatar->on_ground : whole(who, "OnGround") != 0;
            else if (name == "is_on_fire") now = avatar ? avatar->living.fire_ticks > 0 : whole(who, "Fire") > 0;
            else if (name == "is_sneaking") now = who.user && who.user->sneaking;
            else if (name == "is_sprinting") now = avatar && avatar->sprinting;
            else if (name == "is_swimming") now = who.user && need(who.user->pose) == 3;
            else if (name == "is_flying")
                now = avatar && (avatar->glide.has_value() || (who.own->profile.flying && avatar->game_mode == 1) || avatar->game_mode == 3);
            else if (name == "is_baby") {
                if (who.actor && std::ranges::contains(contracts::boat_types, who.type)) continue;
                now = young(who);
            } else continue;
            if (asked.as_bool() != now) return false;
        }
        return true;
    }

    bool moves(const Json& test, const Body& who) const {
        Vec3 speed;
        double fallen{};
        if (who.user) {
            const auto& own = need(who.own);
            require(own.avatar.has_value());
            speed = own.avatar->recent_motion;
            fallen = own.avatar->fall_distance;
        } else {
            const auto motion = field(who, "Motion");
            require(motion && motion->items().size() == 3);
            speed = {motion->items()[0].real(), motion->items()[1].real(), motion->items()[2].real()};
            const auto fall = field(who, modern() ? "fall_distance" : "FallDistance");
            fallen = fall ? fall->real() : 0;
        }
        for (auto* axis : {&speed.x, &speed.y, &speed.z}) *axis *= 20; // blocks in a second
        const auto check = [&](std::string_view name, double value) {
            const auto* asked = test.find(name);
            return !asked || in_range(*asked, value);
        };
        return check("x", speed.x) && check("y", speed.y) && check("z", speed.z) &&
               check("speed", std::hypot(speed.x, speed.y, speed.z)) && check("horizontal_speed", std::hypot(speed.x, speed.z)) &&
               check("vertical_speed", std::abs(speed.y)) && check("fall_distance", fallen);
    }

    bool grounded(const Body& who) const {
        if (who.actor) return whole(who, "OnGround") != 0;
        const auto& own = need(who.own);
        return own.avatar && own.avatar->on_ground;
    }

    std::optional<Body> carrier(const Body& who) const {
        std::optional<EntityTarget> found;
        const auto level = who.ref.dimension;
        const bool settled = world.engine.visit_loaded_entities(level, [&](const gameplay::Entity& e) {
            if (found) return;
            for (const auto& seat : seats_of(e))
                if (who.user ? seat.player == who.user->key : seat.creature.value && seat.creature == who.ref.id) found = {level, e.id, e.uuid};
        });
        require(settled);
        return found ? body(*found) : std::nullopt;
    }

    std::optional<Body> quarry(const Body& who) const {
        if (!who.actor) return {};
        const auto& e = *who.actor;
        entity::Uuid creature;
        PlayerKey player;
        if (e.undead_family()) {
            creature = e.undead().activity.victim;
            player = e.undead().activity.target;
        } else if (e.has_ground_body()) {
            if (e.uses_mob_payload()) creature = e.mob().victim;
            player = e.hostile_mob().activity.target;
        } else if (e.kind == gameplay::EntityKind::endermite) {
            creature = e.endermite().activity.victim;
            player = e.endermite().activity.target;
        }
        if (creature != entity::Uuid{}) {
            std::optional<EntityTarget> found;
            require(world.engine.visit_loaded_entities(who.ref.dimension, [&](const gameplay::Entity& other) {
                if (other.uuid == creature) found = {who.ref.dimension, other.id, other.uuid};
            }));
            return found ? body(*found) : std::nullopt;
        }
        if (player == PlayerKey{}) return {};
        return body({who.ref.dimension, {}, {player.hi, player.lo}});
    }

    bool stored(const std::string& text, const Body& who) const {
        const auto pattern = storage_literal(text, modern());
        require(pattern && pattern->type() == TagType::compound);
        for (std::size_t i = 0; i < pattern->keys().size(); ++i) {
            const auto& name = pattern->keys()[i];
            if (who.actor && selector::foreign(name, *who.actor)) return false;
            const auto value = field(who, name);
            if (!value || !selector::holds(*value, pattern->items()[i])) return false;
        }
        return true;
    }

    // What a kind stores of its look, under the name of its component.
    std::optional<std::string> look(const Body& who, std::string_view part) const {
        if (!who.actor) return {};
        const auto kind = local(who.type);
        const auto number = [&](std::string_view name) { return whole(who, name); };
        if (part == "variant") {
            if (kind == "axolotl") return named(axolotls, number("Variant"));
            if (kind == "horse") return named(horses, number("Variant") & 255);
            if (kind == "llama" || kind == "trader_llama") return named(llamas, number("Variant"));
            if (kind == "parrot") return named(parrots, number("Variant"));
            if (kind == "rabbit") return number("RabbitType") == 99 ? "evil" : named(rabbits, number("RabbitType"));
            if (kind == "fox" || kind == "mooshroom") return word(who, "Type");
            if (kind == "salmon") return word(who, "type");
            if (kind == "villager" || kind == "zombie_villager") {
                const auto data = field(who, "VillagerData");
                const auto* type = data ? data->find("type") : nullptr;
                return type ? std::string(type->text()) : std::string{};
            }
            return word(who, "variant");
        }
        if (part == "size" && kind == "salmon") return word(who, "type");
        if (part == "color" && (kind == "sheep" || kind == "shulker")) return named(dyes, number("Color"));
        if (part == "collar" && (kind == "cat" || kind == "wolf")) return named(dyes, number("CollarColor"));
        if (part == "sound_variant" && kind == "wolf") return word(who, "sound_variant");
        if (kind == "tropical_fish") {
            const auto v = number("Variant");
            if (part == "base_color") return named(dyes, v >> 16 & 255);
            if (part == "pattern_color") return named(dyes, v >> 24 & 255);
            if (part == "pattern" || part == "variant") return (v & 255) == 1 ? named(large_fish, v >> 8 & 255) : named(small_fish, v >> 8 & 255);
        }
        return {};
    }

    bool looks(const Json& asked, const Body& who, std::string_view part, std::string_view registry) const {
        const auto value = look(who, part);
        return value && !value->empty() && listed(registry, asked, full(*value));
    }

    bool components(const Json& test, const Body& who) const {
        for (const auto& [name, asked] : test.members()) {
            const auto id = full(name);
            const auto slash = id.find('/');
            if (slash != std::string::npos) {
                if (id.substr(0, slash) != who.type && !(id.starts_with("minecraft:llama/") && who.type == "minecraft:trader_llama")) return false;
                const auto value = look(who, std::string_view(id).substr(slash + 1));
                if (!value || value->empty() || full(*value) != full(asked.as_string())) return false;
                continue;
            }
            require(id == "minecraft:custom_name" || id == "minecraft:custom_data");
            const auto value = who.actor ? field_or_none(who, id == "minecraft:custom_name" ? "CustomName" : "data") : std::nullopt;
            if (!value) return false;
            if (id == "minecraft:custom_data") {
                const auto wanted = asked.kind() == Kind::string ? storage_literal(asked.as_string(), true) : std::nullopt;
                require(wanted.has_value());
                if (protocol::nbt::canonical(*wanted) != protocol::nbt::canonical(*value)) return false;
                continue;
            }
            // Only a name of plain text can be compared here.
            const auto* text = value->type() == TagType::compound && value->keys().size() == 1 ? value->find("text") : &*value;
            const auto* plain = asked.kind() == Kind::object && asked.members().size() == 1 ? asked.find("text") : &asked;
            require(text && plain && plain->kind() == Kind::string);
            if (text->type() != TagType::string || text->text() != plain->as_string()) return false;
        }
        return true;
    }

    bool parts(const Json& test, const Body& who) const {
        for (const auto& [name, asked] : test.members()) {
            require(full(name) == "minecraft:custom_data");
            const auto wanted = asked.kind() == Kind::string ? storage_literal(asked.as_string(), true) : std::nullopt;
            require(wanted.has_value());
            const auto value = who.actor ? field_or_none(who, "data") : std::nullopt;
            if (!selector::holds(value ? *value : Tag::compound(), *wanted)) return false;
        }
        return true;
    }

    bool player(const Json& test, const Body& who) const {
        if (!who.user) return false;
        const auto& own = need(who.own);
        if (const auto* asked = test.find("gamemode")) {
            const auto is = [&](const Json& mode) { return std::ranges::find(modes, mode.as_string()) - modes == who.user->game_mode; };
            if (!(asked->kind() == Kind::array ? asked->items().empty() || std::ranges::any_of(asked->items(), is) : is(*asked))) return false;
        }
        if (const auto* asked = test.find("level"); asked && !in_range(*asked, own.xp_level)) return false;
        if (const auto* asked = test.find("stats"))
            for (const auto& entry : asked->items()) {
                const auto type = full(*entry.string("type"));
                const auto names = contracts::statistic_names(world.bundle.protocol).kinds;
                const auto at = std::ranges::find_if(names, [&](std::string_view n) { return full(n) == type; });
                require(at != names.end());
                const auto value = own.statistics.get(static_cast<contracts::StatisticKind>(at - names.begin()), full(*entry.string("stat")));
                if (const auto* range = entry.find("value"); range && !in_range(*range, value)) return false;
            }
        if (const auto* asked = test.find("recipes")) {
            const auto* book = who.user->advancement_data;
            const auto* known = who.user->advancements;
            for (const auto& [id, want] : asked->members()) {
                require(book && known);
                const auto at = book->by_id.find(full(id));
                if ((at != book->by_id.end() && known->known.contains(at->second)) != want.as_bool()) return false;
            }
        }
        if (const auto* asked = test.find("advancements"))
            for (const auto& [id, want] : asked->members()) {
                const auto* book = who.user->advancement_data;
                const auto* mine = who.user->advancements;
                require(book && mine);
                const auto at = book->advancement_ids.find(full(id));
                if (at == book->advancement_ids.end()) return false;
                if (want.kind() == Kind::boolean) {
                    if (mine->done.contains(at->second) != want.as_bool()) return false;
                    continue;
                }
                const auto& keys = book->advancements[at->second].criteria;
                for (const auto& [name, got] : want.members()) {
                    const auto k = std::ranges::find(keys, name, &BookCriterion::name);
                    if (k == keys.end() || mine->acquired.contains({at->second, static_cast<std::size_t>(k - keys.begin())}) != got.as_bool()) return false;
                }
            }
        if (const auto* asked = test.find("input"))
            for (const auto& [name, want] : asked->members()) {
                constexpr std::string_view keys[]{"forward", "backward", "left", "right", "jump", "sneak", "sprint"};
                const auto* key = std::ranges::find(keys, name);
                if (key != std::end(keys) && (who.user->keys >> (key - keys) & 1) != want.as_bool()) return false;
            }
        if (const auto* asked = test.find("looking_at")) {
            require(own.avatar && who.user->pose);
            const double eyes = *who.user->pose == 5 ? 1.27 : *who.user->pose == 1 || *who.user->pose == 3 ? .4 : 1.62;
            const auto seen = gaze(world.engine, world.bundle, who.user->dimension, {who.position.x, who.position.y + eyes, who.position.z},
                                   who.user->yaw, who.user->pitch, own.avatar->vehicle);
            if (!seen) return false;
            const auto other = body({who.user->dimension, seen->id, seen->uuid});
            if (!other || !entity(*asked, *other)) return false;
        }
        return true;
    }

    bool specific(const Json& test, const Body& who) const {
        const auto* type = test.string("type");
        const auto kind = type ? std::string(local(*type)) : std::string{};
        const auto own = local(who.type);
        if (kind == "player") return player(test, who);
        if (!who.actor) return false;
        const auto& e = *who.actor;
        if (kind == "slime") {
            if (own != "slime" && own != "magma_cube") return false;
            const auto* size = test.find("size");
            return !size || in_range(*size, static_cast<double>(whole(who, "Size") + 1));
        }
        if (kind == "raider") {
            constexpr std::string_view raiders[]{"pillager", "vindicator", "evoker", "illusioner", "ravager", "witch"};
            if (!std::ranges::contains(raiders, own)) return false;
            const auto* raid = test.find("has_raid");
            const auto* captain = test.find("is_captain");
            if ((raid && raid->as_bool()) != field_or_none(who, "RaidId").has_value()) return false;
            return (captain && captain->as_bool()) == gameplay::detail::drops_omen(e, &world.game);
        }
        if (kind == "fishing_hook") {
            if (own != "fishing_bobber") return false;
            require(!test.find("in_open_water"));
            return true;
        }
        if (kind == "lightning") {
            if (own != "lightning_bolt") return false;
            require(!test.find("blocks_set_on_fire") && !test.find("entity_struck"));
            return true;
        }
        if (kind == "sheep") {
            if (own != "sheep") return false;
            if (const auto* shorn = test.find("sheared"); shorn && shorn->as_bool() != (whole(who, "Sheared") != 0)) return false;
            const auto* color = test.find("color");
            return !color || looks(*color, who, "color", {});
        }
        // The data of 1.21.4 about the look of one kind.
        if (own != kind && !(kind == "llama" && own == "trader_llama")) return false;
        const auto* variant = test.find("variant");
        return !variant || looks(*variant, who, "variant", kind + "_variant");
    }

public:
    Tester(const PredicateWorld& w, Vec3 from) : world(w), origin(from) {}

    bool entity(const Json& test, const EntityTarget& ref) const {
        const auto who = body(ref);
        return entity(test, need(who));
    }

    bool entity(const Json& test, const Body& who) const {
        const auto at = [&](std::string_view name) { return test.find(name); };
        if (const auto* asked = at("type"); asked && !listed("entity_type", *asked, who.type)) return false;
        if (const auto* asked = at("distance")) {
            const double dx = std::abs(who.position.x - origin.x), dy = std::abs(who.position.y - origin.y), dz = std::abs(who.position.z - origin.z);
            const auto check = [&](std::string_view name, double value) { const auto* r = asked->find(name); return !r || in_range(*r, value); };
            if (!check("x", dx) || !check("y", dy) || !check("z", dz) || !check("horizontal", std::hypot(dx, dz)) ||
                !check("absolute", std::hypot(dx, dy, dz))) return false;
        }
        if (const auto* asked = at("movement"); asked && !moves(*asked, who)) return false;
        const Place here{who.ref.dimension, who.position};
        if (const auto* asked = at("location"); asked && !location(*asked, here)) return false;
        if (const auto* asked = at("stepping_on"); asked &&
            ((world.bundle.protocol == 772 && !grounded(who)) || !location(*asked, below(here, .2)))) return false;
        if (const auto* asked = at("movement_affected_by"); asked && (!grounded(who) || !location(*asked, below(here, .5)))) return false;
        if (const auto* asked = at("effects"); asked && !affected(*asked, who)) return false;
        if (const auto* asked = at("flags"); asked && !flags(*asked, who)) return false;
        if (const auto* asked = at("equipment"); asked && !worn(*asked, who)) return false;
        if (const auto* asked = at("type_specific"); asked && !specific(*asked, who)) return false;
        if (const auto* asked = at("vehicle")) {
            const auto other = carrier(who);
            if (!other || !entity(*asked, *other)) return false;
        }
        if (const auto* asked = at("passenger")) {
            bool any = false;
            if (who.actor)
                for (const auto& seat : seats_of(*who.actor)) {
                    if (any) break;
                    std::optional<Body> rider;
                    if (seat.creature.value) {
                        if (const auto other = world.engine.entity(who.ref.dimension, seat.creature)) rider = body({who.ref.dimension, other->id, other->uuid});
                    } else rider = body({who.ref.dimension, {}, {seat.player.hi, seat.player.lo}});
                    any = rider && entity(*asked, *rider);
                }
            if (!any) return false;
        }
        if (const auto* asked = at("targeted_entity")) {
            const auto other = quarry(who);
            if (!other || !entity(*asked, *other)) return false;
        }
        if (const auto* asked = at("periodic_tick")) {
            std::int64_t age{};
            if (who.user) {
                const auto& own = need(who.own);
                require(own.avatar.has_value());
                age = own.avatar->living.ticks_alive;
            } else age = who.actor->tick_count;
            if (age % static_cast<std::int64_t>(asked->as_number()) != 0) return false;
        }
        if (const auto* asked = at("team")) {
            require(world.scores != nullptr);
            if (world.scores->membership(who.holder) != asked->as_string()) return false;
        }
        if (const auto* asked = at("slots"); asked && !held(*asked, who)) return false;
        if (const auto* asked = at("nbt"); asked && !stored(asked->as_string(), who)) return false;
        if (modern()) {
            if (const auto* asked = at("components"); asked && !components(*asked, who)) return false;
            if (const auto* asked = at("predicates"); asked && !parts(*asked, who)) return false;
        }
        return true;
    }

    static Place below(Place from, double depth) {
        const auto cell = block_of({from.at.x, from.at.y - depth, from.at.z});
        return {from.level, {cell.x + .5, cell.y + .5, cell.z + .5}};
    }

    bool properties(const Json& test, const std::vector<std::pair<std::string, std::string>>& state) const {
        const auto text = [](const Json& v) {
            return v.kind() == Kind::boolean ? std::string(v.as_bool() ? "true" : "false")
                 : v.kind() == Kind::number ? std::to_string(static_cast<std::int64_t>(v.as_number())) : v.as_string();
        };
        // Words of one property are ordered by the registry, numbers by size.
        const auto order = [](const std::string& a, const std::string& b) -> int {
            const auto number = [](const std::string& s) -> std::optional<int> {
                int n{};
                const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), n);
                return error == std::errc{} && end == s.data() + s.size() ? std::optional(n) : std::nullopt;
            };
            if (a == b) return 0;
            const auto x = number(a), y = number(b);
            if (x && y) return *x < *y ? -1 : 1;
            require((a == "true" || a == "false") && (b == "true" || b == "false"));
            return a == "false" ? -1 : 1;
        };
        for (const auto& [name, asked] : test.members()) {
            const auto it = std::ranges::find(state, name, &std::pair<std::string, std::string>::first);
            if (it == state.end()) return false;
            if (asked.kind() != Kind::object) {
                if (it->second != text(asked)) return false;
                continue;
            }
            const auto* low = asked.find("min");
            const auto* high = asked.find("max");
            if ((low && order(it->second, text(*low)) < 0) || (high && order(it->second, text(*high)) > 0)) return false;
        }
        return true;
    }

    bool location(const Json& test, const Place& place) const {
        const auto at = block_of(place.at);
        if (const auto* asked = test.find("position")) {
            const auto check = [&](std::string_view name, double value) { const auto* r = asked->find(name); return !r || in_range(*r, value); };
            if (!check("x", place.at.x) || !check("y", place.at.y) || !check("z", place.at.z)) return false;
        }
        if (const auto* asked = test.find("dimension"); asked && full(asked->as_string()) != dimension_name(place.level)) return false;
        const auto found = world.engine.block(place.level, at);
        // Above and below the world there is nothing, and in an unloaded
        // column no test passes.
        const bool loaded = found && !found->is_unloaded();
        if (!loaded && found.error_or(ErrorCode::unloaded_chunk) == ErrorCode::unloaded_chunk)
            for (const auto* name : {"biomes", "structures", "smokey", "light", "block", "fluid", "can_see_sky"}) if (test.find(name)) return false;
        const auto block = loaded ? *found : gameplay::blocks::air();
        if (const auto* asked = test.find("biomes"); asked && !listed("worldgen/biome", *asked, world.engine.biome_at(place.level, at))) return false;
        if (const auto* asked = test.find("structures")) {
            const auto sites = runtime::structures_at(world.engine, place.level, at);
            const auto wanted = [&](const std::string& id) { return listed("worldgen/structure", *asked, id); };
            if (!std::ranges::any_of(need(sites).present, wanted)) {
                require(!std::ranges::any_of(sites->unresolved, wanted));
                return false;
            }
        }
        if (const auto* asked = test.find("smokey")) {
            const auto read = [&](BlockPos p) -> std::optional<gameplay::BlockState> {
                const auto state = world.engine.block(place.level, p);
                return state ? std::optional(*state) : std::nullopt;
            };
            if (gameplay::detail::hives::smoked(at, read, world.bundle.schema.content_release) != asked->as_bool()) return false;
        }
        if (const auto* asked = test.find("light"))
            if (const auto* range = asked->find("light")) {
                const auto [lamp, sky] = world.engine.light(place.level, at);
                const auto dark = place.level == DimensionId::overworld ?
                    gameplay::sky_darken(world.engine.globals().weather, world.day_time) : std::uint8_t{};
                if (!in_range(*range, std::max<int>(lamp, sky - dark))) return false;
            }
        if (const auto* asked = test.find("block"); asked && !cell(*asked, place.level, at, block)) return false;
        if (const auto* asked = test.find("fluid")) {
            const auto state = spec(block);
            const auto property = [&](std::string_view name) -> std::string {
                const auto it = std::ranges::find(state.properties, name, &std::pair<std::string, std::string>::first);
                return it == state.properties.end() ? std::string{} : it->second;
            };
            constexpr std::string_view wet[]{"minecraft:bubble_column", "minecraft:kelp", "minecraft:kelp_plant",
                                             "minecraft:seagrass", "minecraft:tall_seagrass"};
            std::string id = "minecraft:empty";
            int level = 0;
            const bool water = state.id == "minecraft:water", lava = state.id == "minecraft:lava";
            if (water || lava) {
                level = std::atoi(property("level").c_str());
                id = (level == 0 ? "minecraft:" : "minecraft:flowing_") + std::string(water ? "water" : "lava");
            } else if (property("waterlogged") == "true" || std::ranges::contains(wet, state.id)) id = "minecraft:water";
            if (const auto* ids = asked->find("fluids"); ids && !listed("fluid", *ids, id)) return false;
            if (const auto* want = asked->find("state")) {
                std::vector<std::pair<std::string, std::string>> own;
                if (id != "minecraft:empty") own.emplace_back("falling", level >= 8 ? "true" : "false");
                if (id.contains("flowing_")) own.emplace_back("level", std::to_string(level >= 8 ? 8 : 8 - level));
                if (!properties(*want, own)) return false;
            }
        }
        if (const auto* asked = test.find("can_see_sky"); asked && (world.engine.light(place.level, at).second == 15) != asked->as_bool()) return false;
        return true;
    }

    evidence::StateSpec spec(gameplay::BlockState block) const {
        const auto* mapping = evidence::ContentMapping::for_game_version(world.bundle.schema.content_release);
        require(mapping != nullptr);
        auto state = evidence::parse_state(mapping->notation(block));
        require(state.has_value());
        return std::move(*state);
    }

    bool cell(const Json& test, DimensionId level, BlockPos at, gameplay::BlockState block) const {
        const auto state = spec(block);
        if (const auto* ids = test.find("blocks"); ids && !listed("block", *ids, state.id)) return false;
        if (const auto* want = test.find("state"); want && !properties(*want, state.properties)) return false;
        const auto* data = test.find("nbt");
        const auto* whole_parts = modern() ? test.find("components") : nullptr;
        const auto* some_parts = modern() ? test.find("predicates") : nullptr;
        if (!data && !whole_parts && !some_parts) return true;
        const auto box = world.engine.block_entity(level, at);
        require(box.has_value());
        if (!*box) return false;
        require(static_cast<bool>(world.read_block));
        const auto root = world.read_block(**box, block, at, {});
        require(root.has_value());
        if (data) {
            const auto pattern = storage_literal(data->as_string(), modern());
            require(pattern && pattern->type() == TagType::compound);
            if (!nbt_path::matches(*root, *pattern)) return false;
        }
        const auto* own = root->find("components");
        if (whole_parts && !whole_parts->members().empty()) {
            if (!own) return false;
            for (const auto& [name, value] : whole_parts->members()) if (!own->find(full(name))) return false;
            require(false); // the value of a component on a block
        }
        if (some_parts)
            for (const auto& [name, value] : some_parts->members()) {
                require(full(name) == "minecraft:custom_data" && value.kind() == Kind::string);
                const auto wanted = storage_literal(value.as_string(), true);
                const auto* custom = own ? own->find("minecraft:custom_data") : nullptr;
                require(wanted.has_value());
                if (!selector::holds(custom ? *custom : Tag::compound(), *wanted)) return false;
            }
        return true;
    }

    void describe(const EntityTarget& ref, gameplay::RewardEntity& out, std::string& holder) const {
        const auto who = body(ref);
        if (!who) return;
        holder = who->holder;
        out.type = who->type;
        out.holder = holder;
        if (who->user) out.player = who->user->key;
    }
};

// Checks the shape of a test without a world: the official servers leave out
// a file with a value of the wrong type or an unknown name.
struct Checker {
    const data::DataPacks& packs;
    std::int32_t protocol;

    using Names = std::initializer_list<std::string_view>;
    static const Json& object(const Json& v, std::string_view what) {
        if (v.kind() != Kind::object) broken(std::string(what) + " is not an object");
        return v;
    }
    static void is(const Json* v, Kind kind, std::string_view what) {
        if (v && v->kind() != kind) broken(std::string(what) + " has the wrong type");
    }
    static void range(const Json* v, std::string_view what) {
        if (!v || v->kind() == Kind::number) return;
        object(*v, what);
        is(v->find("min"), Kind::number, what);
        is(v->find("max"), Kind::number, what);
        const auto *low = v->find("min"), *high = v->find("max");
        if (low && high && low->as_number() > high->as_number()) broken(std::string(what) + " ends before it starts");
    }
    void ids(const Json* v, std::string_view registry, std::string_view what) const {
        if (!v) return;
        const auto one = [&](const Json& id) {
            is(&id, Kind::string, what);
            auto name = std::string_view(id.as_string());
            const bool tag = name.starts_with('#');
            if (tag) name.remove_prefix(1);
            if (!protocol::valid_identifier(full(name))) broken("invalid identifier " + std::string(name));
            if (tag && !registry.empty() && !packs.tag(registry, full(name))) broken("unknown tag #" + full(name));
            if (!tag && registry == "entity_type" && !protocol::ContentTables::for_protocol(protocol)->entity_type(full(name)))
                broken("unknown entity type " + full(name));
            if (!tag && registry == "block" && !protocol::ContentTables::for_protocol(protocol)->block_id(full(name)))
                broken("unknown block " + full(name));
        };
        if (v->kind() == Kind::array) std::ranges::for_each(v->items(), one);
        else one(*v);
    }

    void location(const Json& v) const {
        object(v, "location");
        if (const auto* at = v.find("position")) for (const auto* axis : {"x", "y", "z"}) range(object(*at, "position").find(axis), axis);
        ids(v.find("biomes"), "worldgen/biome", "biomes");
        ids(v.find("structures"), "worldgen/structure", "structures");
        ids(v.find("dimension"), {}, "dimension");
        is(v.find("smokey"), Kind::boolean, "smokey");
        is(v.find("can_see_sky"), Kind::boolean, "can_see_sky");
        if (const auto* light = v.find("light")) range(object(*light, "light").find("light"), "light");
        if (const auto* block = v.find("block")) {
            ids(object(*block, "block").find("blocks"), "block", "blocks");
            is(block->find("state"), Kind::object, "state");
            is(block->find("nbt"), Kind::string, "nbt");
        }
        if (const auto* fluid = v.find("fluid")) {
            ids(object(*fluid, "fluid").find("fluids"), "fluid", "fluids");
            is(fluid->find("state"), Kind::object, "state");
        }
    }

    void entity(const Json& v, int depth = 0) const {
        if (depth > 32) broken("entity predicate is too deep");
        object(v, "entity predicate");
        ids(v.find("type"), "entity_type", "type");
        if (const auto* d = v.find("distance")) for (const auto* n : {"x", "y", "z", "horizontal", "absolute"}) range(object(*d, "distance").find(n), n);
        if (const auto* m = v.find("movement"))
            for (const auto* n : {"x", "y", "z", "speed", "horizontal_speed", "vertical_speed", "fall_distance"}) range(object(*m, "movement").find(n), n);
        for (const auto* name : {"location", "stepping_on", "movement_affected_by"}) if (const auto* l = v.find(name)) location(*l);
        if (const auto* effects = v.find("effects"))
            for (const auto& [id, test] : object(*effects, "effects").members()) {
                if (!gameplay::effects::id(id)) broken("unknown effect " + full(id));
                object(test, "effect");
                range(test.find("amplifier"), "amplifier");
                range(test.find("duration"), "duration");
                is(test.find("ambient"), Kind::boolean, "ambient");
                is(test.find("visible"), Kind::boolean, "visible");
            }
        if (const auto* flags = v.find("flags"))
            for (const auto* n : {"is_on_ground", "is_on_fire", "is_sneaking", "is_sprinting", "is_swimming", "is_flying", "is_baby"})
                is(object(*flags, "flags").find(n), Kind::boolean, n);
        is(v.find("equipment"), Kind::object, "equipment");
        is(v.find("slots"), Kind::object, "slots");
        is(v.find("nbt"), Kind::string, "nbt");
        if (const auto* nbt = v.find("nbt"); nbt && !storage_literal(nbt->as_string(), protocol == 772)) broken("nbt is no compound");
        is(v.find("team"), Kind::string, "team");
        if (const auto* n = v.find("periodic_tick"); n && (n->kind() != Kind::number || n->as_number() < 1)) broken("periodic_tick is not positive");
        for (const auto* name : {"vehicle", "passenger", "targeted_entity"}) if (const auto* other = v.find(name)) entity(*other, depth + 1);
        if (const auto* s = v.find("type_specific")) specific(*s, depth);
    }

    void specific(const Json& v, int depth) const {
        object(v, "type_specific");
        const auto* type = v.string("type");
        if (!type) broken("type_specific has no type");
        const auto kind = full(*type);
        if (!known_data(kind, protocol))
            broken("unknown entity data " + kind);
        if (kind == "minecraft:slime") range(v.find("size"), "size");
        if (kind != "minecraft:player") return;
        range(v.find("level"), "level");
        if (const auto* mode = v.find("gamemode")) {
            const auto one = [&](const Json& m) {
                if (m.kind() != Kind::string || !std::ranges::contains(modes, std::string_view(m.as_string()))) broken("unknown game mode");
            };
            if (mode->kind() == Kind::array) std::ranges::for_each(mode->items(), one);
            else one(*mode);
        }
        is(v.find("recipes"), Kind::object, "recipes");
        is(v.find("advancements"), Kind::object, "advancements");
        is(v.find("input"), Kind::object, "input");
        is(v.find("stats"), Kind::array, "stats");
        if (const auto* stats = v.find("stats"))
            for (const auto& s : stats->items()) {
                if (!object(s, "statistic").string("type") || !s.string("stat")) broken("a statistic has no type or name");
                range(s.find("value"), "value");
            }
        if (const auto* other = v.find("looking_at")) entity(*other, depth + 1);
    }
};
} // namespace

std::optional<std::string> unknown_entity_data(const Json& test, std::int32_t protocol) {
    if (test.kind() == Json::Kind::array) {
        for (const auto& part : test.items())
            if (auto fault = unknown_entity_data(part, protocol)) return fault;
        return {};
    }
    if (test.kind() != Json::Kind::object) return {};
    for (const auto& [key, part] : test.members()) {
        const auto* kind = key == "type_specific" && part.kind() == Json::Kind::object ? part.string("type") : nullptr;
        if (kind && !known_data(full(*kind), protocol))
            return "Unknown registry key in ResourceKey[minecraft:root / minecraft:entity_sub_predicate_type]: " + full(*kind);
        if (auto fault = unknown_entity_data(part, protocol)) return fault;
    }
    return {};
}

std::optional<std::string> broken_entity_test(const Json& test, const data::DataPacks& packs, std::int32_t protocol) {
    try {
        Checker{packs, protocol}.entity(test);
        return {};
    } catch (const Broken& error) {
        return error.reason;
    }
}

std::optional<std::string> broken_location_test(const Json& test, const data::DataPacks& packs, std::int32_t protocol) {
    try {
        Checker{packs, protocol}.location(test);
        return {};
    } catch (const Broken& error) {
        return error.reason;
    }
}

std::optional<bool> test_predicate(const gameplay::RewardPredicate& program, const PredicateWorld& world,
                                   const std::optional<EntityTarget>& self, DimensionId level, Vec3 origin) {
    const Tester tester(world, origin);
    gameplay::RewardContext context;
    std::string holder;
    if (self) tester.describe(*self, context.subject, holder);
    const auto weather = world.engine.globals().weather;
    context.day_time = world.day_time;
    context.raining = weather.rain_visible();
    context.thundering = weather.thunder_visible();
    context.dimension = level;
    context.position = block_of(origin);
    const auto biome = world.engine.biome_at(level, *context.position);
    context.biome = biome;
    const auto answer = [](auto&& test) -> std::optional<bool> {
        try {
            return test();
        } catch (const Unknown&) {
            return {};
        }
    };
    context.queries.entity = [&](gameplay::RewardSource role, const Json& test) -> std::optional<bool> {
        if (role != gameplay::RewardSource::subject || !self) return {};
        return answer([&] { return tester.entity(test, *self); });
    };
    context.queries.location = [&](BlockPos offset, const Json& test) {
        return answer([&] {
            return tester.location(test, {level, {origin.x + offset.x, origin.y + offset.y, origin.z + offset.z}});
        });
    };
    if (world.scores)
        context.queries.score = [&](std::string_view who, std::string_view objective) -> std::optional<std::int32_t> {
            const auto value = world.scores->get({std::string(who), std::string(objective)});
            return value ? std::optional(*value) : std::nullopt;
        };
    bool unreadable{};
    if (world.read_storage)
        context.queries.storage = [&](std::string_view id) -> StorageValue {
            protocol::Writer w;
            protocol::nbt::write_network(w, world.read_storage(id));
            auto value = StorageValue::read(w.bytes());
            unreadable |= !value;
            return value ? std::move(*value) : StorageValue{};
        };
    gameplay::RewardRandom random;
    random.level = gameplay::LevelRandom(static_cast<std::int64_t>(world.draw * 0x9E3779B97F4A7C15ULL ^ world.draw >> 7));
    const auto result = program.test(world.game, random, context);
    return unreadable ? std::nullopt : result;
}
} // namespace circuit::server
