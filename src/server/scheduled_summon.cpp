// SPDX-License-Identifier: AGPL-3.0-only
#include "scheduled_summon.hpp"
#include "cart_data.hpp"
#include "functions.hpp"
#include "../view/animal_summon.hpp"
#include "../view/creeper_summon.hpp"
#include "../view/resident_summon.hpp"
#include "../view/fish_summon.hpp"
#include "../view/item_summon.hpp"
#include "../view/projectile_summon.hpp"
#include "../view/summon_arguments.hpp"
#include "../view/zombie_summon.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/evidence/fixture_runner.hpp>
#include <algorithm>
#include <format>

namespace circuit::server {
using namespace contracts;
PreparedSummon prepare_summon(const VersionBundle& bundle, const Wire& wire, std::string_view line,
                              DimensionId level, Vec3 source) {
    const auto words = command_words(line);
    if (words.size() < 2 || (words.size() > 2 && words.size() < 5) || words.front() != "summon") return {};
    const auto name = words[1];
    const auto arguments = std::span{words}.subspan(2);
    const auto point = arguments.first(std::min<std::size_t>(3, arguments.size()));
    const auto position = view::summon_arguments::position(point, source);
    if (!position || !within_border(*position) || !gameplay::entity_level(bundle, bundle.shape(level), position->y)) return {};
    const auto tag = words.size() <= 5 ? std::string_view{} : line.substr(words[5].data() - line.data());
    const auto wrap = [&](auto actor) -> PreparedSummon {
        if (!actor || !within_border(actor->position) || !gameplay::entity_level(bundle, bundle.shape(level), actor->position.y))
            return {};
        return {block_of(actor->position), std::make_shared<CommandBody>(std::move(*actor))};
    };
    if (cart_data::type(name) != gameplay::CartType::passenger || !cart_data::vessel_id(name).empty())
        return wrap(view::cart_summon(bundle, wire, name, level, source, point, tag));
    if (name == "end_crystal" || name == "minecraft:end_crystal")
        return wrap(view::crystal_summon(bundle, level, source, point, tag));
    if (name == "ender_dragon" || name == "minecraft:ender_dragon")
        return wrap(view::dragon_summon(bundle, level, source, point, tag));
    const auto kind = name.starts_with("minecraft:") ? name.substr(10) : name;
    if (kind == "eye_of_ender") return wrap(view::eye_summon(bundle, wire, level, source, point, tag));
    if (kind == "ominous_item_spawner") return wrap(view::ominous_item_summon(bundle, wire, level, source, point, tag));
    if (kind == "evoker_fangs") return wrap(view::fang_summon(bundle, level, source, point, tag));
    if (kind == "painting" || kind == "item_frame" || kind == "glow_item_frame")
        return wrap(view::wall_summon(bundle, wire, kind, level, source, point, tag));
    if (exhibit_type(name)) return wrap(view::exhibit_summon(bundle, wire, kind, level, source, point, tag));
    if (name == "lightning_bolt" || name == "minecraft:lightning_bolt") {
        if (!tag.empty() && tag != "{}") return {};
        return wrap(std::optional{SummonEntity{"minecraft:lightning_bolt", *position, {}}});
    }
    if (auto p = gameplay::summoned_throw(name, bundle.protocol))
        return wrap(view::projectile_summon(bundle, wire, *p, level, source, point, tag));
    if (view::resident_type(name))
        return wrap(view::resident_summon(bundle, wire, name, level, source, point, tag));
    if (auto g = view::ground_mob_type(name))
        return wrap(view::ground_mob_summon(bundle, wire, level, source, point, tag, *g));
    if (view::spider_type(name))
        return wrap(view::spider_summon(bundle, wire, level, source, point, tag, name.ends_with("cave_spider")));
    if (view::creeper_type(name)) return wrap(view::creeper_summon(bundle, wire, level, source, point, tag));
    if (auto f = view::fish_type(name)) return wrap(view::fish_summon(bundle, wire, *f, level, source, point, tag));
    if (auto s = view::skeleton_type(name))
        return wrap(view::skeleton_summon(bundle, wire, *s, level, source, point, tag));
    if (auto z = view::zombie_type(name)) return wrap(view::zombie_summon(bundle, wire, *z, level, source, point, tag));
    if (auto a = view::summon_species(name)) return wrap(view::animal_summon(bundle, *a, arguments, level, source));
    if (name == "item" || name == "minecraft:item") {
        const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
        if (!tables) return {};
        return wrap(view::item_summon(bundle, *tables, arguments, level, source));
    }
    // This parser consumes absolute doubles without integer centering.
    // Coordinates have already been resolved with the command grammar.
    return wrap(evidence::parse_summon(std::format("summon {} {} {} {} {}", name, position->x,
                                                     position->y, position->z, tag)));
}
} // namespace circuit::server
