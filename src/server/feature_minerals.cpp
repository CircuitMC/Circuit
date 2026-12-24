// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "density_json.hpp"
#include "ore_deposits.hpp"
#include <algorithm>

namespace circuit::server::features {
namespace {
using namespace density_json;
using contracts::Direction;

struct Replacement {
    Names matches;
    std::optional<Slot> exact;
    std::optional<float> chance;
    Slot output;
    bool any{};
    bool fits(const Materials& table, Slot before) const {
        return any || (exact ? *exact == before : matches.contains(table[before].name));
    }
    bool accepts(const Window& view, Slot before, Stream& random) const {
        return fits(view.plan.materials, before) && (!chance || random.unit() < *chance);
    }
};

Replacement replacement(const Compiler& c, const Json& entry) {
    if (entry.kind() != Kind::object || entry.members().size() != 2) unsupported("deposit target");
    Replacement result;
    result.output = c.state(field(entry, "state"));
    // No feature of either release deposits a fluid, and nothing here records
    // whether one would flow. A spring places fluids.
    if (c.plan.materials[result.output].fluid()) unsupported("deposit of a fluid");
    const auto& target = field(entry, "target");
    const auto& type = text(target, "predicate_type");
    auto size = target.members().size();
    if (type == "minecraft:random_block_match" || type == "minecraft:random_blockstate_match") {
        result.chance = static_cast<float>(number(target, "probability", 0., 1.));
        --size;
    }
    if (type == "minecraft:always_true" && size == 1) result.any = true;
    else if ((type == "minecraft:block_match" || type == "minecraft:random_block_match") && size == 2) {
        const auto& name = text(target, "block");
        if (name.starts_with('#')) unsupported("deposit target block");
        result.matches = c.names(field(target, "block"));
    } else if ((type == "minecraft:blockstate_match" || type == "minecraft:random_blockstate_match") && size == 2)
        result.exact = c.state(field(target, "block_state"));
    else if (type == "minecraft:tag_match" && size == 2) result.matches = c.names(field(target, "tag"), true);
    else unsupported("deposit target predicate");
    return result;
}

Action vein(const Compiler& c, const Json& config, bool scattered) {
    const int size = integer(config, "size", 0, 64);
    const auto& list = field(config, "targets");
    const bool exposure = config.find("discard_chance_on_air_exposure");
    if (config.members().size() != 2u + exposure || list.kind() != Kind::array ||
        list.items().empty() || list.items().size() > 64) unsupported("mineral targets");
    const auto discard = exposure ? static_cast<float>(number(config, "discard_chance_on_air_exposure", 0., 1.)) : 0.f;
    std::vector<Replacement> targets;
    for (const auto& entry : list.items()) targets.push_back(replacement(c, entry));
    // Dirt can replace andesite and andesite cannot replace dirt, whichever of
    // two neighbouring columns the official server decorates first.
    std::uint16_t guard{};
    if (c.plan.official && c.plan.guards.size() < Change::turn - Change::guarded) {
        guard = static_cast<std::uint16_t>(Change::guarded + c.plan.guards.size());
        c.plan.guards.push_back([targets](const Materials& table, Slot before) {
            return std::ranges::any_of(targets, [&](const auto& target) { return target.fits(table, before); });
        });
    }
    return [size, scattered, discard, guard, targets = std::move(targets)](Window& view, Site p, Stream& random) {
        bool done = false;
        const auto visit = [&](int x, int y, int z) {
            const Site q{x, y, z};
            if (!view.inside(q)) return;
            view.consume();
            const Slot before = view.get(q);
            for (const auto& target : targets) {
                if (!target.accepts(view, before, random)) continue;
                if ((discard >= 1.f || (discard > 0.f && random.unit() < discard)) &&
                    std::ranges::any_of(contracts::all_directions, [&](Direction d) { return view.at(q.relative(d)).air; }))
                    continue;
                view.put(q, target.output, guard);
                done = true;
                break;
            }
        };
        OreGround ground;
        if (view.plan.official) ground = [&](int reach, int low) {
            for (int x = p.x - reach; x <= p.x + reach; ++x)
                for (int z = p.z - reach; z <= p.z + reach; ++z)
                    if (low <= view.top({x, 0, z}, Surface::initial_ocean)) return true;
            return false;
        };
        deposit_shape(random.source, p, size, scattered, visit, ground);
        return done || scattered;
    };
}

Action disk(const Compiler& c, const Json& config) {
    if (config.members().size() != 4) unsupported("disk feature");
    const auto thickness = integer(config, "half_height", 0, 4);
    auto radius = provider(field(config, "radius"), 0, 8);
    auto target = c.predicate(field(config, "target"));
    const auto& data = field(config, "state_provider");
    auto fallback = c.palette(field(data, "fallback"));
    const auto& rules = field(data, "rules");
    if (data.members().size() != 2 || rules.kind() != Kind::array || rules.items().size() > 64)
        unsupported("disk conditions");
    std::vector<std::pair<Predicate, State>> choices;
    for (const auto& rule : rules.items()) {
        if (rule.kind() != Kind::object || rule.members().size() != 2) unsupported("disk rule");
        choices.emplace_back(c.predicate(field(rule, "if_true")), c.palette(field(rule, "then")));
    }
    return [thickness, radius = std::move(radius), target = std::move(target), fallback = std::move(fallback),
            choices = std::move(choices)](Window& view, Site p, Stream& random) {
        const int r = radius(random);
        bool any = false;
        for (int z = -r; z <= r; ++z) for (int x = -r; x <= r; ++x) {
            if (x * x + z * z > r * r) continue;
            for (int y = thickness; y >= -thickness; --y) {
                const Site q{p.x + x, p.y + y, p.z + z};
                if (!view.inside(q) || !target(view, q)) continue;
                const auto* state = &fallback;
                for (const auto& [check, result] : choices)
                    if (check(view, q)) { state = &result; break; }
                view.put(q, (*state)(random, q));
                any = true;
            }
        }
        return any;
    };
}

Action spring(const Compiler& c, const Json& config) {
    const bool lower = config.find("requires_block_below"), has_rock = config.find("rock_count");
    const bool has_holes = config.find("hole_count");
    if (config.members().size() != 2u + lower + has_rock + has_holes ||
        (lower && field(config, "requires_block_below").kind() != Kind::boolean)) unsupported("spring");
    const bool floor = !lower || field(config, "requires_block_below").as_bool();
    const int rock = has_rock ? integer(config, "rock_count", 0, 5) : 4;
    const int holes = has_holes ? integer(config, "hole_count", 0, 5) : 1;
    auto allowed = c.names(field(config, "valid_blocks"));
    const auto& data = field(config, "state");
    const auto& fluid = text(data, "Name");
    const bool props = data.find("Properties");
    if (data.members().size() != 1u + props || (fluid != "minecraft:water" && fluid != "minecraft:lava"))
        unsupported("spring fluid");
    // A fluid state, not a block state. A falling source is still written as
    // the source block with an immediate fluid turn: every stock spring asks
    // for it, and frozen official worlds save level=0 with no remaining delay.
    std::uint16_t detail = 1;
    if (props) {
        const auto& falling = text(object(data, "Properties", 1), "falling");
        if (falling != "true" && falling != "false") unsupported("spring fluid state");
        if (falling == "true") detail = Change::spring;
    }
    c.plan.turns = true;
    return [allowed = std::move(allowed), floor, rock, holes, detail, slot = c.block(fluid)](Window& view, Site p, Stream&) {
        const auto valid = [&](Site q) { return allowed.contains(view.at(q).name); };
        if (!valid(p.relative(Direction::up)) || (floor && !valid(p.relative(Direction::down))) ||
            (!view.at(p).air && !valid(p))) return false;
        int stones = 0, gaps = 0;
        for (auto d : contracts::all_directions) {
            if (d == Direction::up) continue;
            const auto q = p.relative(d);
            stones += valid(q);
            gaps += view.at(q).air;
        }
        return stones == rock && gaps == holes && view.put(p, slot, detail);
    };
}

Action boulder(Slot state) {
    return [state](Window& view, Site p, Stream& r) {
        const int stop = view.plan.shape.min_y + 3;
        while (p.y > stop) {
            const auto& base = view.at(p.relative(Direction::down));
            if (base.name == "dirt" || base.name == "grass_block" || base.name == "podzol" ||
                base.name == "coarse_dirt" || base.name == "stone" || base.name == "deepslate" ||
                base.name == "granite" || base.name == "diorite" || base.name == "andesite" || base.name == "tuff")
                break;
            --p.y;
        }
        if (p.y <= stop) return false;
        for (int i = 0; i < 3; ++i) {
            const int a = r.below(2), b = r.below(2), c = r.below(2);
            const float radius = (a + b + c) / 3.f + .5f;
            for (int z = -c; z <= c; ++z) for (int y = -b; y <= b; ++y) for (int x = -a; x <= a; ++x)
                if (x * x + y * y + z * z <= radius * radius) view.put({p.x + x, p.y + y, p.z + z}, state);
            p.x += r.below(2) - 1;
            p.y -= r.below(2);
            p.z += r.below(2) - 1;
        }
        return true;
    };
}
} // namespace

Action Compiler::minerals(std::string_view id, const Json& config) const {
    if (id == "minecraft:ore" || id == "minecraft:scattered_ore") return vein(*this, config, id == "minecraft:scattered_ore");
    if (id == "minecraft:disk") return disk(*this, config);
    if (id == "minecraft:spring_feature") return spring(*this, config);
    if (id == "minecraft:forest_rock" && config.members().size() == 1) return boulder(state(field(config, "state")));
    return {};
}

} // namespace circuit::server::features
