// SPDX-License-Identifier: AGPL-3.0-only
#include "footsteps.hpp"
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/player.hpp>
#include "internal.hpp"
#include "criteria.hpp"
#include "companions.hpp"
#include "flock.hpp"
#include "sensor.hpp"
#include "shrieker.hpp"
#include "statistics.hpp"
#include "fish_touch.hpp"
#include "item_wear.hpp"
#include "cauldron_contact.hpp"
#include "rain_contact.hpp"
#include <circuit/contracts/cauldron_contact.hpp>
#include "cramming.hpp"
#include "player_internal.hpp"
#include "creature_fall.hpp"
#include "fall.hpp"
#include "tread.hpp"
#include "wither_rose.hpp"
#include "glide.hpp"
#include "food.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace circuit::gameplay::player {

std::optional<Harm> harm_of(std::string_view type) noexcept {
    // The variants without a source come last and win over those that a
    // projectile or an attacker reports.
    for (std::uint8_t i = harm_count; i-- > 0;)
        if (damage_type(static_cast<Harm>(i)) == type) return static_cast<Harm>(i);
    return {};
}

std::string_view damage_type(const RuleContext& ctx, Harm harm) noexcept {
    return ctx.pack_damage.empty() ? damage_type(harm) : ctx.pack_damage;
}

std::string_view damage_type(Harm harm) noexcept {
    constexpr std::string_view names[]{
        "minecraft:fall", "minecraft:out_of_world", "minecraft:starve", "minecraft:generic_kill",
        "minecraft:magic", "minecraft:wither", "minecraft:in_fire", "minecraft:in_fire", "minecraft:on_fire",
        "minecraft:lava", "minecraft:hot_floor", "minecraft:drown", "minecraft:in_wall", "minecraft:cactus",
        "minecraft:freeze", "minecraft:sweet_berry_bush", "minecraft:player_attack", "minecraft:thorns",
        "minecraft:bad_respawn_point", "minecraft:arrow", "minecraft:ender_pearl", "minecraft:mob_attack",
        "minecraft:fireworks", "minecraft:trident", "minecraft:lightning_bolt", "minecraft:fly_into_wall",
        "minecraft:player_explosion", "minecraft:explosion", "minecraft:sonic_boom",
        "minecraft:fireball", "minecraft:unattributed_fireball", "minecraft:indirect_magic", "minecraft:wind_charge", "minecraft:spit",
        "minecraft:wither_skull", "minecraft:mob_projectile", "minecraft:indirect_magic",
        "minecraft:generic", "minecraft:cramming", "minecraft:campfire", "minecraft:outside_border", "minecraft:dry_out",
        "minecraft:stalagmite", "minecraft:falling_anvil", "minecraft:falling_block", "minecraft:falling_stalactite",
        "minecraft:sting", "minecraft:thrown", "minecraft:mace_smash",
        "minecraft:arrow", "minecraft:bad_respawn_point", "minecraft:dragon_breath", "minecraft:ender_pearl",
        "minecraft:explosion", "minecraft:fireball", "minecraft:fireworks", "minecraft:indirect_magic",
        "minecraft:mob_attack", "minecraft:mob_attack_no_aggro", "minecraft:mob_projectile",
        "minecraft:player_attack", "minecraft:player_explosion", "minecraft:sonic_boom", "minecraft:spit",
        "minecraft:thorns", "minecraft:trident", "minecraft:unattributed_fireball", "minecraft:wind_charge",
        "minecraft:wither_skull"};
    static_assert(std::size(names) == harm_count);
    const auto index = static_cast<unsigned>(harm);
    return index < harm_count ? names[index] : std::string_view{};
}

