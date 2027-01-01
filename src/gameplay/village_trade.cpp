// SPDX-License-Identifier: AGPL-3.0-only
#include "village_trade.hpp"
#include "explorer_chart.hpp"
#include "stew.hpp"
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/merchant.hpp>
#include "internal.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/potions.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <vector>

namespace circuit::gameplay::detail::village {
namespace {
using namespace std::string_view_literals;
using Job = contracts::Profession;
enum class Style : std::uint8_t { plain, gear, book, dyed, provider, chart, stew, tipped };
struct Quote {
    Job job;
    std::uint8_t tier;
    std::uint16_t payment;
    std::uint8_t count;
    std::uint16_t result;
    std::uint8_t amount;
    std::uint16_t second;
    std::uint8_t extra, maximum, xp;
    float multiplier;
    Style style{Style::plain};
    std::uint16_t protocol{};
    std::uint8_t types{127};
    std::string_view part{};
    std::uint16_t ticks{};
};

// villages/offers sampled the regular plains farmer on both releases.
constexpr Quote stew(std::string_view effect, std::uint16_t ticks) {
    return {Job::farmer, 4, items::emerald, 1, items::suspicious_stew, 1, 0, 0, 12, 15, .05f,
            Style::stew, 0, 1, effect, ticks};
}

// Observations of individual profession tiers on protocols 769 and 772.
// "count" on equipment is the floor of its observed emerald interval.
// Village types use VillagerType order. A zero protocol selects both.
constexpr Quote candidates[]{
    {Job::armorer, 1, items::coal, 15, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::armorer, 1, items::emerald, 4, items::iron_boots, 1, 0, 0, 12, 1, 0.2f},
    {Job::armorer, 1, items::emerald, 9, items::iron_chestplate, 1, 0, 0, 12, 1, 0.2f},
    {Job::armorer, 1, items::emerald, 5, items::iron_helmet, 1, 0, 0, 12, 1, 0.2f},
    {Job::armorer, 1, items::emerald, 7, items::iron_leggings, 1, 0, 0, 12, 1, 0.2f},
    {Job::armorer, 2, items::emerald, 36, items::bell, 1, 0, 0, 12, 5, 0.2f},
    {Job::armorer, 2, items::emerald, 1, items::chainmail_boots, 1, 0, 0, 12, 5, 0.2f},
    {Job::armorer, 2, items::emerald, 3, items::chainmail_leggings, 1, 0, 0, 12, 5, 0.2f},
    {Job::armorer, 2, items::iron_ingot, 4, items::emerald, 1, 0, 0, 12, 10, 0.05f},
    {Job::armorer, 3, items::diamond, 1, items::emerald, 1, 0, 0, 12, 20, 0.05f},
    {Job::armorer, 3, items::emerald, 4, items::chainmail_chestplate, 1, 0, 0, 12, 10, 0.2f},
    {Job::armorer, 3, items::emerald, 1, items::chainmail_helmet, 1, 0, 0, 12, 10, 0.2f},
    {Job::armorer, 3, items::emerald, 5, items::shield, 1, 0, 0, 12, 10, 0.2f},
    {Job::armorer, 3, items::lava_bucket, 1, items::emerald, 1, 0, 0, 12, 20, 0.05f},
    {Job::armorer, 4, items::emerald, 13, items::diamond_boots, 1, 0, 0, 3, 15, 0.2f, Style::gear},
    {Job::armorer, 4, items::emerald, 19, items::diamond_leggings, 1, 0, 0, 3, 15, 0.2f, Style::gear},
    {Job::armorer, 5, items::emerald, 21, items::diamond_chestplate, 1, 0, 0, 3, 30, 0.2f, Style::gear},
    {Job::armorer, 5, items::emerald, 13, items::diamond_helmet, 1, 0, 0, 3, 30, 0.2f, Style::gear},
    {Job::butcher, 1, items::chicken, 14, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::butcher, 1, items::emerald, 1, items::rabbit_stew, 1, 0, 0, 12, 1, 0.05f},
    {Job::butcher, 1, items::porkchop, 7, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::butcher, 1, items::rabbit, 4, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::butcher, 2, items::coal, 15, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::butcher, 2, items::emerald, 1, items::cooked_chicken, 8, 0, 0, 16, 5, 0.05f},
    {Job::butcher, 2, items::emerald, 1, items::cooked_porkchop, 5, 0, 0, 16, 5, 0.05f},
    {Job::butcher, 3, items::beef, 10, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::butcher, 3, items::mutton, 7, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::butcher, 4, items::dried_kelp_block, 10, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::butcher, 5, items::sweet_berries, 10, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::cartographer, 1, items::emerald, 7, items::map, 1, 0, 0, 12, 1, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 1, items::emerald, 7, items::map, 1, 0, 0, 12, 1, 0.05f, Style::plain, 772, 127},
    {Job::cartographer, 1, items::paper, 24, items::emerald, 1, 0, 0, 12, 2, 0.05f, Style::plain, 772, 127},
    {Job::cartographer, 1, items::paper, 24, items::emerald, 1, 0, 0, 16, 2, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 2, items::glass_pane, 11, items::emerald, 1, 0, 0, 12, 10, 0.05f, Style::plain, 772, 127},
    {Job::cartographer, 2, items::glass_pane, 11, items::emerald, 1, 0, 0, 16, 10, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 3, items::compass, 1, items::emerald, 1, 0, 0, 12, 20, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 3, items::compass, 1, items::emerald, 1, 0, 0, 12, 20, 0.05f, Style::plain, 772, 127},
    {Job::cartographer, 4, items::emerald, 3, items::black_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::black_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 32},
    {Job::cartographer, 4, items::emerald, 3, items::blue_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::blue_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 80},
    {Job::cartographer, 4, items::emerald, 2, items::brown_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 5},
    {Job::cartographer, 4, items::emerald, 3, items::brown_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 3, items::cyan_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::cyan_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 18},
    {Job::cartographer, 4, items::emerald, 3, items::gray_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::gray_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 2},
    {Job::cartographer, 4, items::emerald, 3, items::green_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::green_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 14},
    {Job::cartographer, 4, items::emerald, 7, items::item_frame, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 127},
    {Job::cartographer, 4, items::emerald, 7, items::item_frame, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 3, items::light_blue_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::light_blue_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 48},
    {Job::cartographer, 4, items::emerald, 3, items::light_gray_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 3, items::lime_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::lime_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 66},
    {Job::cartographer, 4, items::emerald, 3, items::magenta_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::magenta_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 8},
    {Job::cartographer, 4, items::emerald, 3, items::orange_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::orange_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 10},
    {Job::cartographer, 4, items::emerald, 3, items::pink_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::pink_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 65},
    {Job::cartographer, 4, items::emerald, 3, items::purple_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::purple_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 96},
    {Job::cartographer, 4, items::emerald, 3, items::red_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::red_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 24},
    {Job::cartographer, 4, items::emerald, 2, items::white_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 17},
    {Job::cartographer, 4, items::emerald, 3, items::white_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 3, items::yellow_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 4, items::emerald, 2, items::yellow_banner, 1, 0, 0, 12, 15, 0.05f, Style::plain, 772, 5},
    {Job::cartographer, 5, items::emerald, 8, items::globe_banner_pattern, 1, 0, 0, 12, 30, 0.05f, Style::plain, 769, 127},
    {Job::cartographer, 5, items::emerald, 8, items::globe_banner_pattern, 1, 0, 0, 12, 30, 0.05f, Style::plain, 772, 127},
    {Job::cleric, 1, items::emerald, 1, items::redstone, 2, 0, 0, 12, 1, 0.05f},
    {Job::cleric, 1, items::rotten_flesh, 32, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::cleric, 2, items::emerald, 1, items::lapis_lazuli, 1, 0, 0, 12, 5, 0.05f},
    {Job::cleric, 2, items::gold_ingot, 3, items::emerald, 1, 0, 0, 12, 10, 0.05f},
    {Job::cleric, 3, items::emerald, 4, items::glowstone, 1, 0, 0, 12, 10, 0.05f},
    {Job::cleric, 3, items::rabbit_foot, 2, items::emerald, 1, 0, 0, 12, 20, 0.05f},
    {Job::cleric, 4, items::emerald, 5, items::ender_pearl, 1, 0, 0, 12, 15, 0.05f},
    {Job::cleric, 4, items::glass_bottle, 9, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::cleric, 4, items::turtle_scute, 4, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::cleric, 5, items::emerald, 3, items::experience_bottle, 1, 0, 0, 12, 30, 0.05f},
    {Job::cleric, 5, items::nether_wart, 22, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::farmer, 1, items::beetroot, 15, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::farmer, 1, items::carrot, 22, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::farmer, 1, items::emerald, 1, items::bread, 6, 0, 0, 16, 1, 0.05f},
    {Job::farmer, 1, items::potato, 26, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::farmer, 1, items::wheat, 20, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::farmer, 2, items::emerald, 1, items::apple, 4, 0, 0, 16, 5, 0.05f},
    {Job::farmer, 2, items::emerald, 1, items::pumpkin_pie, 4, 0, 0, 12, 5, 0.05f},
    {Job::farmer, 2, items::pumpkin, 6, items::emerald, 1, 0, 0, 12, 10, 0.05f},
    {Job::farmer, 3, items::emerald, 3, items::cookie, 18, 0, 0, 12, 10, 0.05f},
    {Job::farmer, 3, items::melon, 4, items::emerald, 1, 0, 0, 12, 20, 0.05f},
    {Job::farmer, 4, items::emerald, 1, items::cake, 1, 0, 0, 12, 15, 0.05f},
    stew("night_vision", 100), stew("blindness", 120), stew("weakness", 140),
    stew("poison", 280), stew("saturation", 7), stew("jump_boost", 160),
    {Job::farmer, 5, items::emerald, 4, items::glistering_melon_slice, 3, 0, 0, 12, 30, 0.05f},
    {Job::farmer, 5, items::emerald, 3, items::golden_carrot, 3, 0, 0, 12, 30, 0.05f},
    {Job::fisherman, 1, items::coal, 10, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::fisherman, 1, items::emerald, 3, items::cod_bucket, 1, 0, 0, 16, 1, 0.05f},
    {Job::fisherman, 1, items::emerald, 1, items::cooked_cod, 6, items::cod, 6, 16, 1, 0.05f},
    {Job::fisherman, 1, items::string, 20, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::fisherman, 2, items::cod, 15, items::emerald, 1, 0, 0, 16, 10, 0.05f},
    {Job::fisherman, 2, items::emerald, 2, items::campfire, 1, 0, 0, 12, 5, 0.05f},
    {Job::fisherman, 2, items::emerald, 1, items::cooked_salmon, 6, items::salmon, 6, 16, 5, 0.05f},
    {Job::fisherman, 3, items::emerald, 8, items::fishing_rod, 1, 0, 0, 3, 10, 0.2f, Style::gear},
    {Job::fisherman, 3, items::salmon, 13, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::fisherman, 4, items::tropical_fish, 6, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::fisherman, 5, items::acacia_boat, 1, items::emerald, 1, 0, 0, 12, 30, 0.05f, Style::plain, 0, 8},
    {Job::fisherman, 5, items::dark_oak_boat, 1, items::emerald, 1, 0, 0, 12, 30, 0.05f, Style::plain, 0, 32},
    {Job::fisherman, 5, items::jungle_boat, 1, items::emerald, 1, 0, 0, 12, 30, 0.05f, Style::plain, 0, 6},
    {Job::fisherman, 5, items::oak_boat, 1, items::emerald, 1, 0, 0, 12, 30, 0.05f, Style::plain, 0, 1},
    {Job::fisherman, 5, items::pufferfish, 4, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::fisherman, 5, items::spruce_boat, 1, items::emerald, 1, 0, 0, 12, 30, 0.05f, Style::plain, 0, 80},
    {Job::fletcher, 1, items::emerald, 1, items::arrow, 16, 0, 0, 12, 1, 0.05f},
    {Job::fletcher, 1, items::emerald, 1, items::flint, 10, items::gravel, 10, 12, 1, 0.05f},
    {Job::fletcher, 1, items::stick, 32, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::fletcher, 2, items::emerald, 2, items::bow, 1, 0, 0, 12, 5, 0.05f},
    {Job::fletcher, 2, items::flint, 26, items::emerald, 1, 0, 0, 12, 10, 0.05f},
    {Job::fletcher, 3, items::emerald, 3, items::crossbow, 1, 0, 0, 12, 10, 0.05f},
    {Job::fletcher, 3, items::string, 14, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::fletcher, 4, items::emerald, 7, items::bow, 1, 0, 0, 3, 15, 0.05f, Style::gear},
    {Job::fletcher, 4, items::feather, 24, items::emerald, 1, 0, 0, 16, 30, 0.05f},
    {Job::fletcher, 5, items::emerald, 2, items::tipped_arrow, 5, items::arrow, 5, 12, 30, 0.05f, Style::tipped},
    {Job::fletcher, 5, items::emerald, 8, items::crossbow, 1, 0, 0, 3, 15, 0.05f, Style::gear},
    {Job::fletcher, 5, items::tripwire_hook, 8, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::leatherworker, 1, items::emerald, 7, items::leather_chestplate, 1, 0, 0, 12, 1, 0.2f, Style::dyed},
    {Job::leatherworker, 1, items::emerald, 3, items::leather_leggings, 1, 0, 0, 12, 1, 0.2f, Style::dyed},
    {Job::leatherworker, 1, items::leather, 6, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::leatherworker, 2, items::emerald, 4, items::leather_boots, 1, 0, 0, 12, 5, 0.2f, Style::dyed},
    {Job::leatherworker, 2, items::emerald, 5, items::leather_helmet, 1, 0, 0, 12, 5, 0.2f, Style::dyed},
    {Job::leatherworker, 2, items::flint, 26, items::emerald, 1, 0, 0, 12, 10, 0.05f},
    {Job::leatherworker, 3, items::emerald, 7, items::leather_chestplate, 1, 0, 0, 12, 1, 0.2f, Style::dyed},
    {Job::leatherworker, 3, items::rabbit_hide, 9, items::emerald, 1, 0, 0, 12, 20, 0.05f},
    {Job::leatherworker, 4, items::emerald, 6, items::leather_horse_armor, 1, 0, 0, 12, 15, 0.2f, Style::dyed},
    {Job::leatherworker, 4, items::turtle_scute, 4, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::leatherworker, 5, items::emerald, 5, items::leather_helmet, 1, 0, 0, 12, 30, 0.2f, Style::dyed},
    {Job::leatherworker, 5, items::emerald, 6, items::saddle, 1, 0, 0, 12, 30, 0.2f},
    {Job::librarian, 1, items::emerald, 9, items::bookshelf, 1, 0, 0, 12, 1, 0.05f},
    {Job::librarian, 1, items::emerald, 0, items::enchanted_book, 1, items::book, 1, 12, 1, 0.2f, Style::book},
    {Job::librarian, 1, items::paper, 24, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::librarian, 2, items::book, 4, items::emerald, 1, 0, 0, 12, 10, 0.05f},
    {Job::librarian, 2, items::emerald, 0, items::enchanted_book, 1, items::book, 1, 12, 5, 0.2f, Style::book},
    {Job::librarian, 2, items::emerald, 1, items::lantern, 1, 0, 0, 12, 5, 0.05f},
    {Job::librarian, 3, items::emerald, 0, items::enchanted_book, 1, items::book, 1, 12, 10, 0.2f, Style::book},
    {Job::librarian, 3, items::emerald, 1, items::glass, 4, 0, 0, 12, 10, 0.05f},
    {Job::librarian, 3, items::ink_sac, 5, items::emerald, 1, 0, 0, 12, 20, 0.05f},
    {Job::librarian, 4, items::emerald, 5, items::clock, 1, 0, 0, 12, 15, 0.05f},
    {Job::librarian, 4, items::emerald, 4, items::compass, 1, 0, 0, 12, 15, 0.05f},
    {Job::librarian, 4, items::emerald, 0, items::enchanted_book, 1, items::book, 1, 12, 15, 0.2f, Style::book},
    {Job::librarian, 4, items::writable_book, 2, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::librarian, 5, items::emerald, 20, items::name_tag, 1, 0, 0, 12, 30, 0.05f},
    {Job::mason, 1, items::clay_ball, 10, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::mason, 1, items::emerald, 1, items::brick, 10, 0, 0, 16, 1, 0.05f},
    {Job::mason, 2, items::emerald, 1, items::chiseled_stone_bricks, 4, 0, 0, 16, 5, 0.05f},
    {Job::mason, 2, items::stone, 20, items::emerald, 1, 0, 0, 16, 10, 0.05f},
    {Job::mason, 3, items::andesite, 16, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::mason, 3, items::diorite, 16, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::mason, 3, items::emerald, 1, items::dripstone_block, 4, 0, 0, 16, 10, 0.05f},
    {Job::mason, 3, items::emerald, 1, items::polished_andesite, 4, 0, 0, 16, 10, 0.05f},
    {Job::mason, 3, items::emerald, 1, items::polished_diorite, 4, 0, 0, 16, 10, 0.05f},
    {Job::mason, 3, items::emerald, 1, items::polished_granite, 4, 0, 0, 16, 10, 0.05f},
    {Job::mason, 3, items::granite, 16, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::black_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::black_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::blue_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::blue_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::brown_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::brown_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::cyan_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::cyan_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::gray_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::gray_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::green_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::green_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::light_blue_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::light_blue_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::light_gray_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::light_gray_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::lime_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::lime_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::magenta_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::magenta_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::orange_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::orange_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::pink_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::pink_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::purple_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::purple_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::red_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::red_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::white_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::white_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::yellow_glazed_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::emerald, 1, items::yellow_terracotta, 1, 0, 0, 12, 15, 0.05f},
    {Job::mason, 4, items::quartz, 12, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::mason, 5, items::emerald, 1, items::quartz_block, 1, 0, 0, 12, 30, 0.05f},
    {Job::mason, 5, items::emerald, 1, items::quartz_pillar, 1, 0, 0, 12, 30, 0.05f},
    {Job::shepherd, 1, items::black_wool, 18, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::shepherd, 1, items::brown_wool, 18, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::shepherd, 1, items::emerald, 2, items::shears, 1, 0, 0, 12, 1, 0.05f},
    {Job::shepherd, 1, items::gray_wool, 18, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::shepherd, 1, items::white_wool, 18, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::shepherd, 2, items::black_dye, 12, items::emerald, 1, 0, 0, 16, 10, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::black_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::black_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::blue_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::blue_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::brown_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::brown_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::cyan_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::cyan_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::gray_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::gray_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::green_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::green_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::light_blue_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::light_blue_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::light_gray_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::light_gray_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::lime_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::lime_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::magenta_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::magenta_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::orange_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::orange_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::pink_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::pink_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::purple_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::purple_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::red_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::red_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::white_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::white_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::yellow_carpet, 4, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::emerald, 1, items::yellow_wool, 1, 0, 0, 16, 5, 0.05f},
    {Job::shepherd, 2, items::gray_dye, 12, items::emerald, 1, 0, 0, 16, 10, 0.05f},
    {Job::shepherd, 2, items::light_blue_dye, 12, items::emerald, 1, 0, 0, 16, 10, 0.05f},
    {Job::shepherd, 2, items::lime_dye, 12, items::emerald, 1, 0, 0, 16, 10, 0.05f},
    {Job::shepherd, 2, items::white_dye, 12, items::emerald, 1, 0, 0, 16, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::black_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::blue_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::brown_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::cyan_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::gray_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::green_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::light_blue_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::light_gray_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::lime_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::magenta_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::orange_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::pink_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::purple_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::red_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::white_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::emerald, 3, items::yellow_bed, 1, 0, 0, 12, 10, 0.05f},
    {Job::shepherd, 3, items::light_gray_dye, 12, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::shepherd, 3, items::orange_dye, 12, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::shepherd, 3, items::pink_dye, 12, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::shepherd, 3, items::red_dye, 12, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::shepherd, 3, items::yellow_dye, 12, items::emerald, 1, 0, 0, 16, 20, 0.05f},
    {Job::shepherd, 4, items::blue_dye, 12, items::emerald, 1, 0, 0, 16, 30, 0.05f},
    {Job::shepherd, 4, items::brown_dye, 12, items::emerald, 1, 0, 0, 16, 30, 0.05f},
    {Job::shepherd, 4, items::cyan_dye, 12, items::emerald, 1, 0, 0, 16, 30, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::black_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::blue_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::brown_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::cyan_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::gray_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::green_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::light_blue_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::light_gray_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::lime_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::magenta_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::orange_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::pink_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::purple_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::red_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::white_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::emerald, 3, items::yellow_banner, 1, 0, 0, 12, 15, 0.05f},
    {Job::shepherd, 4, items::green_dye, 12, items::emerald, 1, 0, 0, 16, 30, 0.05f},
    {Job::shepherd, 4, items::magenta_dye, 12, items::emerald, 1, 0, 0, 16, 30, 0.05f},
    {Job::shepherd, 4, items::purple_dye, 12, items::emerald, 1, 0, 0, 16, 30, 0.05f},
    {Job::shepherd, 5, items::emerald, 2, items::painting, 3, 0, 0, 12, 30, 0.05f},
    {Job::toolsmith, 1, items::coal, 15, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::toolsmith, 1, items::emerald, 1, items::stone_axe, 1, 0, 0, 12, 1, 0.2f},
    {Job::toolsmith, 1, items::emerald, 1, items::stone_hoe, 1, 0, 0, 12, 1, 0.2f},
    {Job::toolsmith, 1, items::emerald, 1, items::stone_pickaxe, 1, 0, 0, 12, 1, 0.2f},
    {Job::toolsmith, 1, items::emerald, 1, items::stone_shovel, 1, 0, 0, 12, 1, 0.2f},
    {Job::toolsmith, 2, items::emerald, 36, items::bell, 1, 0, 0, 12, 5, 0.2f},
    {Job::toolsmith, 2, items::iron_ingot, 4, items::emerald, 1, 0, 0, 12, 10, 0.05f},
    {Job::toolsmith, 3, items::emerald, 4, items::diamond_hoe, 1, 0, 0, 3, 10, 0.2f},
    {Job::toolsmith, 3, items::emerald, 6, items::iron_axe, 1, 0, 0, 3, 10, 0.2f, Style::gear},
    {Job::toolsmith, 3, items::emerald, 8, items::iron_pickaxe, 1, 0, 0, 3, 10, 0.2f, Style::gear},
    {Job::toolsmith, 3, items::emerald, 7, items::iron_shovel, 1, 0, 0, 3, 10, 0.2f, Style::gear},
    {Job::toolsmith, 3, items::flint, 30, items::emerald, 1, 0, 0, 12, 20, 0.05f},
    {Job::toolsmith, 4, items::diamond, 1, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::toolsmith, 4, items::emerald, 17, items::diamond_axe, 1, 0, 0, 3, 15, 0.2f, Style::gear},
    {Job::toolsmith, 4, items::emerald, 10, items::diamond_shovel, 1, 0, 0, 3, 15, 0.2f, Style::gear},
    {Job::toolsmith, 5, items::emerald, 18, items::diamond_pickaxe, 1, 0, 0, 3, 30, 0.2f, Style::gear},
    {Job::weaponsmith, 1, items::coal, 15, items::emerald, 1, 0, 0, 16, 2, 0.05f},
    {Job::weaponsmith, 1, items::emerald, 3, items::iron_axe, 1, 0, 0, 12, 1, 0.2f},
    {Job::weaponsmith, 1, items::emerald, 7, items::iron_sword, 1, 0, 0, 3, 1, 0.05f, Style::gear},
    {Job::weaponsmith, 2, items::emerald, 36, items::bell, 1, 0, 0, 12, 5, 0.2f},
    {Job::weaponsmith, 2, items::iron_ingot, 4, items::emerald, 1, 0, 0, 12, 10, 0.05f},
    {Job::weaponsmith, 3, items::flint, 24, items::emerald, 1, 0, 0, 12, 20, 0.05f},
    {Job::weaponsmith, 4, items::diamond, 1, items::emerald, 1, 0, 0, 12, 30, 0.05f},
    {Job::weaponsmith, 4, items::emerald, 17, items::diamond_axe, 1, 0, 0, 3, 15, 0.2f, Style::gear},
    {Job::weaponsmith, 5, items::emerald, 13, items::diamond_sword, 1, 0, 0, 3, 30, 0.2f, Style::gear},
};

// Rebalanced prices, quantities and uses are observed separately from
// the named enchantment providers of the active pack.
constexpr Quote rebalance[]{
    {Job::armorer, 1, items::coal, 15, items::emerald, 1, 0, 0, 12, 2, 0.05f, Style::plain, 0, 127},
    {Job::armorer, 1, items::iron_ingot, 5, items::emerald, 1, 0, 0, 12, 2, 0.05f, Style::plain, 0, 127},
    {Job::armorer, 2, items::emerald, 4, items::chainmail_boots, 1, 0, 0, 12, 5, 0.05f, Style::plain, 0, 36},
    {Job::armorer, 2, items::emerald, 4, items::iron_boots, 1, 0, 0, 12, 5, 0.05f, Style::plain, 0, 91},
    {Job::armorer, 2, items::emerald, 5, items::chainmail_helmet, 1, 0, 0, 12, 5, 0.05f, Style::plain, 0, 36},
    {Job::armorer, 2, items::emerald, 5, items::iron_helmet, 1, 0, 0, 12, 5, 0.05f, Style::plain, 0, 91},
    {Job::armorer, 2, items::emerald, 7, items::chainmail_leggings, 1, 0, 0, 12, 5, 0.05f, Style::plain, 0, 36},
    {Job::armorer, 2, items::emerald, 7, items::iron_leggings, 1, 0, 0, 12, 5, 0.05f, Style::plain, 0, 91},
    {Job::armorer, 2, items::emerald, 9, items::chainmail_chestplate, 1, 0, 0, 12, 5, 0.05f, Style::plain, 0, 36},
    {Job::armorer, 2, items::emerald, 9, items::iron_chestplate, 1, 0, 0, 12, 5, 0.05f, Style::plain, 0, 91},
    {Job::armorer, 3, items::emerald, 5, items::shield, 1, 0, 0, 12, 10, 0.05f, Style::plain, 0, 127},
    {Job::armorer, 3, items::emerald, 36, items::bell, 1, 0, 0, 12, 10, 0.2f, Style::plain, 0, 127},
    {Job::armorer, 3, items::lava_bucket, 1, items::emerald, 1, 0, 0, 12, 20, 0.05f, Style::plain, 0, 127},
    {Job::armorer, 4, items::emerald, 2, items::diamond_helmet, 1, items::diamond_chestplate, 1, 3, 15, 0.05f, Style::plain, 0, 64},
    {Job::armorer, 4, items::emerald, 2, items::iron_boots, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 8, "boots"},
    {Job::armorer, 4, items::emerald, 3, items::iron_helmet, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 8, "helmet"},
    {Job::armorer, 4, items::emerald, 4, items::diamond_boots, 1, items::diamond_helmet, 1, 3, 15, 0.05f, Style::plain, 0, 64},
    {Job::armorer, 4, items::emerald, 4, items::diamond_chestplate, 1, items::diamond_leggings, 1, 3, 15, 0.05f, Style::plain, 0, 64},
    {Job::armorer, 4, items::emerald, 4, items::diamond_leggings, 1, items::diamond_boots, 1, 3, 15, 0.05f, Style::plain, 0, 64},
    {Job::armorer, 4, items::emerald, 5, items::iron_leggings, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 8, "leggings"},
    {Job::armorer, 4, items::emerald, 7, items::iron_chestplate, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 8, "chestplate"},
    {Job::armorer, 4, items::emerald, 8, items::chainmail_boots, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 36, "boots"},
    {Job::armorer, 4, items::emerald, 8, items::iron_boots, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 19, "boots"},
    {Job::armorer, 4, items::emerald, 9, items::chainmail_helmet, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 36, "helmet"},
    {Job::armorer, 4, items::emerald, 9, items::iron_helmet, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 19, "helmet"},
    {Job::armorer, 4, items::emerald, 11, items::chainmail_leggings, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 36, "leggings"},
    {Job::armorer, 4, items::emerald, 11, items::iron_leggings, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 3, "leggings"},
    {Job::armorer, 4, items::emerald, 13, items::chainmail_chestplate, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 36, "chestplate"},
    {Job::armorer, 4, items::emerald, 13, items::iron_chestplate, 1, 0, 0, 3, 15, 0.05f, Style::provider, 0, 3, "chestplate"},
    {Job::armorer, 5, items::diamond_block, 1, items::emerald, 42, 0, 0, 12, 30, 0.05f, Style::plain, 0, 64},
    {Job::armorer, 5, items::emerald, 6, items::diamond_helmet, 1, items::diamond, 2, 3, 30, 0.05f, Style::provider, 0, 8, "helmet"},
    {Job::armorer, 5, items::emerald, 8, items::chainmail_boots, 1, 0, 0, 3, 30, 0.05f, Style::provider, 0, 36, "boots"},
    {Job::armorer, 5, items::emerald, 8, items::diamond_chestplate, 1, items::diamond, 3, 3, 30, 0.05f, Style::provider, 0, 8, "chestplate"},
    {Job::armorer, 5, items::emerald, 9, items::chainmail_helmet, 1, 0, 0, 3, 30, 0.05f, Style::provider, 0, 36, "helmet"},
    {Job::armorer, 5, items::emerald, 12, items::diamond_boots, 1, items::diamond, 2, 3, 30, 0.05f, Style::provider, 0, 17, "boots"},
    {Job::armorer, 5, items::emerald, 12, items::diamond_helmet, 1, items::diamond, 3, 3, 30, 0.05f, Style::provider, 0, 16, "helmet"},
    {Job::armorer, 5, items::emerald, 16, items::diamond_chestplate, 1, items::diamond, 4, 3, 30, 0.05f, Style::provider, 0, 2, "chestplate"},
    {Job::armorer, 5, items::emerald, 16, items::diamond_leggings, 1, items::diamond, 3, 3, 30, 0.05f, Style::provider, 0, 3, "leggings"},
    {Job::armorer, 5, items::emerald, 18, items::diamond_chestplate, 1, items::diamond, 4, 3, 30, 0.05f, Style::provider, 0, 64, "chestplate"},
    {Job::armorer, 5, items::emerald, 18, items::diamond_leggings, 1, items::diamond, 3, 3, 30, 0.05f, Style::provider, 0, 64, "leggings"},
    {Job::armorer, 5, items::iron_block, 1, items::emerald, 4, 0, 0, 12, 30, 0.05f, Style::plain, 0, 63},
    {Job::librarian, 5, items::emerald, 0, items::enchanted_book, 1, items::book, 1, 12, 30, 0.2f, Style::book},
};

// The original 769 schedule sells a monument first and two landmark
// types in the next pool. Its experiment and 772 share the local maps.
constexpr Quote original_maps[]{
    {Job::cartographer, 2, items::emerald, 13, items::filled_map, 1, items::compass, 1, 12, 5, .2f, Style::chart, 769, 127, "monument"},
    {Job::cartographer, 3, items::emerald, 14, items::filled_map, 1, items::compass, 1, 12, 10, .2f, Style::chart, 769, 127, "mansion"},
    {Job::cartographer, 3, items::emerald, 12, items::filled_map, 1, items::compass, 1, 12, 10, .2f, Style::chart, 769, 127, "trial_chambers"},
};
constexpr Quote local_maps[]{
    {Job::cartographer, 2, items::emerald, 8, items::filled_map, 1, items::compass, 1, 12, 5, .2f, Style::chart, 0, 0x2a, "jungle_temple"},
    {Job::cartographer, 2, items::emerald, 8, items::filled_map, 1, items::compass, 1, 12, 5, .2f, Style::chart, 0, 0x54, "swamp_hut"},
    {Job::cartographer, 2, items::emerald, 8, items::filled_map, 1, items::compass, 1, 12, 5, .2f, Style::chart, 0, 0x0c, "village_desert"},
    {Job::cartographer, 2, items::emerald, 8, items::filled_map, 1, items::compass, 1, 12, 5, .2f, Style::chart, 0, 0x5a, "village_plains"},
    {Job::cartographer, 2, items::emerald, 8, items::filled_map, 1, items::compass, 1, 12, 5, .2f, Style::chart, 0, 0x07, "village_savanna"},
    {Job::cartographer, 2, items::emerald, 8, items::filled_map, 1, items::compass, 1, 12, 5, .2f, Style::chart, 0, 0x60, "village_snowy"},
    {Job::cartographer, 2, items::emerald, 8, items::filled_map, 1, items::compass, 1, 12, 5, .2f, Style::chart, 0, 0x31, "village_taiga"},
    {Job::cartographer, 3, items::emerald, 13, items::filled_map, 1, items::compass, 1, 12, 10, .2f, Style::chart, 0, 127, "monument"},
    {Job::cartographer, 3, items::emerald, 12, items::filled_map, 1, items::compass, 1, 12, 10, .2f, Style::chart, 0, 127, "trial_chambers"},
    {Job::cartographer, 5, items::emerald, 14, items::filled_map, 1, items::compass, 1, 1, 30, .2f, Style::chart, 769, 127, "mansion"},
    {Job::cartographer, 5, items::emerald, 14, items::filled_map, 1, items::compass, 1, 12, 30, .2f, Style::chart, 772, 127, "mansion"},
};

// Each potion with an effect but luck (probe villages/offers).
std::string_view arrow_potion(LevelRandom& random) {
    static const auto sold = [] {
        std::vector<std::string_view> out;
        for (const auto name : potions::names())
            if (!std::ranges::contains(std::array{"water"sv, "mundane"sv, "thick"sv, "awkward"sv, "luck"sv}, name.substr(name.find(':') + 1)))
                out.push_back(name);
        return out;
    }();
    return sold[random.next_int(static_cast<int>(sold.size()))];
}

std::optional<contracts::MerchantOffer> offer(const Quote& q, const GameData* data, LevelRandom& random,
                                               contracts::VillagerType village, RuleContext& ctx, BlockPos source) {
    contracts::MerchantOffer out;
    out.buy = {q.payment, q.count};
    out.sell = {q.result, q.amount};
    out.second = {q.second, q.extra};
    out.max_uses = q.maximum;
    out.xp = q.xp;
    out.price_multiplier = q.multiplier;
    if (q.style == Style::plain) return out;
    if (q.style == Style::stew) {
        out.sell = suspicious_stew(ctx.bundle().schema.component_schema, effects::id(q.part).value(), q.ticks);
        return out;
    }
    if (!data) return {};
    if (q.style == Style::tipped) {
        if (!data->with_potion) return {};
        auto patch = data->with_potion({}, arrow_potion(random));
        if (!patch) return {};
        out.sell.components = std::move(*patch);
        return out;
    }
    const auto type = static_cast<std::size_t>(village);
    if (type >= std::size(contracts::villager_types)) return {};
    if (q.style == Style::chart) {
        auto patch = explorer_chart(ctx, source, q.part);
        if (!patch) return {};
        out.sell.components = std::move(*patch);
    } else if (q.style == Style::provider) {
        if (!data->with_enchantments) return {};
        const auto key = "minecraft:trades/" + std::string(contracts::villager_types[type]) +
                         "_armorer_" + std::string(q.part) + "_" + std::to_string(q.tier);
        const auto it = data->trades.armor.find(key);
        if (it == data->trades.armor.end()) return {};
        auto patch = data->with_enchantments({}, false, {it->second}, false, 0);
        if (!patch) return {};
        out.sell.components = std::move(*patch);
    } else if (q.style == Style::dyed) {
        if (!data->with_dyed_color) return {};
        auto patch = data->with_dyed_color({}, leather_color(random));
        if (!patch) return {};
        out.sell.components = std::move(*patch);
    } else if (q.style == Style::gear) {
        const int extra = random.next_int(15);
        RewardRandom draws{random};
        if (!enchant_reward(*data, draws, out.sell, 5 + extra, data->trades.equipment) ||
            out.sell.components.empty()) return {};
        random = draws.level;
        out.buy.count = static_cast<std::uint8_t>(q.count + extra);
    } else {
        const bool master = data->trade_rebalance && q.tier == 5;
        const auto& list = !data->trade_rebalance ? data->trades.books :
                           master ? data->trades.special[type] : data->trades.common[type];
        if (!data->with_enchantments || list.empty()) return {};
        const auto& enchantment = list[random.next_int(static_cast<int>(list.size()))];
        if (enchantment.level < 1 || enchantment.level > 255) return {};
        const int level = master ? enchantment.level : 1 + random.next_int(enchantment.level);
        auto patch = data->with_enchantments({}, true, {{enchantment.id, level}}, false, 0);
        if (!patch) return {};
        out.sell.components = std::move(*patch);
        const auto price = 2 + 3 * level + random.next_int(5 + 10 * level);
        out.buy.count = static_cast<std::uint8_t>(std::min(64, price * (enchantment.double_price ? 2 : 1)));
    }
    return out;
}
} // namespace

void quote_level(RuleContext& ctx, Entity& actor) {
    if (actor.kind != EntityKind::villager) return;
    auto& state = actor.edit_resident();
    auto& profile = state.profile;
    const auto& data = profile.data;
    if (!data.worker() || state.age < 0 || profile.offers.size() >= contracts::max_merchant_offers) return;
    const bool adjusted = ctx.data() && ctx.data()->trade_rebalance;
    std::array<const Quote*, std::size(candidates) + std::size(rebalance) + std::size(local_maps)> pool;
    int available{};
    auto accept = [&](const Quote& q) {
        if (q.job == data.job && q.tier == data.level && (!q.protocol || q.protocol == ctx.bundle().protocol) &&
            (q.types & (1U << static_cast<unsigned>(data.type))))
            pool[available++] = &q;
    };
    for (const auto& q : candidates) {
        if (adjusted && (q.job == Job::armorer || q.style == Style::stew ||
            (q.job == Job::librarian && q.tier == 4 && q.style == Style::book))) continue;
        accept(q);
    }
    if (adjusted) for (const auto& q : rebalance) accept(q);
    if (data.job == Job::cartographer) {
        if (adjusted || ctx.bundle().protocol == 772) {
            for (const auto& q : local_maps) accept(q);
        } else for (const auto& q : original_maps) accept(q);
    }
    auto random = actor.seeded || actor.id.value ? own_random(actor) :
        LevelRandom(ctx.random_draws([](auto& source) { return source.next_long(); }));
    int added{};
    while (available && added < 2 && profile.offers.size() < contracts::max_merchant_offers) {
        const int slot = available == 1 ? 0 : random.next_int(available);
        const auto& q = *pool[slot];
        pool[slot] = pool[--available];
        if (auto recipe = offer(q, ctx.data(), random, data.type, ctx, contracts::block_of(actor.position))) {
            profile.offers.push_back(std::move(*recipe));
            ++added;
        }
    }
    state.empty_offers = profile.offers.empty();
    keep_random(actor, random);
}

int reputation(const VillageState& v, contracts::PlayerKey customer) noexcept {
    constexpr int weight[]{-5, -1, 1, 5, 1};
    std::int64_t score{};
    for (const auto& g : v.gossips)
        if (g.target == customer) score += std::int64_t(g.value) * weight[static_cast<unsigned>(g.type)];
    return static_cast<int>(std::clamp<std::int64_t>(score, INT32_MIN, INT32_MAX));
}

void gossip(VillageState& v, contracts::PlayerKey player, GossipType type, int value) {
    if (player == contracts::PlayerKey{} || value <= 0) return;
    constexpr int limits[]{100, 200, 25, 20, 25};
    const int maximum = limits[static_cast<unsigned>(type)];
    for (auto& g : v.gossips)
        if (g.type == type && g.target == player) {
            g.value = static_cast<int>(std::min<std::int64_t>(std::int64_t(g.value) + value, maximum));
            return;
        }
    if (v.gossips.size() < 256) {
        v.empty_gossips = false;
        v.gossips.push_back({player, type, std::min(value, maximum)});
    }
}

int price(const contracts::MerchantOffer& offer, int standing, unsigned hero) noexcept {
    // Convert only after clamping. Explicit summon data may carry either
    // signed extreme for demand or special price.
    const auto demand = std::max(0.0, std::floor(double(offer.buy.count) * offer.demand * offer.price_multiplier));
    const auto value = offer.buy.count + demand + merchant::adjustment(offer, standing, hero);
    return static_cast<int>(std::clamp(value, 1.0, double(items::max_stack(offer.buy))));
}
} // namespace circuit::gameplay::detail::village
