// SPDX-License-Identifier: AGPL-3.0-only
// Random work in menus under the rule sets before v15. Their results never
// change, so a hash of every state and trace is pinned here. The pins come
// from a build of 681aa646.
//
// To find the first step that differs, build this file in a copy of the older
// source, too, and run both programs with CIRCUIT_MENU_LOG=<file>, and with
// CIRCUIT_MENU_WORLDS=<n> for more worlds. Each line is one step.
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <array>
#include <cstdlib>
#include <format>
#include <fstream>
#include <random>

namespace {
using namespace circuit::test;
constexpr PlayerKey user{9, 9};
constexpr int chest_site = 7;
std::uint16_t item(std::string_view name) { return *items::by_name(name); }
std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h * 0x100000001b3ULL;
}

std::shared_ptr<const GameData> packs() {
    const auto one = [](std::string_view name) { return recipes::Ingredient{{item(name)}}; };
    const auto pumpkin = item("minecraft:pumpkin"), sugar = item("minecraft:sugar");
    const recipes::Ingredient either{{std::min(pumpkin, sugar), std::max(pumpkin, sugar)}};
    using Kind = recipes::Recipe::Kind;
    auto data = std::make_shared<GameData>();
    data->crafting = {
        {Kind::shapeless, "test:a_seeds", 0, 0, {one("minecraft:pumpkin")}, {item("minecraft:pumpkin_seeds"), 4}},
        {Kind::shaped, "test:b_rod", 1, 2, {either, either}, {item("minecraft:stick"), 1}},
        {Kind::shapeless, "test:c_pie", 0, 0, {one("minecraft:pumpkin"), one("minecraft:sugar")}, {item("minecraft:pumpkin_pie"), 1}},
        {Kind::shaped, "test:d_block", 3, 3, std::vector<recipes::Ingredient>(9, one("minecraft:sugar")), {item("minecraft:stone"), 3}},
        {Kind::shapeless, "test:e_cake", 0, 0, {one("minecraft:milk_bucket"), one("minecraft:sugar")}, {item("minecraft:cake"), 1}},
        {Kind::shapeless, "test:f_stick", 0, 0, {one("minecraft:sugar")}, {item("minecraft:stick"), 2}},
    };
    data->stonecutting = {{"test:cut1", either, {item("minecraft:stone_slab"), 2}}, {"test:cut2", either, {item("minecraft:stick"), 1}}};
    recipes::Smithing smith;
    smith.kind = recipes::Smithing::Kind::transform;
    smith.id = "test:smith";
    smith.template_item = one("minecraft:pumpkin");
    smith.base = one("minecraft:iron_pickaxe");
    smith.addition = one("minecraft:sugar");
    smith.result = {item("minecraft:diamond_pickaxe"), 1};
    data->smithing = {smith};
    data->smithing_template = {pumpkin};
    data->smithing_base = {item("minecraft:iron_pickaxe")};
    data->smithing_addition = {sugar};
    data->loom_patterns = {"minecraft:cross", "minecraft:border"};
    data->with_banner_layer = [](const ComponentPatch& p, std::string_view, std::uint32_t) { return std::optional(p); };
    data->repair_cost_of = [](const ComponentPatch&) { return 0; };
    data->enchantments_of = [](const ComponentPatch&, bool) { return std::vector<std::pair<std::uint32_t, std::int32_t>>{}; };
    data->with_enchantments = [](const ComponentPatch& patch, bool, const auto&, bool, std::int32_t) { return patch; };
    data->with_custom_name = [](const ComponentPatch& patch, const auto&) { return patch; };
    return data;
}

class MenuWork {
public:
    MenuWork(const VersionBundle& bundle, bool with_packs, int seed) : players_(has_player_rules(bundle.rules->id)), packs_(with_packs), random_(static_cast<unsigned>(seed)) {
        WorldDump fresh;
        fresh.next_entity_id = 1;
        if (persistent_rules(bundle.rules->id)) fresh.entity_namespace = circuit::entity::Uuid{27, 51};
        circuit::runtime::EngineOptions options;
        if (with_packs) options.data = packs();
        engine_ = circuit::runtime::strict_engine_factory()(bundle, 7, options, &fresh);
        std::vector<CommandBody> first{ticket(1, {}, 2), SetGameRule{"randomTickSpeed", 0}};
        if (players_) first.push_back(SetGameRule{"doMobSpawning", 0});
        step(std::move(first), "start");
        if (players_) step({PlayerPresence{user, {8.5, 64, 2.5}}, PlayerMode{user, 0}}, "player");
        std::vector<CommandBody> blocks;
        int x = 0;
        for (const auto* name : {"minecraft:crafting_table", "minecraft:stonecutter", "minecraft:smithing_table", "minecraft:loom", "minecraft:grindstone",
                                 "minecraft:anvil", "", "minecraft:cartography_table", "minecraft:crafting_table"}) {
            sites_.push_back({++x, 64, 1});
            blocks.push_back(place(sites_.back(), *name ? registry_block(name) : blocks::chest()));
        }
        step(std::move(blocks), "blocks");
    }
    void run(int steps) {
        for (int i = 0; i < steps; ++i) act();
    }
    [[nodiscard]] std::uint64_t seen() const { return seen_; }
    std::vector<std::string> lines;

private:
    int below(int n) { return static_cast<int>(random_() % static_cast<unsigned>(n)); }