namespace {
using attributes::Attribute;
using contracts::ErrorCode;
using contracts::Result;
using physics::Aabb;
constexpr std::uint8_t spectator = 3;
constexpr std::int32_t gliding = 1, crawling = 3, spinning = 4, crouching = 5;
double eye_height(Stance pose) {
    return tall(pose == gliding || pose == crawling || pose == spinning ? 0.4 : pose == crouching ? 1.27 : 1.62, pose);
}
double horizontal(Vec3 v) { return v.x * v.x + v.z * v.z; }
Vec3 between(Vec3 a, Vec3 b) { return {b.x - a.x, b.y - a.y, b.z - a.z}; }
bool newer(const RuleContext& ctx) { return ctx.bundle().protocol >= 772; }
void exhaust(PlayerAvatar& p, float amount) {
    // Include the final hit or the exhaustion applied earlier in a lethal tick.
    if (survival_like(p.game_mode)) p.exhaustion = std::min(40.0f, p.exhaustion + amount);
}

// A player can fall below the build height. Never ask the executor to
// resolve a block outside its level, even at the edge of the player box.
BlockState read(RuleContext& ctx, BlockPos cell) {
    if (!contracts::within_border(cell) || !ctx.world().contains_y(cell.y)) return blocks::air();
    return ctx.block(cell);
}

std::string_view name_of(BlockState s) {
    const auto state = physics::registry_state_of(s);
    const auto block = state ? registry::block_of(*state) : std::nullopt;
    return block ? registry::game_name(*block) : std::string_view{};
}

template <class F>
void cells(const Aabb& area, F f) {
    const auto first = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    const BlockPos min{first(area.min_x), first(area.min_y), first(area.min_z)};
    const BlockPos max{first(area.max_x), first(area.max_y), first(area.max_z)};
    for (auto x = min.x; x <= max.x; ++x)
        for (auto y = min.y; y <= max.y; ++y)
            for (auto z = min.z; z <= max.z; ++z) f(BlockPos{x, y, z});
}

// Test the first step up (0.6 blocks by default) that makes more progress
// horizontally than ordinary collision resolution. A fall can land before
// the step. The step heights are floats, including the height to skip.
Vec3 resolve(const Aabb& from, Vec3 delta, bool grounded, double reach, const physics::ShapeAt& shapes) {
    const auto moved = physics::collide(from, delta, shapes);
    const bool landed = moved.y != delta.y && delta.y < 0;
    if ((!landed && !grounded) || (moved.x == delta.x && moved.z == delta.z)) return moved;
    // The game rules allow moves whose steps would read a wide plane.
    if (physics::swept_cells(from, {delta.x, reach, delta.z}) > physics::wide_sweep) return moved;
    const auto base = landed ? from.move(0, moved.y, 0) : from;
    auto area = base.expand_towards(delta.x, reach, delta.z);
    if (!landed) area = area.expand_towards(0, -1e-5, 0);
    const auto boxes = physics::flatten(physics::colliders(area, shapes));
    std::vector<float> heights;
    for (const auto& box : boxes)
        for (const auto y : {box.min_y, box.max_y}) {
            const auto h = static_cast<float>(y - base.min_y);
            if (h >= 0 && h <= static_cast<float>(reach) && h != static_cast<float>(moved.y)) heights.push_back(h);
        }
    std::ranges::sort(heights);
    heights.erase(std::ranges::unique(heights).begin(), heights.end());
    for (const auto h : heights) {
        const auto step = physics::collide_with({delta.x, h, delta.z}, base, boxes);
        if (horizontal(step) > horizontal(moved)) return step;
    }
    return moved;
}

// Do not trap a player already inside a block. Reject new collisions in
// creative too, and a horizontal discrepancy over 1/4 block in survival.
bool blocked(const PlayerAvatar& p, Vec3 to, Vec3 delta, Stance pose, const physics::ShapeAt& shapes) {
    if (p.game_mode == spectator) return false;
    const auto from = body(p.position, pose);
    if (survival_like(p.game_mode)) {
        const auto moved = resolve(from, delta, p.on_ground, living::attribute(p.living, Attribute::step_height), shapes);
        const auto dx = to.x - (p.position.x + moved.x), dz = to.z - (p.position.z + moved.z);
        if (dx * dx + dz * dz > 0.0625 && physics::colliders(from, shapes).empty()) return true;
    }
    const auto old = from.deflate(1e-5);
    for (const auto& c : physics::colliders(body(to, pose).deflate(1e-5), shapes))
        if (std::ranges::none_of(c.boxes, [&](const Aabb& b) { return b.intersects(old); })) return true;
    return false;
}

struct Contact {
    bool water{}, submerged{}, lava{}, cactus{}, bush{}, grown{}, snow{}, web{}, cauldron{}, rose{};
    int fire{}, campfire{};
};

bool eyes_in_water(RuleContext& ctx, Vec3 feet, Stance pose) {
    const auto y = feet.y + eye_height(pose) - 1.0 / 9.0;
    const auto eye = contracts::block_of({feet.x, y, feet.z});
    const auto height = fluid_height(read(ctx, eye), read(ctx, eye.relative(contracts::Direction::up)));
    return height > 0 && eye.y + static_cast<double>(height) > y;
}

Contact contact(RuleContext& ctx, Vec3 feet, Stance pose = 0) {
    Contact out;
    const auto inset = body(feet, pose).deflate(1e-5);
    // Preserve the exact rim boundary for the cauldron test. Adding
    // the inset to -59.00001 would round the feet into the next cell.
    auto bounds = inset;
    if (newer(ctx)) bounds.min_y = feet.y;
    cells(bounds, [&](BlockPos cell) {
        const auto s = read(ctx, cell);
        if (s.is_air()) return;
        const auto name = name_of(s);
        if (name.ends_with("_cauldron")) out.cauldron = true;
        if (cell.y + 1. <= inset.min_y) return;
        if (name == "fire") out.fire = std::max(out.fire, 1);
        if (name == "soul_fire") out.fire = 2;
        if (name == "campfire" || name == "soul_campfire") {
            for (const auto& [key, value] : registry::properties(*physics::registry_state_of(s)))
                if (key == "lit" && value == "true") out.campfire = std::max(out.campfire, name == "campfire" ? 1 : 2);
        }
        if (name == "powder_snow") out.snow = true;
        if (name == "cobweb") out.web = true;
        if (name == "cactus") out.cactus = true;
        if (name == "wither_rose") out.rose = true;
        if (name == "sweet_berry_bush") {
            out.bush = true;
            for (const auto& [key, value] : registry::properties(*physics::registry_state_of(s)))
                if (key == "age" && value != "0") out.grown = true;
        }
    });
    // The fluid test uses a larger inset than fire and cactus contacts.
    const auto box = body(feet, pose).deflate(0.001);
    cells(box, [&](BlockPos cell) {
        const auto s = read(ctx, cell);
        if (s.is_air()) return;
        const auto above = read(ctx, cell.relative(contracts::Direction::up));
        const auto reaches = [&](float height) { return height > 0 && cell.y + static_cast<double>(height) >= box.min_y; };
        if (reaches(fluid_height(s, above))) out.water = true;
        if (reaches(lava_height(s, above))) out.lava = true;
    });
    out.submerged = eyes_in_water(ctx, feet, pose);
    return out;
}

bool suffocates(RuleContext& ctx, Vec3 pos, Stance pose) {
    const Vec3 eye{pos.x, pos.y + eye_height(pose), pos.z};
    const auto cell = contracts::block_of(eye);
    const auto state = read(ctx, cell);
    if (state.is_air() || !redstone_conductor(state)) return false;
    for (const auto& b : physics::collision_boxes(state, ctx.bundle().schema.content_release))
        if (eye.x > cell.x + b.min_x && eye.x < cell.x + b.max_x && eye.y > cell.y + b.min_y &&
            eye.y < cell.y + b.max_y && eye.z > cell.z + b.min_z && eye.z < cell.z + b.max_z) return true;
    return false;
}

BlockPos below(Vec3 pos) { return contracts::block_of({pos.x, pos.y - 0.2, pos.z}); }

// Prefer the support under the center of the player, then the nearest
// under the edges of the box (a magma block can hurt at its edge).
BlockState support(RuleContext& ctx, Vec3 pos) {
    const auto middle = below(pos);
    BlockState best = read(ctx, middle);
    const auto bears = [&](BlockState s) {
        return !physics::collision_boxes(s, ctx.bundle().schema.content_release).empty();
    };
    if (bears(best)) return best;
    double distance = 2;
    auto box = body(pos).deflate(1e-5);
    box.min_y = box.max_y = middle.y;
    cells(box, [&](BlockPos cell) {
        const auto s = read(ctx, cell);
        const auto d = horizontal({cell.x + 0.5 - pos.x, 0, cell.z + 0.5 - pos.z});
        if (d < distance && bears(s)) {
            best = s;
            distance = d;
        }
    });
    return best;
}

// Burning time and oxygen bonus: no effect or item of its own changes them.
double bonus(RuleContext& ctx, const PlayerInventory& inv, const PlayerAvatar& p, Attribute a) {
    attributes::Instance result{a, {}};
    for (const auto& worn : p.living.worn)
        if (worn.attribute == a && !worn.silent) result.modifiers.push_back(worn.modifier);
    living::add_saved(p.living, result);
    enchanted(ctx.data(), inv, p, [&](std::size_t i, const enchantments::Effects& e, std::int32_t level) {
        for (const auto& mod : e.attributes)
            if (mod.attribute == a) result.modifiers.push_back({mod.ids[i], mod.amount.at(level), mod.operation});
    });
    return attributes::value(result);
}

living::Defense defense(RuleContext& ctx, const PlayerInventory& inv, const PlayerAvatar& p, Harm harm,
                        bool direct = false, std::string_view projectile_owner = {}, LivingSource actor = {}) {
    const auto rule = living::damage_rule(harm);
    living::Defense out{p.game_mode, rule.empty() || ctx.game_rule(rule) != 0};
    const auto* data = ctx.data();
    out.immune = p.loading != 0;
    if (!out.enabled || out.immune || !data) return out;
    const bool splash = direct && harm == Harm::magic;
    const auto type = actor.smash ? "minecraft:mace_smash" :
                      splash ? "minecraft:indirect_magic" : damage_type(ctx, harm);
    enchantments::DamageContext source{type};
    if (harm == Harm::arrow) source = {type, false, "minecraft:player", projectile_owner, "minecraft:arrow"};
    else if (harm == Harm::trident) source = {type, false, "minecraft:player", projectile_owner, "minecraft:trident"};
    else if (harm == Harm::fireworks) source = {type, false, "minecraft:player", "minecraft:player", "minecraft:firework_rocket"};
    else if (harm == Harm::explosion || harm == Harm::player_explosion) {
        // Creepers and withers are their own detonators. A projectile
        // remains the direct source even when it has lost its shooter.
        const auto attacker = actor.human ? "minecraft:player" : actor.kind;
        source = {type, projectile_owner.empty() && !attacker.empty(), "minecraft:player", attacker,
                  projectile_owner.empty() ? attacker : projectile_owner};
    } else if (harm == Harm::fireball || harm == Harm::unattributed_fireball || harm == Harm::dragon_breath ||
             harm == Harm::wind_charge || harm == Harm::spit || harm == Harm::wither_skull || harm == Harm::mob_projectile)
        source = {type, false, "minecraft:player", actor.human ? "minecraft:player" : actor.kind,
                  harm == Harm::dragon_breath ? "minecraft:area_effect_cloud" : projectile_owner};
    else if (harm == Harm::guardian_ray || (harm == Harm::thorns && !actor.kind.empty() && !actor.human))
        source = {type, true, "minecraft:player", actor.kind, actor.kind};
    else if (harm == Harm::sonic_boom) source = {type, true, "minecraft:player", "minecraft:warden", "minecraft:warden"};
    else if (splash) source = {type, false, "minecraft:player", "minecraft:player", "minecraft:potion"};
    else if (direct) source = {type, true, "minecraft:player", "minecraft:player", "minecraft:player"};
    const bool bypass = std::ranges::binary_search(data->damage_bypassing_enchantments, type);
    enchanted(data, inv, p, [&](std::size_t, const enchantments::Effects& e, std::int32_t level) {
        for (const auto& req : e.immunity)
            if (!req || req->matches(source)) out.immune = true;
        if (bypass) return;
        for (const auto& v : e.protection)
            if (!v.requirement || v.requirement->matches(source)) out.protection = v.operation.apply(out.protection, level, {});
    });
    return out;
}

} // namespace

