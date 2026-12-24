// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_faces.hpp"
#include <circuit/gameplay/sculk_spread.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::server::features {
namespace {
using namespace caves;
namespace catalyst = gameplay::catalyst;
namespace vibration = gameplay::vibration;

struct SculkPatch {
    Faces veins;
    Names substrate;
    Slot sculk, catalyst_block, water, air;
    std::array<Slot, 2> sensors, shriekers;
    int count, amount, attempts, growth, expansion;
    float chance_catalyst;
    Draw rare;
    bool level; // extra shriekers stand at the height of the patch

    SculkPatch(const Compiler& c, const Json& data)
        : veins(c, "minecraft:sculk_vein"), substrate(targets(c, "minecraft:sculk_replaceable_world_gen",
          {"stone", "andesite", "diorite", "granite", "deepslate", "tuff", "dirt", "grass_block", "coarse_dirt",
           "podzol", "rooted_dirt", "mycelium", "mud", "muddy_mangrove_roots", "moss_block", "pale_moss_block",
           "netherrack", "basalt", "blackstone", "crimson_nylium", "warped_nylium", "terracotta", "sand",
           "red_sand", "gravel", "soul_sand", "soul_soil", "calcite", "smooth_basalt", "clay", "dripstone_block",
           "end_stone", "red_sandstone", "sandstone", "deepslate_bricks", "deepslate_tiles", "cobbled_deepslate",
           "cracked_deepslate_bricks", "cracked_deepslate_tiles", "polished_deepslate"})),
          sculk(c.block("minecraft:sculk")),
          catalyst_block(c.plan.materials.special(c.plan.release, "minecraft:sculk_catalyst")),
          water(c.block("minecraft:water")), air(c.block("minecraft:air")),
          count(integer(data, "charge_count", 1, 32)), amount(integer(data, "amount_per_charge", 1, 500)),
          attempts(integer(data, "spread_attempts", 1, 64)), growth(integer(data, "growth_rounds", 0, 8)),
          expansion(integer(data, "spread_rounds", 0, 8)), chance_catalyst(chance(data, "catalyst_chance")),
          rare(provider(field(data, "extra_rare_growths"), 0, 32)), level(c.plan.biomes.revised) {
        fields(data, 7);
        auto& table = c.plan.materials;
        if (!c.packs.tag("block", "minecraft:sculk_replaceable_world_gen")) {
            for (std::string_view color : {"black", "blue", "brown", "cyan", "gray", "green", "light_blue",
                 "light_gray", "lime", "magenta", "orange", "pink", "purple", "red", "white", "yellow"}) {
                const auto key = gameplay::registry::find_block(c.plan.release, std::string(color) + "_terracotta");
                if (key) substrate.insert(gameplay::registry::game_name(*key));
            }
        }
        for (int wet = 0; wet <= 1; ++wet) {
            const gameplay::registry::Property fluid{"waterlogged", wet ? "true" : "false"};
            sensors[wet] = table.special(c.plan.release, "minecraft:sculk_sensor", std::array{fluid});
            shriekers[wet] = table.special(c.plan.release, "minecraft:sculk_shrieker",
                                           std::array{fluid, gameplay::registry::Property{"can_summon", "true"}});
        }
    }

    struct Access {
        Window& view;
        Stream& rng;
        const SculkPatch& patch;
        int below(int n) { return rng.below(n); }
        catalyst::Cell cell(Site q) const {
            if (!view.inside(q)) return {.solid = true};
            const auto id = view.get(q);
            const auto& m = view.plan.materials[id];
            const auto it = patch.veins.bits.find(id);
            const bool vein = it != patch.veins.bits.end();
            const auto faces = static_cast<std::uint8_t>(vein ? it->second & 63U : 0U);
            const bool solid = m.solid && std::ranges::all_of(contracts::all_directions,
                [&](Direction d) { return gameplay::registry::face_covered(m.raw, d); });
            return {Faces::open(m), m.water, patch.substrate.contains(m.name), solid, id == patch.sculk, vein,
                    m.name == "sculk_sensor" || m.name == "sculk_shrieker", faces};
        }
        bool attach(Site p, Direction d) {
            const auto support = view.get(p.relative(d));
            if (support == patch.sculk || support == patch.catalyst_block || !view.inside(p.relative(d))) return false;
            return patch.veins.set(view, p, d);
        }
        bool trim(Site p, std::uint8_t keep) {
            const auto it = patch.veins.bits.find(view.get(p));
            if (it == patch.veins.bits.end()) return false;
            const auto fluid = it->second & 64U;
            const auto mask = it->second & keep & 63U;
            return view.put(p, mask ? patch.veins.state[fluid | mask] : fluid ? patch.water : patch.air);
        }
        bool convert(Site p) {
            return patch.substrate.contains(view.at(p).name) && view.put(p, patch.sculk);
        }
        bool grow(Site p, bool shrieker) {
            const auto& before = view.at(p);
            if (!Faces::open(before) && before.name != "sculk_vein") return false;
            gameplay::BlockEntity value{};
            value.kind = gameplay::BlockType::other;
            if (shrieker) value.shrieker = vibration::ShriekerRecord{vibration::Shrieker{}};
            else value.sensor = vibration::SensorRecord{vibration::Sensor{}};
            const auto key = shrieker ? patch.shriekers[before.water] : patch.sensors[before.water];
            return view.install(p, key, std::move(value));
        }
    };

    bool operator()(Window& view, Site p, Stream& rng) const {
        Access access{view, rng, *this};
        const auto start = access.cell(p);
        if (!start.sculk && !start.vein) {
            if (!start.open || std::ranges::none_of(contracts::all_directions, [&](Direction d) {
                    return gameplay::registry::face_covered(view.at(p.relative(d)).raw, contracts::opposite(d));
                })) return false;
        }
        catalyst::Cursors cursors;
        for (int round = 0; round < expansion + growth; ++round) {
            for (int i = 0; i < count; ++i) catalyst::seed(cursors, p, amount);
            for (int i = 0; i < attempts && !cursors.empty(); ++i) {
                view.consume();
                catalyst::advance(access, p, cursors, true, round < expansion);
            }
            cursors.clear();
        }
        if (rng.unit() < chance_catalyst && view.at(up(p, -1)).solid) {
            gameplay::BlockEntity value{};
            value.kind = gameplay::BlockType::other;
            value.catalyst = catalyst::Record::idle();
            view.install(p, catalyst_block, std::move(value));
        }
        const int extras = rare(rng);
        for (int i = 0; i < extras; ++i) {
            Site q;
            if (level) {
                q = {p.x + rng.below(5) - 2, p.y, 0};
                q.z = p.z + rng.below(5) - 2;
            } else q = rng.offset(p, 2, 2);
            if (view.at(q).air && gameplay::registry::face_covered(view.at(up(q, -1)).raw, Direction::up))
                access.grow(q, true);
        }
        return true;
    }
};
} // namespace

Action Compiler::sculk(std::string_view id, const Json& data) const {
    if (id != "minecraft:sculk_patch") return {};
    return SculkPatch(*this, data);
}
} // namespace circuit::server::features