    void step(std::vector<CommandBody> body, std::string what) {
        engine_->advance(admit_(std::move(body)));
        std::uint64_t trace = 1;
        for (const auto& e : engine_->trace()) {
            for (const auto part : {static_cast<std::uint64_t>(e.kind), e.a, e.b, e.c}) trace = mix(trace, part);
            for (const auto part : {e.pos.x, e.pos.y, e.pos.z}) trace = mix(trace, static_cast<std::uint64_t>(static_cast<std::int64_t>(part)));
        }
        std::string refused;
        for (const auto& e : of_kind(engine_->events(), TraceKind::command_rejected)) refused += std::format(" refused {}/{}", e.a, e.b);
        const auto state = digest(engine_->dump());
        seen_ = mix(mix(seen_, state), trace);
        lines.push_back(std::format("{} state {:x} trace {:x}{}", what, state, trace, refused));
    }

    void act() {
        std::optional<BlockPos> at;
        if (below(3)) at = sites_[static_cast<std::size_t>(below(2) ? 0 : below(static_cast<int>(sites_.size())))];
        const int window = at ? at->x : 0;
        const Vec3 drop{8.5, below(12) ? 65.0 : 500.0, 2.5};
        const int kind = below(100);
        if (kind < 30) {
            static constexpr std::array cells{1, 2, 3, 4, 0, 1, 2, 3, 4, 9, 10, 11, 12, 36, 36, 37, 37, 38, 39, 40, 41, 42, 43, 44, 45};
            static constexpr std::array things{"minecraft:pumpkin", "minecraft:sugar", "minecraft:milk_bucket", "minecraft:iron_pickaxe",
                                               "minecraft:white_banner", "minecraft:red_dye", "minecraft:stick"};
            const auto slot = static_cast<std::uint8_t>(cells[static_cast<std::size_t>(below(static_cast<int>(cells.size())))]);
            const bool usual = below(4) != 0;
            const auto thing = item(things[static_cast<std::size_t>(below(usual ? 2 : 7))]);
            const int most = below(2) ? 3 : 64;
            const auto count = static_cast<std::uint8_t>(items::max_stack(thing) == 1 ? 1 : 1 + below(most));
            const bool clear = below(8) == 0;
            step({SetPlayerSlot{user, slot, clear ? ItemStack{} : ItemStack{thing, count}}}, std::format("set {}", slot));
        } else if (kind < 75) {
            click(at, drop);
        } else if (kind < 85) {
            PlaceRecipe place{user, window > 1 && window < 9 ? std::optional(sites_[0]) : at};
            place.recipe = static_cast<std::uint32_t>(below(7));
            place.all = below(2) == 0;
            if (below(10) == 0) place.selected = static_cast<std::uint8_t>(below(46));
            step({place}, std::format("recipe {} {} all {} selected {}", window, place.recipe, place.all, place.selected));
        } else if (kind < 90) {
            const bool gone = below(3) == 0;
            step({CloseContainer{user, drop, {}, gone, at}}, std::format("close {} drop {} y {}", window, gone, drop.y));
        } else if (kind < 91 && players_ && at) {
            PlayerUse use;
            use.player = user;
            use.pos = *at;
            use.slot = 36;
            use.reach = 255;
            step({use}, std::format("use {}", window));
        } else if (kind < 92) {
            step({PlayerDeath{user, drop}}, std::format("death y {}", drop.y));
        } else if (kind < 95) {
            const int on = below(2);
            step({SetGameRule{"doLimitedCrafting", on}}, std::format("limited {}", on));
        } else if (kind < 98) {
            const auto recipe = static_cast<std::uint32_t>(below(6));
            const bool known = below(2) == 0;
            step({KnowRecipes{user, {recipe}, known}}, std::format("know {} {}", recipe, known));
        } else {
            const auto site = static_cast<std::size_t>(1 + 2 * below(2));
            const auto button = static_cast<std::uint8_t>(below(2));
            step({ContainerButton{user, sites_[site], button}}, std::format("button {} {}", site + 1, button));
        }
    }