physics::Aabb body(Vec3 feet, Stance pose) noexcept {
    return physics::box_at(feet, tall(0.6, pose),
                           tall(pose == gliding || pose == crawling || pose == spinning ? 0.6 : pose == crouching ? 1.5 : 1.8, pose));
}

Stance Pose::id() const { return {forced ? forced : sneaking ? crouching : 0, scale}; }

float scale(const LivingState& s) {
    return s.keeps_attributes() ? static_cast<float>(living::attribute(s, Attribute::scale)) : 1.f;
}

Stance stance(const PlayerAvatar& p, std::int32_t pose) { return {pose, scale(p.living)}; }

std::int32_t forced_pose(Vec3 feet, const physics::ShapeAt& shapes, float scale) {
    // All three boxes share a base. Only shapes touching the standing
    // box can obstruct either shorter pose.
    const auto standing = body(feet, {0, scale}).deflate(1e-7);
    const auto low = body(feet, {crouching, scale}).deflate(1e-7);
    const auto crawl = body(feet, {crawling, scale}).deflate(1e-7);
    const auto obstacles = physics::colliders(standing, shapes);
    if (obstacles.empty()) return 0;
    auto pose = crouching;
    for (const auto& cell : obstacles) {
        for (const auto& box : cell.boxes) {
            if (box.intersects(crawl)) return 0;
            if (box.intersects(low)) pose = crawling;
        }
    }
    return pose;
}

bool on_ladder(RuleContext& ctx, Vec3 feet) {
    constexpr std::string_view climbable[]{"ladder", "vine", "scaffolding", "weeping_vines", "weeping_vines_plant",
                                            "twisting_vines", "twisting_vines_plant", "cave_vines", "cave_vines_plant"};
    const auto name = name_of(read(ctx, contracts::block_of(feet)));
    return std::ranges::find(climbable, name) != std::end(climbable);
}

bool can_crit(RuleContext& ctx, const PlayerAvatar& p) {
    static const auto blindness = effects::id("blindness").value();
    if (p.on_ground || p.fall_distance <= 0 || living::amplifier(p.living, blindness)) return false;
    return !on_ladder(ctx, p.position) && !contact(ctx, p.position).water;
}

// Unbreaking spares individual points. Keep a single traced random use
// per effect even for very large hits.
std::int32_t wear(RuleContext& ctx, const ItemStack& stack, std::int32_t amount) {
    if (!item_wear::limit(stack)) return 0;
    const auto* data = ctx.data();
    const auto* info = items::info(stack.item);
    if (!data || !data->enchantments_of || !info) return amount;
    for (const auto& [id, level] : data->enchantments_of(stack.components, false)) {
        const auto it = data->enchantment_effects.find(id);
        if (it == data->enchantment_effects.end()) continue;
        for (const auto& d : it->second.item_damage) {
            if (!amount || (d.requirement && !d.requirement->matches(info->name))) continue;
            if (d.change) {
                float value{};
                const auto work = [&](const std::function<float()>& draw) { value = d.change->apply(static_cast<float>(amount), level, draw); };
                if (d.change->draws())
                    (void)ctx.random_draws([&](LevelRandom& random) {
                        work([&] { return random.next_float(); });
                        return 0;
                    });
                else work({});
                amount = value >= 1 ? static_cast<std::int32_t>(std::min(value, 1e9f)) : 0;
                continue;
            }
            const auto chance = d.chance.at(level);
            amount -= ctx.random_draws([&](LevelRandom& random) {
                std::int32_t spared = 0;
                for (int i = 0; i < amount; ++i)
                    if (random.next_float() < chance) ++spared;
                return spared;
            });
        }
    }
    return amount;
}

// Resolve durability in command order, including breakage before a later
// attack in this tick. Unbreaking pays for individual points of damage.
void damage_slot(RuleContext& ctx, PlayerInventory& inv, std::uint8_t slot, std::int32_t amount) {
    auto& stack = inv.slots[slot];
    if (!amount || stack.empty() || !survival_like(inv.avatar->game_mode)) return;
    const auto lost = player::wear(ctx, stack, amount);
    const auto item = stack.item;
    if (detail::criteria::wear_slot(ctx, inv, slot, lost) && stack.empty()) statistics::item(ctx, inv, statistics::broken, item);
}

// A missing component and a present component with no effects are
// distinct. Only the item registry can resolve a modified stack.
static std::optional<GameData::DeathProtection> protection_of(const GameData* data, const ItemStack& stack) {
    if (data && data->death_protection_of) return data->death_protection_of(stack);
    if (stack.item != items::totem_of_undying || !stack.components.empty()) return {};
    return food::totem();
}

