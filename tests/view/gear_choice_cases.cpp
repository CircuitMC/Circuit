// SPDX-License-Identifier: AGPL-3.0-only
// What undead that pick up gear take from the ground, pair by pair
// (tests/fixtures/behavior/gear_choice-*.txt, recorded on the official servers).
#include "scene_fixture.hpp"
#include "../../src/server/anvil_undead.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/wire.hpp"
#include <circuit/gameplay/equipment.hpp>
#include <fstream>
#include <map>
#include <sstream>

namespace circuit::test::scene {
namespace {
struct Trials {
    std::string name, kind, place;
    std::vector<std::string> offers;
    std::vector<std::pair<std::string, std::map<std::string, bool>>> held; // the taken ones, true for those in a hand
};

std::vector<Trials> recorded(std::string_view version) {
    std::ifstream file(std::format("{}/tests/fixtures/behavior/gear_choice-{}.txt", CIRCUIT_SOURCE_DIR, version.substr(5)));
    require(file.good(), "the recorded choices");
    std::vector<Trials> out;
    for (std::string line, word; std::getline(file, line);) {
        std::istringstream in(line);
        in >> word;
        if (word == "case") {
            auto& t = out.emplace_back();
            in >> t.kind >> t.place;
            t.name = line.substr(5);
        } else if (word == "offers") {
            while (in >> word) out.back().offers.push_back(word);
        } else if (word == "has") {
            in >> word;
            auto& taken = out.back().held.emplace_back(word == "-" ? "" : word, std::map<std::string, bool>{}).second;
            while (in >> word) {
                const auto at = word.find('@');
                taken.emplace(word.substr(0, at), at != std::string::npos);
            }
        }
    }
    return out;
}

// The form that 1.21.4 reads.
std::string older(std::string text) {
    const auto replace = [&](std::string_view from, std::string_view to) {
        if (const auto at = text.find(from); at != std::string::npos) text.replace(at, from.size(), to);
    };
    replace("={", "={levels:{");
    replace("}]", "}}]");
    replace("\"x\"", "'\"x\"'");
    return text;
}

std::shared_ptr<server::ServerData> enchanting(const VersionBundle& bundle) {
    auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {}).value());
    data->registries.push_back({"minecraft:enchantment", {"minecraft:unbreaking", "minecraft:mending", "minecraft:vanishing_curse"}});
    data->components = server::component_context(bundle, data->registries);
    auto game = std::make_shared<GameData>();
    const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
    game->enchantments_of = [codec](const ComponentPatch& patch, bool stored) { return codec->enchantments_of(patch, stored); };
    data->game = game;
    return data;
}

CIRCUIT_TEST("undead take from the ground what the recorded ones took") {
    for (const std::string_view version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto data = enchanting(bundle);
        Host h(version.data(), portal_rules, nullptr, 1, true, data);
        h.join();
        h.tick({SetGameRule{"doMobSpawning", 0}, SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doDaylightCycle", 0},
                SetDayTime{18000}, SetDifficulty{2}, ticket(100, {2, 2}, 4)});
        std::map<std::string, ItemStack> made;
        const auto stack = [&](const std::string& text) -> const ItemStack& {
            auto& found = made[text];
            if (!text.empty() && found.empty()) {
                const auto given = "minecraft:" + (bundle.protocol == 769 ? older(text) : text);
                const auto item = server::item_argument(given, *protocol::ContentTables::for_protocol(bundle.protocol), h.wire.components(),
                                                        server::component_context(bundle, data->registries));
                require(item && item->consumed == given.size(), "no item " + text);
                found = item->stack;
            }
            return found;
        };
        const auto cases = recorded(version);
        for (const auto& t : cases)
            for (const auto& [held, taken] : t.held) {
                (void)stack(held);
                for (const auto& offer : t.offers) (void)stack(offer);
            }
        const auto empty = h.engine->dump();
        int trials{}, wrong{};
        std::string list;
        for (const auto& t : cases) {
            const auto kind = circuit::server::anvil::undead::kind("minecraft:" + t.kind);
            if (!kind) continue;
            auto state = empty;
            auto& bodies = state.level(level).entities;
            struct Pair { EntityId id; const std::string *held, *offer; std::optional<bool> hand; };
            std::vector<Pair> pairs;
            const auto place = [&](EntityKind what) -> Entity& {
                auto& e = bodies.emplace_back(what);
                e.position = {3. * static_cast<double>(pairs.size() % 23) + .5, 20., 3. * static_cast<double>(pairs.size() / 23) + .5};
                e.assign_spawn_id({state.next_entity_id++});
                e.uuid = {21, e.id.value};
                return e;
            };
            const auto home = [&](const std::string& item) {
                const auto* worn = equipment::wearable(stack(item).item);
                return item == "shield" ? static_cast<std::size_t>(equipment::Slot::offhand) :
                       worn ? static_cast<std::size_t>(worn->slot) : 0u;
            };
            for (const auto& [held, taken] : t.held)
                for (const auto& offer : t.offers) {
                    auto& item = place(EntityKind::item);
                    item.item().stack = stack(offer);
                    auto& e = place(*kind);
                    e.seeded = true;
                    e.own_random = LevelRandom(static_cast<std::int64_t>(pairs.size())).state();
                    auto& body = e.undead();
                    body.no_ai = body.no_gravity = body.can_pick_up_loot = true;
                    if (!held.empty()) {
                        auto gear = body.loadout.get();
                        gear.equipment[t.place == "helmets" ? home(held) : t.name.contains("chestplate") ? home(held) : 0u] = stack(held);
                        require(body.loadout.set(std::move(gear)), "what it holds");
                    }
                    const auto found = taken.find(offer);
                    pairs.push_back({e.id, &held, &offer, found == taken.end() ? std::nullopt : std::optional(found->second)});
                }
            runtime::EngineOptions options;
            options.overworld_floor_y = -1;
            options.data = data->game;
            h.engine = runtime::server_engine_factory()(bundle, 7, options, &state);
            h.tick();
            h.tick();
            for (const auto& p : pairs) {
                const auto e = h.engine->entity(level, p.id);
                require(e.has_value(), "the creature is still there");
                const auto gear = e->undead().loadout.get();
                const bool took = e->undead().persistent;
                ++trials;
                if (took == p.hand.has_value() && (!took || gear.equipment[*p.hand ? 0u : home(*p.offer)] == stack(*p.offer))) continue;
                if (++wrong <= 20) list += std::format("\n{}: {} <- {}: {}", t.name, *p.held, *p.offer, took ? "took it" : "left it");
            }
        }
        require(trials > 2000 && !wrong, std::format("{}: {} of {} choices differ{}", version, wrong, trials, list));
    }
}
} // namespace
} // namespace circuit::test::scene