    void click(std::optional<BlockPos> at, Vec3 drop) {
        const int size = at ? 39 : 46;
        ContainerClick c{user, at};
        c.slot = static_cast<std::int16_t>(below(3) == 0 ? 0 : below(12) == 0 ? -999 : below(2) ? below(size) : below(10));
        c.mode = static_cast<std::uint8_t>(below(7));
        c.creative = below(6) == 0;
        c.drop_position = drop;
        const auto name = [&] { return std::format("click {} slot {} mode {} button {}", at ? at->x : 0, c.slot, c.mode, c.button); };
        if (c.mode != 5) {
            c.button = static_cast<std::uint8_t>(c.mode != 2 ? below(2) : below(9) ? below(9) : 40);
            // Without packs that program throws a preview for ever.
            if (!packs_ && c.mode == 4) c.button = 0;
            return step({c}, name());
        }
        if (below(2)) {
            // One part of a drag, which may go on in another window. Only the
            // chest's window has all the slots that a drag can hold.
            const int stage = below(at && at->x == chest_site ? 3 : 2);
            c.button = static_cast<std::uint8_t>(stage | below(2) << 2);
            return step({c}, name());
        }
        const int type = below(3) << 2;
        std::vector<CommandBody> parts;
        const auto part = [&](int slot, int stage) {
            c.slot = static_cast<std::int16_t>(slot);
            c.button = static_cast<std::uint8_t>(type | stage);
            parts.push_back(c);
        };
        part(-999, 0);
        for (int n = 1 + below(4); n > 0; --n) part(below(size), 1);
        part(-999, 2);
        step(std::move(parts), name());
    }

    bool players_, packs_;
    std::mt19937 random_;
    std::unique_ptr<circuit::runtime::Engine> engine_;
    Admissions admit_;
    std::vector<BlockPos> sites_;
    std::uint64_t seen_{1};
};

struct Pinned {
    std::string_view version, rules; // the rules without a name are those that a version selects by itself
    std::uint64_t packs, bare;
};
constexpr std::array pinned{
    Pinned{"java-1.21.4", "", 0x4a4ffc69774d89ccULL, 0x78f7820189226556ULL},
    Pinned{"java-1.21.4", identity_rules, 0xfd300217f08fe2faULL, 0xe063ee028425c0a1ULL},
    Pinned{"java-1.21.4", player_rules, 0xf96d835bdb077ba7ULL, 0xcf6e66c60d4e295ULL},
    Pinned{"java-1.21.8", "", 0x4a4ffc69774d89ccULL, 0x78f7820189226556ULL},
    Pinned{"java-1.21.8", identity_rules, 0xfd300217f08fe2faULL, 0xe063ee028425c0a1ULL},
    Pinned{"java-1.21.8", player_rules, 0xf96d835bdb077ba7ULL, 0xcf6e66c60d4e295ULL},
};

CIRCUIT_TEST("random work in menus gives the results of the released rule sets") {
    const char* name = std::getenv("CIRCUIT_MENU_LOG");
    std::ofstream log;
    if (name) log.open(name);
    const char* number = std::getenv("CIRCUIT_MENU_WORLDS");
    const int worlds = number ? std::atoi(number) : 1;
    std::string changed;
    for (const auto& pin : pinned) {
        const auto& bundle = pin.rules.empty() ? **BundleRegistry::select_for_simulation(pin.version) : **BundleRegistry::select_for_replay(pin.version, pin.rules);
        for (const bool with : {true, false}) {
            std::uint64_t seen{1};
            for (int seed = 0; seed < worlds; ++seed) {
                MenuWork work(bundle, with, seed);
                work.run(120);
                seen = mix(seen, work.seen());
                int step{};
                for (const auto& line : work.lines)
                    if (log) log << std::format("{} {} {} {} {} {}\n", pin.version, pin.rules.empty() ? "first" : pin.rules, with ? "packs" : "bare", seed, step++, line);
            }
            const auto was = with ? pin.packs : pin.bare;
            if (!number && seen != was)
                changed += std::format(" [{} {} {}] {:#x} instead of {:#x};", pin.version, pin.rules, with ? "packs" : "bare", seen, was);
        }
    }
    require(changed.empty(), "changed:" + changed);
}
} // namespace