// A failed trial with a supporting block sends a tentative position
// followed by the old one. Never publish that trial as a live presence.
static std::optional<Vec3> landing(RuleContext& ctx, contracts::PlayerKey key, Vec3 origin, float diameter,
                                   std::vector<Vec3>& rejected) {
    if (!std::isfinite(diameter) || diameter <= 0) return {};
    const auto& shape = ctx.world();
    const auto pose = ctx.player_pose(key);
    const physics::ShapeAt shapes = [&](BlockPos b) { return physics::collision_boxes(read(ctx, b), b, ctx.bundle()); };
    for (int attempt = 0; attempt < 16; ++attempt) {
        auto to = ctx.random_draws([&](LevelRandom& r) {
            const auto offset = [&] { return (r.next_double() - .5) * diameter; };
            return Vec3{origin.x + offset(), origin.y + offset(), origin.z + offset()};
        });
        if (!contracts::within_border(to)) continue;
        to.y = std::clamp(to.y, static_cast<double>(shape.min_y), static_cast<double>(shape.min_y + shape.height - 1));
        auto at = contracts::block_of(to);
        if (!ctx.chunk_generation(contracts::chunk_of(at))) continue;
        // Drop by whole blocks, retaining the sampled fractional height.
        while (at.y > shape.min_y && shapes(at.relative(contracts::Direction::down)).empty()) {
            --at.y;
            to.y -= 1;
        }
        if (at.y <= shape.min_y) continue;
        const auto area = body(to, pose).deflate(1e-7);
        bool dry = true;
        cells(area, [&](BlockPos cell) {
            if (!dry) return;
            if (!contracts::within_border(cell) || !ctx.chunk_generation(contracts::chunk_of(cell))) {
                dry = false;
                return;
            }
            const auto state = read(ctx, cell);
            if (state.is(BlockType::water) || is_lava(state) || waterlogged_block(state)) dry = false;
        });
        if (dry && physics::colliders(area, shapes).empty()) return to;
        rejected.push_back(to);
    }
    return {};
}
static bool protect(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p, Harm harm) {
    if (harm == Harm::void_ || harm == Harm::kill || ctx.bundle().rules->id != contracts::portal_rules) return false;
    const auto main = static_cast<std::uint8_t>(contracts::hotbar_first + p.held);
    for (auto slot : {main, contracts::offhand_slot}) {
        auto& stack = inv.slots[slot];
        if (stack.empty()) continue;
        auto actions = protection_of(ctx.data(), stack);
        if (!actions) continue;

        ctx.credit(inv.player, {"minecraft:used_totem", {}, {}, stack});
        // Charge exactly one hand, even if another would also qualify.
        // Resolve effects against a live player, before death cleanup.
        if (!--stack.count) stack = {};
        detail::record_slot(ctx, inv, slot);
        p.living.dead = false;
        p.living.health = 1;
        food::Protection activation{p.position, {}, {}, p.living.effects};
        activation.actions.reserve(actions->size());
        for (auto& action : *actions) {
            if (!food::apply_action(ctx, p, action)) continue;
            if (const auto* hop = std::get_if<food::Teleport>(&action)) {
                auto& rejected = activation.rejected.emplace_back();
                const auto to = landing(ctx, inv.player, p.position, hop->diameter, rejected);
                activation.landings.push_back(to);
                if (to) {
                    p.position = *to;
                    p.fall_distance = 0;
                    p.on_ground = false;
                    ctx.relocate_player(inv.player, *to);
                }
            }
            activation.actions.push_back(std::move(action));
        }
        living::finish_tick(p.living);
        ctx.record(contracts::TraceKind::death_protection, contracts::block_of(activation.origin),
                   inv.player.hi, inv.player.lo, slot == contracts::offhand_slot);
        ctx.attach_protection(std::move(activation));
        return true;
    }
    return false;
}

static void record_hurt(RuleContext& ctx, const PlayerInventory& inv, const PlayerAvatar& p, Harm harm,
                        bool fresh, bool lethal, double distance = 0, float amount = 0, bool sound_only = false,
                        std::optional<BlockPos> source = {}) {
    if ((!fresh && !lethal && !sound_only) || !contracts::has_player_rules(ctx.bundle().rules->id)) return;
    auto flags = static_cast<std::uint64_t>(harm);
    if (fresh) flags |= contracts::hurt_event::fresh;
    if (lethal) flags |= contracts::hurt_event::killed;
    if (harm == Harm::fall) {
        if (sound_only) flags |= contracts::hurt_event::sound_only;
        if (distance > 5) flags |= contracts::hurt_event::long_fall;
        if (amount > 4) flags |= contracts::hurt_event::big_fall;
    }
    ctx.record(contracts::TraceKind::player_hurt, source.value_or(contracts::block_of(p.position)), inv.player.hi, inv.player.lo, flags);
}

bool vulnerable(RuleContext& ctx, const PlayerInventory& inv, const PlayerAvatar& p, Harm harm, float amount) {
    auto copy = p.living;
    return living::hurt(copy, harm, amount, living::equipped(inv.slots, p.held), defense(ctx, inv, p, harm)).applied;
}

living::Hit hit(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p, Harm harm, float amount, bool direct,
                double fall_distance, std::optional<BlockPos> source, std::string_view projectile_owner, LivingSource actor) {
    if (p.living.dead) return {};
    if (actor.human && !ctx.host_rules().pvp) return {};
    // The source cue still identifies the skull for viewers, but a stray
    // skull's magic has no attacker or potion.
    const bool stray = harm == Harm::magic && projectile_owner == "minecraft:wither_skull";
    auto protection = defense(ctx, inv, p, harm, direct && !stray, projectile_owner, actor);
    protection.armor_adjustment = actor.armor_adjustment;
    auto result = living::hurt(p.living, harm, amount, living::equipped(inv.slots, p.held), protection);
    if (result.applied && actor.id != entity::Uuid{} && ctx.bundle().rules->id == contracts::portal_rules) {
        auto& previous = inv.profile.contact;
        previous.attacker = actor.id;
        previous.elapsed = 0;
        if (actor.human) {
            previous.player = {actor.id.high, actor.id.low};
            previous.credit = player_credit_ticks;
        }
    }
    if (result.lethal && protect(ctx, inv, p, harm)) result.lethal = false;
    if (result.applied && inv.shoulder_mask && !inv.shoulder_delay) inv.shoulder_release = true;
    if (result.applied)
        vibration::player_event(ctx, result.lethal ? vibration::Event::entity_die : vibration::Event::entity_damage,
                                p.position, inv.player);
    const bool splash = direct && harm == Harm::magic && !stray;
    const auto type = actor.smash ? "minecraft:mace_smash" :
                      splash ? "minecraft:indirect_magic" : damage_type(ctx, harm);
    if (result.applied && ctx.bundle().rules->id == contracts::portal_rules) {
        const auto source_type = harm == Harm::explosion || stray ? std::string_view{} :
                                 actor.human ? std::string_view{"minecraft:player"} :
                                 actor.kind.empty() ? projectile_owner : actor.kind;
        const auto projectile = harm == Harm::explosion || harm == Harm::player_explosion ?
                                    (projectile_owner.empty() ? source_type : projectile_owner) :
                                harm == Harm::fireball || harm == Harm::unattributed_fireball || harm == Harm::wind_charge || harm == Harm::spit || harm == Harm::wither_skull || harm == Harm::mob_projectile ? projectile_owner :
                                harm == Harm::dragon_breath ? std::string_view{"minecraft:area_effect_cloud"} :
                                harm == Harm::arrow ? std::string_view{"minecraft:arrow"} :
                                harm == Harm::trident ? std::string_view{"minecraft:trident"} :
                                harm == Harm::fireworks ? std::string_view{"minecraft:firework_rocket"} :
                                splash ? std::string_view{"minecraft:potion"} : source_type;
        statistics::received(ctx, inv, result.statistics);
        Criterion event{.trigger = "minecraft:entity_hurt_player", .type = source_type, .direct = projectile,
                        .damage = type, .dealt = amount, .taken = result.health_lost + result.absorbed};
        ctx.credit(inv.player, event);
        if (result.lethal && !source_type.empty()) {
            statistics::count(ctx, inv, statistics::killed_by, source_type);
            event.trigger = "minecraft:entity_killed_player";
            ctx.credit(inv.player, event);
        }
        if (actor.human && actor.id != entity::Uuid{inv.player.hi, inv.player.lo}) {
            const contracts::PlayerKey owner{actor.id.high, actor.id.low};
            if (result.lethal && ctx.presence_of(owner))
                statistics::defeat(ctx, ctx.player(owner), "minecraft:player", inv.profile.command_name);
            event.type = "minecraft:player";
            event.at = contracts::block_of(p.position);
            event.target = p.position;
            ctx.attack_credit({actor.id.high, actor.id.low}, std::move(event), result.lethal);
        }
    }
    // Direct attacks carry both identities in their own strike records.
    if (!direct) {
        // Client/drown: landing still sounds to nearby players when the
        // rule suppresses the hit. An explicit damage command is no landing.
        const bool landing = harm == Harm::fall && fall_distance > 0 && !protection.enabled;
        record_hurt(ctx, inv, p, harm, result.fresh, result.lethal, fall_distance, amount, landing, source);
    }
    exhaust(p, result.exhaustion);
    if (!result.armor_wear) return result;
    const auto use = [&](std::uint8_t slot, std::int32_t amount) {
        auto& piece = inv.slots[slot];
        // Test resistance before drawing any Unbreaking samples.
        if (!equipment::worn_down(piece, 1, ctx, type)) return;
        const auto after = equipment::worn_down(piece, wear(ctx, piece, amount), false);
        if (!after) return;
        if (after->empty()) statistics::item(ctx, inv, statistics::broken, piece.item);
        piece = *after;
        detail::record_slot(ctx, inv, slot);
    };
    if (result.helmet_wear) use(5, result.helmet_wear);
    for (std::uint8_t slot = 5; slot <= 8; ++slot) use(slot, result.armor_wear);
    return result;
}

