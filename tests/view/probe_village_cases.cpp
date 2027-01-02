// SPDX-License-Identifier: AGPL-3.0-only
#include "probe.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/entity_clock.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <cmath>
#include <sstream>

namespace circuit::test {
namespace {
constexpr auto level = DimensionId::overworld;
constexpr PlayerKey alice{1, 5}, bob{2, 7};

struct Hall {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    std::unique_ptr<runtime::Engine> engine;
    Admissions admit;

    Hall(const VersionBundle& release, const server::ServerData& data) : bundle(release) {
        WorldDump state;
        state.entity_namespace = entity::Uuid{161, 83};
        state.next_entity_id = 1;
        options.overworld_floor_y = 63;
        options.data = data.game;
        engine = runtime::strict_engine_factory()(bundle, 0, options, &state);
        tick({ticket(11, {}, 1), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
              SetGameRule{"doDaylightCycle", 0}, SetDifficulty{2}, SetDayTime{2500}});
        tick();
    }
    void tick(std::vector<CommandBody> input = {}) { engine->advance(admit(std::move(input))); }

    int until(int ticks) {
        for (int n = 1; n <= ticks; ++n) {
            tick();
            bool gift{};
            (void)engine->visit_loaded_entities(level, [&](const Entity& e) {
                if (e.kind == EntityKind::item && e.item_thrower()) gift = true;
            });
            if (gift) return n;
        }
        return 0;
    }
};

// The original village observation checks for a thrown stack only. The
// hero_gifts probe separately records its contents and the order of draws.
CIRCUIT_TEST("an unemployed adult gives a survival hero a gift within 6600 ticks") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        Hall h(bundle, data);
        h.tick({PlayerPresence{alice, {.5,64.,2.5}}, PlayerMode{alice,0}, SpawnResident{.position = {2.5,64.,2.5}}});
        h.tick({PlayerEffect{alice, effects::id("hero_of_the_village").value(), 0, -1}});
        require(h.until(6600), version);
    }
}

// Random schedules differ. Distinguish an immediate throw, the initial
// wait, another cooldown, and no gift within the recording's time limit.
std::string gifts(Hall& h, const std::string& name, const auth::Json& value) {
    const bool column = name.starts_with("column"), nearer = name.starts_with("another"), farmer = name.starts_with("farmer");
    const int distance = column ? 2 : nearer ? 6 : farmer ? 3 : std::stoi(name.substr(7));
    const int width = column ? 3 : nearer ? 8 : farmer ? 6 : distance + 3;
    SpawnResident seller{.position = {distance + .5, 64., 2.5}};
    seller.profile.data.level = 2;
    seller.profile.data.xp = 20;
    std::vector<CommandBody> build{PlayerPresence{alice, {.5,64.,2.5}}, PlayerMode{alice,0}};
    for (int y = 64; y <= 66; ++y)
        for (int x = -1; x <= width; ++x) for (int z = -1; z <= 5; ++z)
            if (x == -1 || x == width || z == -1 || z == 5) build.push_back(place({x,y,z}, blocks::stone()));
    if (farmer) {
        seller.profile.data.job = Profession::farmer;
        build.push_back(place({4,64,2}, blocks::composter()));
        build.push_back(SetDayTime{std::stoi(name.substr(name.rfind(' ') + 1))});
    } else if (!column) {
        const auto fence = registry::find_block(h.bundle.schema.content_release, "minecraft:oak_fence").value();
        const auto state = BlockState::registered(registry::state_of(fence, {}).value());
        if (nearer) {
            for (int z = 0; z <= 4; ++z) build.push_back(place({4,64,z}, state));
        } else {
            for (int x = -1; x <= 1; ++x) for (int z = -1; z <= 1; ++z)
                if (x || z) build.push_back(place({distance + x,64,2 + z}, state));
        }
    }
    build.push_back(seller);
    h.tick(std::move(build));
    for (int i = 1; i < 5; ++i) h.tick();
    const auto effect = effects::id("hero_of_the_village").value();
    std::vector<CommandBody> start{PlayerEffect{alice, effect, 0, -1}};
    if (nearer) {
        start.push_back(PlayerPresence{bob, {5.5,64.,2.5}});
        start.push_back(PlayerMode{bob,0});
        if (name.starts_with("another hero")) start.push_back(PlayerEffect{bob, effect, 0, -1});
    }
    h.tick(std::move(start));
    const auto* delay = &value;
    int limit = 3000;
    if (column) {
        const bool after = name.contains("after a gift");
        const auto first = h.until(after ? 800 : 299);
        if (after != bool(first)) return "gift before departure";
        // Exercise the same reset as the return of an unloaded column.
        auto state = h.engine->dump();
        auto& residents = state.level(level).entities;
        std::erase_if(residents, [](const auto& e) { return e.kind == EntityKind::item; });
        for (auto& e : residents) restart_entity_clock(e, h.bundle);
        h.engine = runtime::strict_engine_factory()(h.bundle, 0, h.options, &state);
        limit = 7000;
    } else if (nearer) {
        delay = value.find("ticks");
    } else if (!farmer) {
        const int ticks = distance == 10 ? std::stoi(name.substr(name.find("after ") + 6)) : 900;
        if (bool(h.until(ticks - 1)) != bool(value.find("early")->as_number())) return "gift before approaching";
        h.tick({PlayerPresence{alice, {distance - 2.5,64.,2.5}}});
        delay = value.find("after coming near");
        limit = distance == 10 ? 7000 : 1000;
    }
    const auto category = [](int ticks) {
        if (!ticks) return "absent";
        if (ticks <= 2) return "immediate";
        if (ticks < 600) return "resumed";
        if (ticks <= 700) return "first";
        return "later";
    };
    const auto ticks = h.until(limit);
    const auto want = std::string_view(category(static_cast<int>(delay->as_number())));
    return want == category(ticks) ? "" : std::format("expected {}, got {} ticks", want, ticks);
}

