// SPDX-License-Identifier: AGPL-3.0-only
#include "bamboo.hpp"
#include "falling.hpp"
#include "block_jobs.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/rules.hpp>
#include "catalyst.hpp"
#include "command_tick.hpp"
#include "internal.hpp"
#include "scaffolding.hpp"
#include "sensor.hpp"
#include "shrieker.hpp"
#include "tripwire.hpp"

namespace circuit::gameplay::detail {

BlockJob block_job(BlockState s, bool current) {
    if (!s.is(BlockType::other)) return BlockJob::none;
    if (current) {
        if (hooks::strand(s) || hooks::hook(s)) return BlockJob::tripwire;
        if (command_cell::mode(s)) return BlockJob::command;
        if (scaffold::present(s)) return BlockJob::scaffold;
        if (vibration::sensor(s)) return BlockJob::sensor;
        if (vibration::shrieker(s)) return BlockJob::shrieker;
        if (catalyst::block(s)) return BlockJob::catalyst;
        if (is_bamboo_stalk(s)) return BlockJob::support;
    }
    if (lightning_rod(s)) return BlockJob::rod;
    if (is_bubble_column(s) || is_bubble_base(s)) return BlockJob::bubble;
    if (checks_later(s)) return BlockJob::support;
    if (is_big_dripleaf(s)) return BlockJob::dripleaf;
    if (is_farmland(s)) return BlockJob::farmland;
    if (is_fire(s)) return BlockJob::fire;
    if (current && nests::pending(s)) return BlockJob::nest;
    if (is_dried_ghast(s)) return BlockJob::dried_ghast;
    if (is_frosted_ice(s)) return BlockJob::frosted_ice;
    if (is_leaves(s)) return BlockJob::leaves;
    if (is_pointed_dripstone(s)) return BlockJob::dripstone;
    if (is_cauldron(s)) return BlockJob::cauldron;
    if (is_growing_plant(s) &&
        registry::game_name(*registry::block_of(s.registry_state())).ends_with("eyeblossom")) return BlockJob::eyeblossom;
    if (falls(s) || (current && (brushable(s) || dragon_egg(s)))) return BlockJob::falling;
    return BlockJob::none;
}

} // namespace circuit::gameplay::detail