namespace {
void hunger(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p) {
    auto& s = p.living;
    const auto difficulty = ctx.difficulty();
    const bool natural = ctx.game_rule("naturalRegeneration");
    const bool current = ctx.bundle().rules->id == contracts::portal_rules;
    // Peaceful feeds before hunger takes its turn, so the first point of food
    // resets a starving player's timer in the same tick (survival/recovery).
    if (current && !difficulty && natural && !s.dead) {
        if (s.ticks_alive % 20 == 0) {
            living::heal(s, 1);
            p.saturation = std::min(p.saturation + 1, 20.0f);
        }
        if (s.ticks_alive % 10 == 0) p.food = std::min(p.food + 1, 20);
        p.saturation = std::min(p.saturation, static_cast<float>(p.food));
    }
    if (p.exhaustion > 4) {
        p.exhaustion -= 4;
        if (p.saturation > 0) p.saturation = std::max(p.saturation - 1, 0.0f);
        else if (difficulty != 0) p.food = std::max(p.food - 1, 0);
    }
    const bool regenerate = natural && s.health < living::attribute(s, Attribute::max_health);
    if (regenerate && p.food >= 18) {
        const bool fast = p.food == 20 && p.saturation > 0;
        if (++p.food_timer >= (fast ? 10 : 80)) {
            const auto cost = fast ? std::min(p.saturation, 6.0f) : 6.0f;
            living::heal(s, cost / 6);
            p.exhaustion = std::min(p.exhaustion + cost, 40.0f);
            p.food_timer = 0;
        }
    } else if (!p.food) {
        if (++p.food_timer >= 80) {
            if (s.health > 10 || difficulty == 3 || (difficulty == 2 && s.health > 1)) hit(ctx, inv, p, Harm::starve, 1);
            p.food_timer = 0;
        }
    } else p.food_timer = 0;
    if (!current && !difficulty && !s.dead) {
        if (regenerate && s.ticks_alive % 20 == 0) living::heal(s, 1);
        if (p.food < 20 && s.ticks_alive % 10 == 0) ++p.food;
    }
}

// A motion-blocking roof or a fluid above the player shelters them.
// Check the column at the top of the box. If that path is blocked,
// the path up from their feet is blocked too.
void vessel(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p, Pose pose, bool creative,
            const std::optional<Vec3>& previous) {
    using namespace contracts::cauldron_event;
    auto& life = p.living;
    // The liquid and wall boundary uses the entity dimensions widened
    // from floats. In particular, x=.425 barely overlaps the near rim.
    const auto height = static_cast<float>(body({}, pose.id()).max_y);
    const auto shape = physics::box_at(p.position, .6f, height);
    const auto contact = detail::cauldron_contact(ctx, shape, life.fire_ticks > 0, true, previous);
    const auto record = [&](Action action) {
        ctx.record(contracts::TraceKind::cauldron_contact, contracts::block_of(p.position), inv.player.hi, inv.player.lo,
                   payload(action, p.position));
    };
    if (contact.extinguished) {
        life.fire_ticks = damage::not_burning;
        record(Action::player_extinguished);
    }
    if (creative) {
        life.fire_ticks = contact.in_lava ? 1 : damage::not_burning;
    } else if (contact.in_lava) {
        // Heat acts as block contact. It does not make the player swim,
        // halve their fall distance or suppress periodic fire damage.
        const auto result = hit(ctx, inv, p, Harm::lava, 4);
        // A due fire pulse may already own the hurt animation. The
        // additional damage still sounds, even inside the hurt window.
        if (result.applied && !result.fresh && !result.lethal)
            ctx.record(contracts::TraceKind::player_hurt, contracts::block_of(p.position),
                       inv.player.hi, inv.player.lo, static_cast<unsigned>(Harm::lava));
        if (result.applied) record(Action::player_lava);
        if (!life.dead)
            life.fire_ticks = std::min(32767, damage::touch_lava(life.fire_ticks, bonus(ctx, inv, p, Attribute::burning_time)));
    }
}

// The server evolves its own vertical velocity while the next client
// position is pending. A collision resets inertia without changing the
// reported feet, so a short gap can be crossed repeatedly while idle.
void vertical_step(RuleContext& ctx, PlayerAvatar& p, Pose pose, const Contact& c) {
    if (p.on_ground || p.sleeping_at || p.awaiting_credits || c.lava) {
        p.vertical_motion = 0;
        return;
    }
    double v = p.vertical_motion;
    if (v != 0) {
        const physics::ShapeAt shapes = [&](BlockPos b) {
            return physics::collision_boxes(read(ctx, b), b, ctx.bundle());
        };
        if (physics::collide(body(p.position, pose.id()), {0, v, 0}, shapes).y != v) v = 0;
    }
    static const auto slow = effects::id("slow_falling").value();
    const auto own = living::attribute(p.living, Attribute::gravity);
    const double gravity = living::amplifier(p.living, slow) ? std::min(own, .01) : own;
    // The gravity of a player can be changed up to a fall of 49 blocks a tick,
    // or upwards. A saved one falls at most 4, which the usual never reaches.
    p.vertical_motion = std::clamp(c.water ? v * .8f - gravity / 16 : (v - gravity) * .98f, -4., 0.);
}

// The first frame in water is audible even for a crouching player.
// Keep it separate from the distance accumulated between step sounds.
void water_entry(RuleContext& ctx, const PlayerInventory& inv, PlayerAvatar& p, bool wet) {
    if (wet && !p.stride.wet) vibration::player_event(ctx, vibration::Event::splash, p.position, inv.player);
    p.stride.wet = wet;
}

void footsteps(RuleContext& ctx, const PlayerInventory& inv, PlayerAvatar& p, Pose pose, Vec3 delta,
               bool landed, bool wet) {
    if (p.game_mode == 3) return;
    water_entry(ctx, inv, p, wet);
    if (pose.sneaking) {
        const auto floor = landed && !wet ? read(ctx, below(p.position)) : blocks::air();
        if (!floor.is_air() && !floor.is_unloaded() && !floor.is(BlockType::water) && !is_lava(floor) && !vibration::dampens(floor))
            vibration::avoided(ctx, p.position, inv.player);
        return;
    }
    if (p.on_ground && delta != Vec3{})
        if (const auto floor = read(ctx, below(p.position)); floor.is(BlockType::other)) detail::light_ore(ctx, below(p.position), floor);
    auto& stride = p.stride;
    const auto length = horizontal(delta) + (delta.y != 0 && on_ladder(ctx, p.position) ? delta.y * delta.y : 0.);
    stride.distance += .6f * static_cast<float>(std::sqrt(length));
    // Keep wet/air transitions and the fractional distance if the float
    // counter would lose single-step precision in a very long session.
    if (stride.distance >= 0x1p20f) {
        stride.distance -= 0x1p19f;
        stride.next = std::max(1, stride.next - (1 << 19));
    }
    if (!landed && stride.distance <= stride.next) return;
    const auto floor = read(ctx, below(p.position));
    const bool solid = !floor.is_air() && !floor.is_unloaded() && !floor.is(BlockType::water) && !is_lava(floor);
    const bool quiet = vibration::dampens(floor);
    if (landed && !wet && !quiet && solid)
        vibration::player_event(ctx, vibration::Event::hit_ground, p.position, inv.player);
    if (stride.distance > stride.next && (solid || wet)) {
        stride.next = static_cast<std::int32_t>(stride.distance) + 1;
        if (!quiet)
            vibration::player_event(ctx, solid ? vibration::Event::step : vibration::Event::swim, p.position, inv.player);
    }
}

void environment(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p, Pose pose, bool raining,
                 const std::optional<Vec3>& previous) {
    auto& s = p.living;
    const auto c = contact(ctx, p.position, pose.id());
    if (ctx.bundle().rules->id == contracts::portal_rules) water_entry(ctx, inv, p, c.water);
    if (!p.glide && ctx.bundle().rules->id == contracts::portal_rules) vertical_step(ctx, p, pose, c);
    const auto burn = [&] {
        const auto b = damage::burn(s.fire_ticks);
        s.fire_ticks = b.ticks;
        if (b.hurts && !c.lava) hit(ctx, inv, p, Harm::on_fire, 1);
    };
    const auto blocks = [&] {
        if (s.dead) return;
        if (c.cauldron) vessel(ctx, inv, p, pose, false, previous);
        if (s.dead) return;
        if (c.fire) {
            const auto time = bonus(ctx, inv, p, Attribute::burning_time);
            s.fire_ticks = std::min(32767, damage::touch_fire(s.fire_ticks, ctx.random_float() < 0.5f, time));
            hit(ctx, inv, p, c.fire == 2 ? Harm::soul_fire : Harm::in_fire, static_cast<float>(c.fire));
        } else s.fire_ticks = damage::out_of_fire(s.fire_ticks);
        // Sneaking does not help here, unlike on magma (creatures/player_contact).
        if (c.campfire && ctx.bundle().rules->id == contracts::portal_rules) hit(ctx, inv, p, Harm::campfire, static_cast<float>(c.campfire));
        if (c.cactus) hit(ctx, inv, p, Harm::cactus, 1);
        if (c.rose && ctx.bundle().rules->id == contracts::portal_rules) detail::roses::touch(ctx, p);
        if (p.on_ground && !pose.sneaking && name_of(support(ctx, p.position)) == "magma_block")
            hit(ctx, inv, p, Harm::hot_floor, 1);
    };
    const auto lava = [&] {
        if (!c.lava || s.dead) return;
        hit(ctx, inv, p, Harm::lava, 4);
        if (!s.dead) s.fire_ticks = std::min(32767, damage::touch_lava(s.fire_ticks, bonus(ctx, inv, p, Attribute::burning_time)));
    };
    const auto water = [&] {
        if (c.water && !s.dead && s.fire_ticks > 0) s.fire_ticks = damage::not_burning;
    };
    // client/fire: entering water cancels a due burn on 1.21.4 only.
    if (newer(ctx)) {
        burn();
        blocks();
        lava();
        water();
    } else {
        water();
        burn();
        lava();
        blocks();
    }
    if (s.dead) return;
    // Client/fire: rain puts the player out after any burn due this
    // tick, as soon as the rain becomes visible.
    if (raining && s.fire_ticks > 0) {
        const auto biome = ctx.biome_at(contracts::block_of(p.position));
        if (exposed_to_rain(ctx.bundle(), ctx.dimension(), p.position, pose.id(),
                            [&](BlockPos cell) { return read(ctx, cell); }, biome, ctx.overworld_sea_level(),
                            ctx.overworld_weather(biome))) s.fire_ticks = damage::not_burning;
    }
    if (c.lava) p.fall_distance *= 0.5;
    if (p.position.y < ctx.world().min_y - 64.0) hit(ctx, inv, p, Harm::void_, 4);
    if (suffocates(ctx, p.position, pose.id())) hit(ctx, inv, p, Harm::in_wall, 1);
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        // Measured on both official servers: by the feet, not the box.
        const auto& border = ctx.world_border();
        const auto beyond = -ctx.border().distance(p.position.x, p.position.z) - border.buffer;
        if (beyond > 0 && border.damage > 0)
            hit(ctx, inv, p, Harm::outside_border, static_cast<float>(
                std::clamp(std::floor(beyond * border.damage), 1.0, static_cast<double>(std::numeric_limits<float>::max()))));
        if (!s.dead && !on_ladder(ctx, p.position) &&
            detail::crammed(ctx, body(p.position, pose.id()), {}, inv.player, {}))
            hit(ctx, inv, p, Harm::cramming, detail::cramming_wound);
    }
    if (s.dead) return;