void hero_breaks(const std::string& version) {
    const auto& bundle = **BundleRegistry::select_for_replay("java-" + version, portal_rules);
    const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return;
    const auto data = server::load_server_data(bundle, {jar, {}}).value();
    replay_probe("villages/hero_breaks", version, [&](const std::string& name, const auth::Json& value) {
        Hall h(bundle, data);
        return gifts(h, name, value);
    });
}

CIRCUIT_TEST("the hero_breaks probe distinguishes when a villager waits again (1.21.4)") { hero_breaks("1.21.4"); }
CIRCUIT_TEST("the hero_breaks probe distinguishes when a villager waits again (1.21.8)") { hero_breaks("1.21.8"); }

// Compare the catalogue and its fixed costs. Random draws need not have
// the same frequencies, enchantments or extremes of a variable price.
std::string catalogue(Hall& h, const std::string& name, const auth::Json& value) {
    std::istringstream words(name);
    std::string job, type;
    int tier{};
    words >> job >> tier >> type;
    const bool trader = name == "wandering trader";
    // Goods with many kinds need more sellers (topics/villages/offers.py).
    const bool wide = job == "librarian" || (job == "mason" && tier == 4) || (job == "shepherd" && (tier == 2 || tier == 3));
    const bool widest = (job == "fletcher" && tier == 5) || (job == "shepherd" && tier == 4);
    const int samples = trader ? 400 : widest ? 600 : wide ? 300 : 60;
    // The rows count the offers of 400 recorded traders, all with as many.
    double stock{};
    for (const auto& [_, row] : value.members()) stock += row.items().at(0).as_number();
    std::set<std::string> seen;
    std::string problem;
    for (int n = 0; n < samples; n += 20) {
        std::vector<CommandBody> group;
        (void)h.engine->visit_loaded_entities(level, [&](const Entity& e) { group.push_back(RemoveEntity{e.id}); });
        for (int i = 0; i < 20; ++i) {
            const Vec3 pos{.5 + i % 5,64.,.5 + i / 5};
            if (trader) {
                SpawnGroundMob visitor{.species = GroundSpecies::wandering_trader, .position = pos, .health = 20.f, .no_ai = true};
                visitor.equipment.emplace(EquipmentProfile::initial(visitor.species));
                group.push_back(visitor);
            } else {
                SpawnResident seller{.position = pos, .no_ai = true, .silent = true};
                seller.profile.data.job = profession(job).value();
                seller.profile.data.type = villager_type(type).value();
                seller.profile.data.level = tier;
                seller.profile.data.xp = 300;
                group.push_back(seller);
            }
        }
        h.tick(std::move(group));
        // The trader generates stock on its first living tick.
        if (trader) h.tick();
        int count{};
        (void)h.engine->visit_loaded_entities(level, [&](const Entity& e) {
            if (e.kind != (trader ? EntityKind::wandering_trader : EntityKind::villager)) return;
            ++count;
            const auto& offers = e.resident().profile.offers;
            if (trader && static_cast<double>(offers.size()) * 400 != stock) problem = std::format("{} trader offers for {}", offers.size(), stock / 400);
            for (const auto& offer : offers) {
                const auto id = [](ItemStack stack) { return std::string(items::info(stack.item)->name).substr(10); };
                const auto potion = [&](const ItemStack& stack) {
                    const auto name = h.options.data->potion_of(stack.components);
                    return name ? std::format(" [\"potion_contents={{'potion': '{}'}}\"]", *name) : "";
                };
                std::string key = "buy " + id(offer.buy) + potion(offer.buy);
                if (!offer.second.empty()) key += "; buyB " + id(offer.second);
                key += "; sell " + id(offer.sell) + potion(offer.sell);
                if (!offer.sell.components.empty() && id(offer.sell).starts_with("leather_")) key += " ['dyed_color']";
                if (offer.sell.item == items::suspicious_stew) {
                    const auto& patch = offer.sell.components;
                    const auto* codec = protocol::ComponentCodec::for_protocol(h.bundle.protocol);
                    const auto list = codec->stew_effects_of(patch);
                    const auto names = gameplay::effects::names();
                    if (patch.added().size() != 1 || !patch.removed().empty() || list.size() != 1 ||
                        static_cast<std::size_t>(list.front().effect) >= names.size()) {
                        problem = "unexpected stew components";
                        continue;
                    }
                    const auto& effect = list.front();
                    key += " [\"suspicious_stew_effects=[{";
                    if (effect.duration != 160) key += std::format("'duration': {}, ", effect.duration);
                    key += "'id': 'minecraft:" + std::string(names[effect.effect]) + "'}]\"]";
                }
                // Offers.Recipes omits both defaults (see anvil_trades.cpp).
                key += std::format("; uses {}, xp {}, price {}", offer.max_uses == 4 ? "absent" : std::to_string(offer.max_uses),
                                   offer.xp == 1 ? "absent" : std::to_string(offer.xp), offer.price_multiplier);
                if (!offer.reward) key += ", no experience";
                const auto* row = value.find(key);
                if (!row) { problem = "unexpected " + key; continue; }
                seen.insert(key);
                const auto& cells = row->items();
                if (cells.size() == 5 && offer.sell.components.empty()) problem = "missing enchantments " + key;
                int index = 0;
                for (const auto& stack : {offer.buy, offer.second, offer.sell}) {
                    const auto& range = cells.at(++index).items();
                    if (stack.empty() != range.empty() || (!range.empty() && range.at(0).as_number() == range.at(1).as_number() &&
                        stack.count != range.at(0).as_number())) problem = "count " + key;
                }
            }
        });
        require(count == 20, name + " sellers");
    }
    if (problem.empty())
        for (const auto& [key, _] : value.members()) if (!seen.contains(key)) return "missing " + key;
    return problem;
}

void offers(const std::string& version) {
    const auto& bundle = **BundleRegistry::select_for_replay("java-" + version, portal_rules);
    const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return;
    const auto data = server::load_server_data(bundle, {jar, {}}).value();
    replay_probe("villages/offers", version, [&](const std::string& name, const auth::Json& value) {
        Hall h(bundle, data);
        return catalogue(h, name, value);
    });
}

CIRCUIT_TEST("villager offers probe with the trade rebalance compares every village type on both releases") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay("java-" + version, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_experimental_server_data(bundle, {jar, {}}, "trade_rebalance").value();
        replay_probe("villages/offers_rebalance", version, [&](const std::string& name, const auth::Json& value) {
            Hall h(bundle, data);
            return catalogue(h, name, value);
        });
    }
}
CIRCUIT_TEST("the offers probe compares the stock of each job, level and village type (1.21.4)") { offers("1.21.4"); }
CIRCUIT_TEST("the offers probe compares the stock of each job, level and village type (1.21.8)") { offers("1.21.8"); }

} // namespace
} // namespace circuit::test
