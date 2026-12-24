// SPDX-License-Identifier: AGPL-3.0-only
#include "trader.hpp"
#include "internal.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <array>

namespace circuit::gameplay::detail::trader {
using namespace contracts;
namespace {
enum Pool : std::uint8_t { purchases, specials, staples };
enum : std::uint8_t { classic = 1, experiment = 2, modern = 4, expanded = experiment | modern, all_rules = 7 };
struct Deal {
    Pool group;
    std::uint8_t versions;
    std::uint16_t payment;
    std::uint8_t cost;
    std::uint16_t item;
    std::uint8_t amount, uses;
};

// Distinct offers observed on 432 merchants per release and configuration.
// The pickaxe price here is the minimum before its enchantment roll.
constexpr Deal goods[]{
    {purchases, experiment, items::baked_potato, 4, items::emerald, 1, 1},
    {purchases, modern, items::baked_potato, 4, items::emerald, 1, 2},
    {purchases, experiment, items::fermented_spider_eye, 1, items::emerald, 3, 1},
    {purchases, modern, items::fermented_spider_eye, 1, items::emerald, 3, 2},
    {purchases, experiment, items::hay_block, 1, items::emerald, 1, 1},
    {purchases, modern, items::hay_block, 1, items::emerald, 1, 2},
    {purchases, experiment, items::milk_bucket, 1, items::emerald, 2, 1},
    {purchases, modern, items::milk_bucket, 1, items::emerald, 2, 2},
    {purchases, experiment, items::potion, 1, items::emerald, 1, 1},
    {purchases, modern, items::potion, 1, items::emerald, 1, 2},
    {purchases, experiment, items::water_bucket, 1, items::emerald, 2, 1},
    {purchases, modern, items::water_bucket, 1, items::emerald, 2, 2},
    {specials, expanded, items::emerald, 1, items::acacia_log, 8, 4},
    {specials, expanded, items::emerald, 1, items::birch_log, 8, 4},
    {specials, expanded, items::emerald, 1, items::cherry_log, 8, 4},
    {specials, expanded, items::emerald, 1, items::dark_oak_log, 8, 4},
    {specials, classic, items::emerald, 1, items::gunpowder, 1, 8},
    {specials, expanded, items::emerald, 1, items::gunpowder, 4, 2},
    {specials, expanded, items::emerald, 1, items::jungle_log, 8, 4},
    {specials, modern, items::emerald, 1, items::mangrove_log, 8, 4},
    {specials, expanded, items::emerald, 1, items::oak_log, 8, 4},
    {specials, expanded, items::emerald, 1, items::packed_ice, 1, 6},
    {specials, modern, items::emerald, 1, items::pale_oak_log, 8, 4},
    {specials, expanded, items::emerald, 1, items::spruce_log, 8, 4},
    {specials, classic, items::emerald, 3, items::packed_ice, 1, 6},
    {specials, all_rules, items::emerald, 3, items::podzol, 3, 6},
    {specials, expanded, items::emerald, 5, items::potion, 1, 1},
    {specials, classic, items::emerald, 5, items::pufferfish_bucket, 1, 4},
    {specials, classic, items::emerald, 5, items::tropical_fish_bucket, 1, 4},
    {specials, all_rules, items::emerald, 6, items::blue_ice, 1, 6},
    {specials, expanded, items::emerald, 6, items::iron_pickaxe, 1, 1},
    {staples, all_rules, items::emerald, 1, items::allium, 1, 12},
    {staples, all_rules, items::emerald, 1, items::azure_bluet, 1, 12},
    {staples, all_rules, items::emerald, 1, items::beetroot_seeds, 1, 12},
    {staples, all_rules, items::emerald, 1, items::black_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::blue_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::blue_orchid, 1, 8},
    {staples, all_rules, items::emerald, 1, items::brown_dye, 3, 12},
    {staples, classic, items::emerald, 1, items::brown_mushroom, 1, 12},
    {staples, expanded, items::emerald, 1, items::brown_mushroom, 3, 4},
    {staples, all_rules, items::emerald, 1, items::cornflower, 1, 12},
    {staples, all_rules, items::emerald, 1, items::cyan_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::dandelion, 1, 12},
    {staples, all_rules, items::emerald, 1, items::fern, 1, 12},
    {staples, all_rules, items::emerald, 1, items::gray_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::green_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::light_blue_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::light_gray_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::lily_of_the_valley, 1, 7},
    {staples, classic, items::emerald, 1, items::lily_pad, 2, 5},
    {staples, expanded, items::emerald, 1, items::lily_pad, 5, 2},
    {staples, all_rules, items::emerald, 1, items::lime_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::magenta_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::melon_seeds, 1, 12},
    {staples, all_rules, items::emerald, 1, items::moss_block, 2, 5},
    {staples, all_rules, items::emerald, 1, items::open_eyeblossom, 1, 7},
    {staples, all_rules, items::emerald, 1, items::orange_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::orange_tulip, 1, 12},
    {staples, all_rules, items::emerald, 1, items::oxeye_daisy, 1, 12},
    {staples, classic, items::emerald, 1, items::pale_hanging_moss, 1, 12},
    {staples, expanded, items::emerald, 1, items::pale_hanging_moss, 3, 4},
    {staples, all_rules, items::emerald, 1, items::pale_moss_block, 2, 5},
    {staples, all_rules, items::emerald, 1, items::pink_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::pink_tulip, 1, 12},
    {staples, all_rules, items::emerald, 1, items::pointed_dripstone, 2, 5},
    {staples, all_rules, items::emerald, 1, items::poppy, 1, 12},
    {staples, all_rules, items::emerald, 1, items::pumpkin, 1, 4},
    {staples, all_rules, items::emerald, 1, items::pumpkin_seeds, 1, 12},
    {staples, all_rules, items::emerald, 1, items::purple_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::red_dye, 3, 12},
    {staples, classic, items::emerald, 1, items::red_mushroom, 1, 12},
    {staples, expanded, items::emerald, 1, items::red_mushroom, 3, 4},
    {staples, all_rules, items::emerald, 1, items::red_sand, 4, 6},
    {staples, all_rules, items::emerald, 1, items::red_tulip, 1, 12},
    {staples, all_rules, items::emerald, 1, items::rooted_dirt, 2, 5},
    {staples, all_rules, items::emerald, 1, items::sand, 8, 8},
    {staples, all_rules, items::emerald, 1, items::small_dripleaf, 2, 5},
    {staples, all_rules, items::emerald, 1, items::sugar_cane, 1, 8},
    {staples, modern, items::emerald, 1, items::tall_dry_grass, 1, 12},
    {staples, classic, items::emerald, 1, items::vine, 1, 12},
    {staples, expanded, items::emerald, 1, items::vine, 3, 4},
    {staples, all_rules, items::emerald, 1, items::wheat_seeds, 1, 12},
    {staples, all_rules, items::emerald, 1, items::white_dye, 3, 12},
    {staples, all_rules, items::emerald, 1, items::white_tulip, 1, 12},
    {staples, modern, items::emerald, 1, items::wildflowers, 1, 12},
    {staples, all_rules, items::emerald, 1, items::yellow_dye, 3, 12},
    {staples, all_rules, items::emerald, 2, items::glowstone, 1, 5},
    {staples, all_rules, items::emerald, 2, items::sea_pickle, 1, 5},
    {staples, all_rules, items::emerald, 3, items::brain_coral_block, 1, 8},
    {staples, all_rules, items::emerald, 3, items::bubble_coral_block, 1, 8},
    {staples, all_rules, items::emerald, 3, items::cactus, 1, 8},
    {staples, all_rules, items::emerald, 3, items::fire_coral_block, 1, 8},
    {staples, modern, items::emerald, 3, items::firefly_bush, 1, 12},
    {staples, all_rules, items::emerald, 3, items::horn_coral_block, 1, 8},
    {staples, all_rules, items::emerald, 3, items::kelp, 1, 12},
    {staples, expanded, items::emerald, 3, items::pufferfish_bucket, 1, 4},
    {staples, expanded, items::emerald, 3, items::tropical_fish_bucket, 1, 4},
    {staples, all_rules, items::emerald, 3, items::tube_coral_block, 1, 8},
    {staples, all_rules, items::emerald, 4, items::slime_ball, 1, 5},
    {staples, all_rules, items::emerald, 5, items::acacia_sapling, 1, 8},
    {staples, all_rules, items::emerald, 5, items::birch_sapling, 1, 8},
    {staples, all_rules, items::emerald, 5, items::cherry_sapling, 1, 8},
    {staples, all_rules, items::emerald, 5, items::dark_oak_sapling, 1, 8},
    {staples, all_rules, items::emerald, 5, items::jungle_sapling, 1, 8},
    {staples, all_rules, items::emerald, 5, items::mangrove_propagule, 1, 8},
    {staples, all_rules, items::emerald, 5, items::nautilus_shell, 1, 5},
    {staples, all_rules, items::emerald, 5, items::oak_sapling, 1, 8},
    {staples, all_rules, items::emerald, 5, items::pale_oak_sapling, 1, 8},
    {staples, all_rules, items::emerald, 5, items::spruce_sapling, 1, 8},
};

std::optional<MerchantOffer> build(const Deal& row, LevelRandom& random, const GameData* data) {
    MerchantOffer result;
    result.buy = {row.payment,row.cost};
    result.sell = {row.item,row.amount};
    result.max_uses = row.uses;
    result.price_multiplier = .05f;
    if (row.payment == items::potion || row.item == items::potion) {
        if (!data || !data->with_potion) return {};
        const bool water = row.payment == items::potion;
        auto patch = data->with_potion({}, water ? "minecraft:water" : "minecraft:long_invisibility");
        if (!patch) return {};
        (water ? result.buy : result.sell).components = std::move(*patch);
    } else if (row.item == items::iron_pickaxe) {
        if (!data || data->table_enchantments.empty() || !data->with_enchantments) return {};
        const int bonus = random.next_int(15);
        RewardRandom draws{random};
        if (!enchant_reward(*data,draws,result.sell,5+bonus,data->table_enchantments) ||
            result.sell.components.empty()) return {};
        random = draws.level;
        result.buy.count += bonus;
        result.price_multiplier = .2f;
    }
    return result;
}
} // namespace

void stock(RuleContext& ctx, Entity& actor) {
    auto& market = actor.edit_resident();
    auto& offers = market.profile.offers;
    if (market.empty_offers || !offers.empty()) return;
    const auto* game = ctx.data();
    const auto version = ctx.bundle().protocol == 772 ? modern :
                         game && game->trade_rebalance ? experiment : classic;
    auto random = actor.seeded || actor.id.value ? own_random(actor) :
        LevelRandom(ctx.random_draws([](auto& source) { return source.next_long(); }));
    const auto choose = [&](Pool group, int count) {
        std::array<const Deal*,std::size(goods)> pool;
        int available{};
        for (const auto& deal : goods)
            if (deal.group == group && (deal.versions & version)) pool[available++] = &deal;
        while (available && count) {
            const int slot = random.next_int(available);
            const auto& deal = *pool[slot];
            pool[slot] = pool[--available];
            if (auto offer = build(deal,random,game)) {
                offers.push_back(std::move(*offer));
                --count;
            }
        }
    };
    if (version == classic) {
        choose(staples,5);
        choose(specials,1);
    } else {
        choose(purchases,2);
        choose(specials,2);
        choose(staples,5);
    }
    keep_random(actor,random);
}
} // namespace circuit::gameplay::detail::trader