    static const auto breathing = effects::id("water_breathing").value(), conduit = effects::id("conduit_power").value();
    const bool losing = c.submerged && !living::amplifier(s, breathing) && !living::amplifier(s, conduit);
    const auto oxygen = losing ? bonus(ctx, inv, p, Attribute::oxygen_bonus) : 0.0;
    if (oxygen <= 0 || ctx.random_float() < 1.0 / (1.0 + oxygen)) {
        const auto b = damage::breathe(s.air, losing);
        s.air = b.air;
        if (b.drowns) hit(ctx, inv, p, Harm::drown, 2);
    }
    if (s.dead) return;
    bool leather = false;
    for (std::uint8_t i = 5; c.snow && i <= 8; ++i) {
        const auto& stack = inv.slots[i];
        const auto* piece = stack.empty() ? nullptr : equipment::wearable(stack.item);
        if (piece && equipment::inventory_slot(piece->slot, p.held) == i && piece->sound == equipment::EquipSound::leather)
            leather = true;
    }
    s.frozen_ticks = damage::frost(s.frozen_ticks, c.snow && !leather);
    if (s.frozen_ticks == damage::frozen_max && s.ticks_alive % 40 == 0) hit(ctx, inv, p, Harm::freeze, 1);
}
} // namespace

// Both official servers accept a glide of 300 squared blocks per tick and
// any other move of 100. Two game rules lift the check, one for glides alone.
// Circuit still ends such a move within the widest view, so that a client
// cannot choose how much of the world one packet reads.
double furthest_move(const contracts::VersionBundle& bundle, const PlayerAvatar& p, const RuleValue& rule) {
    if (bundle.rules->id != contracts::portal_rules) return 100;
    if (rule("disablePlayerMovementCheck") || (p.glide && rule("disableElytraMovementCheck")))
        return widest_move * widest_move;
    return p.glide ? 300 : 100;
}

bool refuses(const PlayerAvatar& p, Vec3 to, Stance pose, const physics::ShapeAt& shapes, double furthest) {
    const auto delta = between(p.position, to);
    return delta.x * delta.x + delta.y * delta.y + delta.z * delta.z > furthest || blocked(p, to, delta, pose, shapes);
}

Result<void> move(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p, Vec3 to, float yaw, float pitch,
                  bool on_ground, bool sprinting, Pose pose) {
    if (p.living.dead || ctx.dimension() != p.dimension) return std::unexpected(ErrorCode::not_usable);
    if (!contracts::within_border(to) || std::abs(to.y) > 4096)
        return std::unexpected(ErrorCode::out_of_bounds);
    if (!std::isfinite(yaw) || !std::isfinite(pitch)) return std::unexpected(ErrorCode::invalid_argument);
    const auto delta = between(p.position, to);
    const auto squared = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
    if (squared > furthest_move(ctx.bundle(), p, [&](std::string_view name) { return ctx.game_rule(name) != 0; }))
        return std::unexpected(ErrorCode::out_of_reach);
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(to)))) return std::unexpected(ErrorCode::unloaded_chunk);
    if (blocked(p, to, delta, pose.id(), [&](BlockPos b) {
            return physics::collision_boxes(read(ctx, b), b, ctx.bundle());
        })) return std::unexpected(ErrorCode::occupied);

    if (p.on_ground && !on_ground && delta.y > 0) {
        exhaust(p, sprinting ? 0.2f : 0.05f);
        statistics::award(ctx, inv, "minecraft:jump");
    }
    p.position = to;
    p.yaw = yaw;
    p.pitch = std::clamp(pitch, -90.0f, 90.0f);
    p.on_ground = on_ground;
    if (on_ground) {
        p.vertical_motion = 0;
        p.glide.reset();
    }
    p.sprinting = sprinting;
    const auto current = ctx.bundle().rules->id == contracts::portal_rules;
    const auto c = survival_like(p.game_mode) || (current && squared > 0) ? contact(ctx, to, pose.id()) : Contact{};
    if (current && squared > 0) {
        const bool landed = on_ground && (p.fall_distance > 0 || (newer(ctx) && delta.y < 0));
        footsteps(ctx, inv, p, pose, delta, landed, c.water);
        const auto measure = [&](std::string_view what, double length, int threshold = 0) {
            const auto amount = static_cast<std::int32_t>(std::lround(length * 100.));
            if (amount > threshold) statistics::award(ctx, inv, what, amount);
        };
        if (c.submerged) measure(sprinting ? "minecraft:swim_one_cm" : "minecraft:walk_under_water_one_cm",
                                 std::sqrt(squared));
        else if (c.water) measure("minecraft:walk_on_water_one_cm", std::sqrt(horizontal(delta)));
        else if (delta.y > 0 && on_ladder(ctx, to)) measure("minecraft:climb_one_cm", delta.y);
        else if (on_ground) measure(sprinting ? "minecraft:sprint_one_cm" :
                                    pose.sneaking ? "minecraft:crouch_one_cm" : "minecraft:walk_one_cm",
                                    std::sqrt(horizontal(delta)));
        else if (p.glide) measure("minecraft:aviate_one_cm", std::sqrt(squared));
        else measure("minecraft:fly_one_cm", std::sqrt(horizontal(delta)), 25);
    }
    // A player who builds falls without harm, but still tramples fields.
    const bool harmless = !survival_like(p.game_mode);
    if (p.game_mode == 3 || (harmless && (!current || inv.profile.flying))) {
        p.fall_distance = 0;
        return {};
    }
    const auto cm = [](double d) { return static_cast<float>(std::lround(std::sqrt(d) * 100.0)); };
    if (harmless) {}
    else if (c.submerged) exhaust(p, 0.01f * cm(squared) * 0.01f);
    else if (c.water) exhaust(p, 0.01f * cm(horizontal(delta)) * 0.01f);
    else if (on_ground && sprinting) exhaust(p, 0.1f * cm(horizontal(delta)) * 0.01f);

    static const auto slow = effects::id("slow_falling").value();
    if (!harmless && c.grown && (delta.x != 0 || delta.z != 0)) hit(ctx, inv, p, Harm::sweet_berry_bush, 1);
    // Whoever is in one of these at the end of a turn has stopped falling
    // (survival/soft_falls).
    const bool held = current && (c.snow || c.web || on_ladder(ctx, to));
    if (c.water || c.bush || held || (delta.y < 0 && living::amplifier(p.living, slow))) {
        p.fall_distance = 0;
        return {};
    }
    // client/falls and client/attribute_rules: 1.21.8 includes the move
    // that lands and rounds down, 1.21.4 excludes it and rounds up.
    if (delta.y < 0 && (!on_ground || newer(ctx))) p.fall_distance -= delta.y;
    if (on_ground) {
        const auto distance = std::exchange(p.fall_distance, 0.0);
        if (current && !harmless && distance >= 2.)
            statistics::award(ctx, inv, "minecraft:fall_one_cm", static_cast<std::int32_t>(
                std::lround(std::min(distance * 100., static_cast<double>(INT32_MAX)))));
        const auto floor = read(ctx, below(to));
        if (distance <= 0) return {};
        if (current && contracts::within_border(below(to))) detail::tread::land(ctx, below(to), distance, inv.player);
        // Slime takes the whole fall, also from who sneaks (survival/egg_steps).
        if (harmless || (floor.is(BlockType::slime_block) && (current || !pose.sneaking))) return {};
        const auto landing = current ? detail::landing_on(name_of(floor), detail::spike(floor), newer(ctx)) : detail::Landing{};
        const auto safe = living::attribute(p.living, Attribute::safe_fall_distance);
        const auto amount = detail::fall_points(distance * landing.share + landing.more, safe, newer(ctx),
                                                living::attribute(p.living, Attribute::fall_damage_multiplier) * landing.times);
        if (amount > 0) hit(ctx, inv, p, landing.spike ? Harm::stalagmite : Harm::fall,
                            static_cast<float>(std::min<double>(amount, std::numeric_limits<float>::max())), false, distance);
    }
    return {};
}

Result<void> hurt(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p, Harm harm, float amount) {
    if (p.living.dead || ctx.dimension() != p.dimension) return std::unexpected(ErrorCode::not_usable);
    // The respawn blast needs a block source. A bare PlayerHurt cannot
    // synthesize it or expand the accepted causes of older replays.
    if (static_cast<unsigned>(harm) >= static_cast<unsigned>(Harm::bad_respawn_point) ||
        !std::isfinite(amount) || amount <= 0)
        return std::unexpected(ErrorCode::invalid_argument);
    hit(ctx, inv, p, harm, amount);
    return {};
}

Result<void> effect(RuleContext& ctx, PlayerInventory&, PlayerAvatar& p, std::uint8_t id,
                    std::int32_t amplifier, std::int32_t duration, bool hidden, bool ambient) {
    if (p.living.dead || ctx.dimension() != p.dimension) return std::unexpected(ErrorCode::not_usable);
    if (id >= effects::count || amplifier < 0 || amplifier > 255 || duration < effects::infinite)
        return std::unexpected(ErrorCode::invalid_argument);
    if (!duration) living::clear(p.living, id);
    else living::give(p.living, id, {amplifier, duration, ambient, !hidden, !hidden});
    living::finish_tick(p.living);
    return {};
}

void consume(RuleContext& ctx, PlayerAvatar& p, std::uint16_t item) {
    const auto* c = food::of(item);
    if (!c || p.living.dead) return;
    food::Use meal;
    meal.food = c->food();
    meal.nutrition = c->nutrition;
    meal.saturation = c->saturation();
    meal.effects = c->effects;
    meal.special = c->special;
    food::apply(ctx, p, meal);
}

bool wears_turtle_shell(const PlayerInventory& inv) {
    const auto& head = inv.slots[5];
    return !head.empty() && head.item == items::turtle_helmet;
}

void tick(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& p, TickState input, bool raining) {
    auto& s = p.living;
    if (s.dead) return;
    statistics::tick(ctx, inv, false, p.sleeping_at.has_value());
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        detail::footsteps::player_step(ctx, inv, p);
        detail::shriek::player_turn(inv);
        if (p.game_mode != 3 && !p.sleeping_at) detail::shriek::contact(ctx, inv.player, p.position);
    }
    if (input.pose.sneaking) statistics::award(ctx, inv, "minecraft:sneak_time");
    living::begin_tick(s);
    if (p.loading) --p.loading;
    wear(inv, p, ctx.data());
    // A player's own turn advances both independent clocks, including
    // a frozen player turn. Waiting offline advances neither.
    auto& previous_hit = inv.profile.contact;
    if (previous_hit.credit) --previous_hit.credit;
    else previous_hit.player = {};
    if (previous_hit.attacker != entity::Uuid{} && ++previous_hit.elapsed > player_credit_ticks) {
        previous_hit.attacker = {};
        previous_hit.elapsed = 0;
    }
    if (p.glide && ctx.bundle().rules->id == contracts::portal_rules) {
        detail::glide_turn(ctx, inv, p);
        if (s.dead) return;
        if (p.glide && !p.spin_ticks) input.pose.forced = gliding;
    }
    if (ctx.bundle().rules->id == contracts::portal_rules && p.game_mode != 3 && !p.sleeping_at && !p.vehicle.value)
        detail::tread::stand(ctx, below(p.position), input.pose.sneaking);
    std::optional<Vec3> previous;
    if (input.movement && input.movement->level == ctx.dimension() && input.movement->to == p.position)
        previous = input.movement->from;
    if (inv.shoulder_mask) {
        detail::flight::on_shoulders(ctx, inv);
        if (inv.shoulder_delay) --inv.shoulder_delay;
        const auto c = contact(ctx, p.position, input.pose.id());
        if (!inv.shoulder_delay && (inv.shoulder_release || inv.profile.flying || p.glide || p.sleeping_at ||
            p.game_mode == 3 || p.fall_distance > .5 || c.water || c.snow || c.lava ||
            (previous && p.on_ground && p.position.y - previous->y >= .5)))
            detail::pets::release(ctx, inv);
    }
    if (survival_like(p.game_mode)) environment(ctx, inv, p, input.pose, raining, previous);
    else {
        if (!p.glide) p.vertical_motion = 0;
        if (p.game_mode == 1 && ctx.bundle().rules->id == contracts::portal_rules)
            vessel(ctx, inv, p, input.pose, true, previous);
        else s.fire_ticks = damage::not_burning;
        s.air = damage::breathe(s.air, false).air;
        s.frozen_ticks = damage::frost(s.frozen_ticks, false);
        if (p.game_mode == 1 && ctx.bundle().rules->id == contracts::portal_rules && contact(ctx, p.position, input.pose.id()).rose) detail::roses::touch(ctx, p);
        if (p.position.y < ctx.world().min_y - 64.0) hit(ctx, inv, p, Harm::void_, 4);
    }

    // Client/drown: the shell refreshes even during a creative slot edit.
    if (!s.dead && input.turtle_shell && !eyes_in_water(ctx, p.position, input.pose.id())) {
        static const auto breathing = effects::id("water_breathing").value();
        living::give(s, breathing, {0, 200, false, false, true});
    }

    // client/eat: a final hunger effect can take food before it disappears.
    living::Defense magic{p.game_mode}, wither{p.game_mode};
    magic.immune = wither.immune = p.loading != 0;
    if (!s.effects.empty() && ctx.data()) {
        static const auto harm = effects::id("instant_damage").value(), poison = effects::id("poison").value();
        static const auto decay = effects::id("wither").value();
        if (living::amplifier(s, harm) || living::amplifier(s, poison)) magic = defense(ctx, inv, p, Harm::magic);
        if (living::amplifier(s, decay)) wither = defense(ctx, inv, p, Harm::wither);
    }
    auto result = living::tick_effects(s, magic, wither);
    statistics::received(ctx, inv, result.statistics);
    // Effect iteration must release its iterator before a totem can
    // clear the list and give new effects with their full durations.
    if (result.death && protect(ctx, inv, p, *result.death)) result.death.reset();
    if (result.fresh) record_hurt(ctx, inv, p, *result.fresh, true, result.death == result.fresh);
    if (result.death && result.death != result.fresh) record_hurt(ctx, inv, p, *result.death, false, true);
    exhaust(p, result.exhaustion);
    if (result.nutrition > 0) {
        p.food = std::min(20, p.food + result.nutrition);
        p.saturation = std::min(static_cast<float>(p.food), p.saturation + 2.0f * static_cast<float>(result.nutrition));
    }
    hunger(ctx, inv, p);
    detail::touch_pufferfish(ctx, inv, p, input.pose.id());
    living::finish_tick(s);
}
} // namespace circuit::gameplay::player
