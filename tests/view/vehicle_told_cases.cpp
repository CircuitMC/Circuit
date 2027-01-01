// SPDX-License-Identifier: AGPL-3.0-only
// What commands make of bodies that carry others, hold things or roll in a
// row, as both official servers recorded it (probes vehicles/told, holders
// and chains).
#include "advancement_trial.hpp"
#include "../../src/gameplay/entity_travel.hpp"
#include <circuit/auth/json.hpp>
#include <array>
#include <cmath>
#include <set>

namespace circuit::test::avatar {
namespace {
const Probes nothing(std::map<std::string, std::pair<std::string, std::string>>{});

std::ifstream recording(const std::string& name) {
    std::ifstream in(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/vehicles/" + name);
    require(in.good(), "the recording is there: " + name);
    return in;
}
std::optional<Trial> quiet(const std::string& version) {
    auto t = Trial::open(("java-" + version).c_str(), nothing);
    if (t)
        // No difficulty is peaceful, where no monster lasts a tick.
        for (const auto* command : {"difficulty normal", "gamerule doMobSpawning false", "gamerule doMobLoot false", "gamerule doDaylightCycle false"}) t->run(command);
    return t;
}
std::string near(float have, float want) { return std::abs(have - want) < 1e-3f ? "" : std::format(" {} instead of {}", have, want); }
} // namespace

CIRCUIT_TEST("tp turns everybody above a body by the same angles and rotate only the body") {
    const std::map<std::string, std::string> towers{
        {"on a display", "item_display 2.5 0 2.5 {Tags:[low],Rotation:[30f,20f],Passengers:[{id:\"minecraft:cow\",NoAI:1b,Tags:[mid],"
                         "Rotation:[50f,5f],Passengers:[{id:\"minecraft:pig\",NoAI:1b,Tags:[top],Rotation:[-20f,0f]}]}]}"},
        {"on a zombie", "zombie 2.5 0 2.5 {NoAI:1b,Tags:[low],Rotation:[30f,20f],Passengers:[{id:\"minecraft:armor_stand\","
                        "Tags:[mid],Rotation:[50f,5f],Passengers:[{id:\"minecraft:item_display\",Tags:[top],Rotation:[-20f,0f]}]}]}"},
        {"in a cart", "minecart 2.5 0 2.5 {Tags:[low],Rotation:[30f,0f],Passengers:[{id:\"minecraft:cow\",NoAI:1b,Tags:[mid],"
                      "Rotation:[50f,5f],Passengers:[{id:\"minecraft:pig\",NoAI:1b,Tags:[top],Rotation:[-20f,0f]}]}]}"},
        {"in a boat", "oak_boat 2.5 0 2.5 {Tags:[low],Rotation:[30f,0f],Passengers:[{id:\"minecraft:cow\",NoAI:1b,Tags:[mid],"
                      "Rotation:[50f,5f]},{id:\"minecraft:pig\",NoAI:1b,Tags:[top],Rotation:[-20f,0f]}]}"}};
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        auto t = quiet(version);
        if (!t) continue;
        auto recorded = recording("told-" + version + ".jsonl");
        std::string line, differ;
        int seen{};
        std::getline(recorded, line);
        while (std::getline(recorded, line)) {
            const auto row = auth::Json::parse(line);
            const auto tower = towers.find(*row->string("case"));
            if (tower == towers.end()) continue;
            t->run("kill @e[type=!player]");
            t->ticks(22);
            t->h->answer();
            t->run("summon " + tower->second);
            t->ticks(2);
            // In the order of the probe; the recording sorts them by name.
            for (const std::string recorded_order : {"tp @e[tag=low] 5.5 -60 5.5 90 10", "tp @e[tag=low] 6.5 -60 5.5", "rotate @e[tag=low,limit=1] 0 30",
                                                     "tp @e[tag=low] ~ ~ ~ ~20 ~-40", "tp @e[tag=mid] 7.5 -60 5.5 45 15"}) {
                const auto& film = *row->find("value")->find(recorded_order);
                auto order = recorded_order;
                // The places of the recording lie elsewhere; only the angles count.
                if (const auto at = order.find(".5 -60 5.5"); at != std::string::npos) order.replace(at + 3, 3, "0");
                t->run(order);
                const auto state = t->h->engine->dump();
                for (const auto& [name, angles] : film.items()[0].items()[1].members())
                    for (const auto& e : state.level(level).entities)
                        for (const auto& tag : e.tags().values())
                            if (tag == name) {
                                ++seen;
                                const auto yaw = near(gameplay::detail::travel::yaw(e), static_cast<float>(angles.items()[0].as_number())),
                                           pitch = near(gameplay::detail::travel::pitch(e), static_cast<float>(angles.items()[1].as_number()));
                                if (!(yaw + pitch).empty()) differ += std::format("\n{} | {} | {}:{}{}", tower->first, order, name, yaw, pitch);
                            }
            }
        }
        require(differ.empty(), version + differ);
        require(seen == 60, std::format("{}: {} bodies compared", version, seen));
    }
}

CIRCUIT_TEST("a player on a body of any kind turns with it and hears where it looks") {
    // Circuit keeps no direction of these, or none that lasts a tick.
    const std::set<std::string> plain{"tnt", "falling_block", "experience_orb", "area_effect_cloud", "end_crystal", "firework_rocket", "creaking", "eye_of_ender"};
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        auto t = quiet(version);
        if (!t) continue;
        t->run("gamemode creative");
        auto recorded = recording("told-" + version + ".jsonl");
        std::string line, differ;
        int seen{};
        std::getline(recorded, line);
        while (std::getline(recorded, line)) {
            const auto row = auth::Json::parse(line);
            const std::string kind(*row->string("case"));
            if (kind.contains(' ') || plain.contains(kind)) continue;
            const auto* value = row->find("value");
            const auto* film = value ? value->find("with angles") : nullptr;
            if (!film) continue; // it did not last until the command
            const auto& first = film->items()[0].items()[1];
            float body[2]{}, rider[2]{};
            bool told{};
            for (const auto& packet : first.find("told")->items()) {
                const auto& name = packet.items()[0].as_string();
                auto* to = name == "entity_teleport" ? body : name == "position" ? rider : nullptr;
                if (!to) continue;
                to[0] = static_cast<float>(packet.items()[1].find("yaw")->as_number());
                to[1] = static_cast<float>(packet.items()[1].find("pitch")->as_number());
                told = true;
            }
            if (!told) continue;
            const float recorded_turn = rider[0];
            t->run("ride @s dismount");
            t->arrive();
            t->run("kill @e[type=!player]");
            t->ticks(22);
            t->h->answer();
            t->run("tp @s 2.5 1 2.5 0 0");
            t->arrive();
            t->run(std::format("summon {} 4.5 0 4.5 {{NoAI:1b,Rotation:[30f,20f],Tags:[mount]{}}}", kind,
                               kind == "item" ? ",Item:{id:\"minecraft:stone\",count:1},PickupDelay:32767" : ""));
            t->run("ride @s mount @e[tag=mount,limit=1]");
            t->arrive();
            // These turn to the ground by themselves. The rider turns by as much
            // as the command turns them from there.
            if (kind == "arrow" || kind == "spectral_arrow" || kind == "trident")
                for (const auto& e : t->h->engine->dump().level(level).entities) {
                    rider[0] += 30 - gameplay::detail::travel::yaw(e);
                    rider[1] += 20 - gameplay::detail::travel::pitch(e);
                }
            (void)t->h->selected({t->h->packet("player_position"), t->h->packet("teleport_entity")});
            t->run("tp @e[tag=mount,limit=1] 5.5 0 5.5 90 10");
            float have[2]{}, mine[2]{};
            for (const auto& frame : t->h->selected({t->h->packet("player_position"), t->h->packet("teleport_entity")})) {
                auto packet = protocol::open_packet(frame);
                auto in = packet->fields;
                (void)in.varint();
                for (int i = 0; i < 6; ++i) (void)in.f64();
                auto* to = packet->id == t->h->packet("teleport_entity") ? have : mine;
                to[0] = in.f32().value();
                to[1] = in.f32().value();
            }
            t->arrive();
            ++seen;
            // A thing that flies has turned since its birth; how far depends on the ticks that the recording waited.
            const bool flies = std::abs(recorded_turn - 60) > 1e-3f;
            const auto other = near(have[0], body[0]) + near(have[1], body[1]) + (flies ? "" : near(mine[0], rider[0]) + near(mine[1], rider[1]));
            if (!other.empty()) differ += std::format("\n{}:{}", kind, other);
        }
        require(differ.empty(), version + differ);
        require(seen > 40, std::format("{}: {} kinds", version, seen));
    }
}

CIRCUIT_TEST("a summoned body holds items with short names, without counts and without slots") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        auto t = quiet(version);
        if (!t) continue;
        const std::map<std::string, std::string> more{
            {"donkey", "ChestedHorse:1b,NoAI:1b,"}, {"llama", "ChestedHorse:1b,Strength:3,NoAI:1b,"}, {"villager", "NoAI:1b,"},
            {"allay", "NoAI:1b,"}, {"pillager", "NoAI:1b,"}, {"piglin", "NoAI:1b,IsImmuneToZombification:1b,"}};
        const std::map<std::string, std::string> items{
            {"short name", "{@1id:stone,count:3}"}, {"no count", "{@1id:\"minecraft:stone\"}"}, {"byte count", "{@1id:\"minecraft:stone\",count:3b}"},
            {"unknown item", "{@1id:\"minecraft:nothing\",count:1},{@2id:\"minecraft:dirt\",count:2}"},
            {"no id", "{@1count:3},{@2id:\"minecraft:dirt\"}"}, {"no slot", "{id:\"minecraft:stone\",count:3}"},
            {"two in a slot", "{@1id:\"minecraft:stone\",count:3},{@1id:\"minecraft:dirt\",count:2}"},
            {"slot beyond", "{@99id:\"minecraft:stone\",count:3},{@2id:\"minecraft:dirt\",count:2}"}};
        auto recorded = recording("holders-" + version + ".jsonl");
        std::string line, differ;
        int seen{};
        std::getline(recorded, line);
        while (std::getline(recorded, line)) {
            const auto row = auth::Json::parse(line);
            const std::string kind(*row->string("case"));
            const auto extra = more.find(kind);
            const bool slots = extra == more.end() || kind == "donkey" || kind == "llama";
            for (const auto& [name, held] : row->find("value")->members()) {
                auto text = items.at(name);
                for (const std::string number : {"1", "2", "99"})
                    for (auto at = text.find("@" + number); at != std::string::npos; at = text.find("@" + number))
                        text.replace(at, number.size() + 1, slots ? "Slot:" + number + "b," : "");
                t->run("kill @e[type=!player]");
                t->ticks(22);
                t->h->answer();
                t->run("kill @e[type=!player]");
                t->ticks(2);
                t->run(std::format("summon {} 2.5 1 8.5 {{Tags:[holder],{}{}:[{}]}}", kind, extra == more.end() ? "" : extra->second,
                                   slots ? "Items" : "Inventory", text));
                std::string want;
                for (const auto& stack : held.items()[0].items())
                    want += std::format(" {}:{}x{}", slots ? stack.find("Slot")->as_number() : 0., *stack.string("id"), stack.find("count")->as_number());
                (void)t->said();
                t->ticks(1);
                (void)t->said();
                t->run(std::string("data get entity @e[tag=holder,limit=1] ") + (slots ? "Items" : "Inventory"));
                t->ticks(1);
                ++seen;
                // The names and counts as they appear in the text of the answer, in order.
                const auto answer = t->said();
                std::size_t at = 0;
                bool found = answer.contains("commands.data.entity.query");
                for (const auto& stack : held.items()[0].items()) {
                    at = answer.find(std::string(*stack.string("id")), at);
                    found = found && at != std::string::npos;
                }
                if (!found || (held.items()[0].items().size() == 1 && answer.contains(want.contains("dirt") ? "minecraft:stone" : "minecraft:dirt")))
                    differ += std::format("\n{}, {}: {} instead of{}", kind, name, answer.substr(0, 200), want);
            }
        }
        require(differ.empty(), version + differ);
        require(seen > 60, std::format("{}: {} bodies", version, seen));
    }
}

CIRCUIT_TEST("trains of carts roll, push, pull and meet as recorded") {
    const auto split = [](const std::string& line) {
        std::vector<std::string> out{""};
        for (const auto c : line) c == '\t' ? (void)out.emplace_back() : out.back().push_back(c);
        return out;
    };
    std::map<std::string, std::map<int, std::map<std::string, std::array<double, 6>>>> films;
    auto recorded = recording("trains.tsv");
    std::string line;
    std::getline(recorded, line);
    while (std::getline(recorded, line)) {
        const auto cells = split(line);
        auto& row = films[cells.at(0)][std::stoi(cells.at(1))][cells.at(2)];
        for (std::size_t i = 0; i < 6; ++i) row[i] = std::stod(cells.at(3 + i));
    }
    const std::vector<std::string> ring{
        "fill 9 0 4 15 0 4 stone", "fill 10 1 4 14 1 4 stone", "fill 5 0 4 7 0 4 rail[shape=east_west]", "setblock 8 0 4 rail[shape=ascending_east]",
        "setblock 9 1 4 rail[shape=ascending_east]", "fill 10 2 4 14 2 4 rail[shape=east_west]", "setblock 15 1 4 rail[shape=ascending_west]",
        "setblock 16 0 4 rail[shape=ascending_west]", "fill 17 0 4 19 0 4 rail[shape=east_west]", "fill 5 0 14 19 0 14 rail[shape=east_west]",
        "fill 4 0 5 4 0 13 rail[shape=north_south]", "fill 20 0 5 20 0 13 rail[shape=north_south]", "setblock 4 0 4 rail[shape=south_east]",
        "setblock 20 0 4 rail[shape=south_west]", "setblock 4 0 14 rail[shape=north_east]", "setblock 20 0 14 rail[shape=north_west]"};
    const std::map<std::string, std::string> rails{
        {"plain", "rail[shape=%]"}, {"powered", "powered_rail[shape=%,powered=true]"}, {"braking", "powered_rail[shape=%,powered=false]"},
        {"activator", "activator_rail[shape=%,powered=true]"}, {"detector", "detector_rail[shape=%]"}};
    const std::string furnace = "furnace_minecart", plain = "minecart";
    struct Cart { std::string kind; double x, z, push; std::string more; };
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        std::string differ;
        for (const auto& [name, film] : films) {
            auto t = quiet(version);
            if (!t) break;
            const auto build = [&](const std::string& command) { t->run(command); };
            std::vector<Cart> carts;
            const auto fuelled = [&](const std::string& kind) { return std::string(kind == furnace ? ",Fuel:400s,PushX:1d,PushZ:0d" : ""); };
            const auto train = [&](const std::vector<std::string>& kinds, double gap, double push) {
                for (const auto& command : ring) build(command);
                for (std::size_t i = 0; i < kinds.size(); ++i) carts.push_back({kinds[i], 18.5 - static_cast<double>(i) * gap, 14.5, push, fuelled(kinds[i])});
            };
            if (name.starts_with("four carts, gap ")) train({4, plain}, std::stod(name.substr(16)), std::stod(name.substr(name.rfind(' ') + 1)));
            else if (name == "four chest carts") train({4, "chest_minecart"}, 1.1, .39);
            else if (name == "a furnace cart pushes three") train({plain, plain, plain, furnace}, 1.1, 0);
            else if (name == "a furnace cart pulls three") train({furnace, plain, plain, plain}, 1.1, 0);
            else if (name == "two furnace carts meet") train({furnace, plain, plain, furnace}, 1.1, 0);
            else {
                const auto at = name.find(" of ") + 4, kind_end = name.find("s up");
                const auto which = name.substr(at, name.rfind(' ') - at), word = name.substr(4, kind_end - 4);
                const auto kind = word == "cart" ? plain : word;
                const auto rail = [&](const char* shape) {
                    auto text = rails.at(which);
                    return text.replace(text.find('%'), 1, shape);
                };
                for (int i = 0; i < 5; ++i)
                    build(std::format("fill {0} -1 8 {0} {1} 8 {2}", 8 + i, i - 1, which == "powered" || which == "activator" ? "redstone_block" : "andesite"));
                build("fill 13 0 8 16 4 8 stone");
                for (int i = 0; i < 5; ++i) build(std::format("setblock {} {} 8 {}", 8 + i, i, rail("ascending_east")));
                build("fill 13 5 8 16 5 8 rail[shape=east_west]");
                build("fill 3 0 8 7 0 8 rail[shape=east_west]");
                for (int i = 0; i < 2; ++i)
                    carts.push_back({kind, 6.5 - 1.2 * i, 8.5, .39, kind == "hopper_minecart" ? ",Items:[{Slot:0b,id:stone,count:3}]" : fuelled(kind)});
            }
            t->ticks(4);
            for (std::size_t i = 0; i < carts.size(); ++i)
                t->h->command(std::format("summon {} {} .0625 {} {{Tags:[n{}],Motion:[{}d,0d,0d]{}}}", carts[i].kind, carts[i].x, carts[i].z, i, carts[i].push, carts[i].more));
            t->h->tick();
            bool good = true;
            for (int now = 1; good && now <= film.rbegin()->first; ++now, t->h->tick()) {
                const auto want = film.find(now);
                if (want == film.end()) continue;
                const auto state = t->h->engine->dump();
                for (const auto& [cart, place] : want->second) {
                    const auto& bodies = state.level(level).entities;
                    const auto it = std::ranges::find_if(bodies, [&](const Entity& e) { return std::ranges::contains(e.tags().values(), cart); });
                    if (it == bodies.end()) {
                        differ += std::format("\n{}: no {}", name, cart);
                        good = false;
                        break;
                    }
                    // The recording lies sixty blocks lower.
                    const std::array<double, 6> have{it->position.x, it->position.y - 60, it->position.z, it->velocity.x, it->velocity.y, it->velocity.z};
                    for (std::size_t i = 0; good && i < 6; ++i)
                        if (std::abs(have[i] - place[i]) > 1e-7) {
                            differ += std::format("\n{}, tick {}, {}[{}]: {} instead of {}", name, now, cart, i, have[i], place[i]);
                            good = false;
                        }
                    if (!good) break;
                }
            }
        }
        require(differ.empty(), version + differ);
    }
}

CIRCUIT_TEST("the small ones of a split slime keep its tags and flags, and the data of a body names those on it") {
    // The recorded towers, from below.
    const std::map<std::string, std::vector<std::string>> towers{
        {"a cow on a pig", {"pig", "cow"}}, {"a pig on a cow on a zombie", {"zombie", "cow", "pig"}}, {"a cow on a stand", {"armor_stand", "cow"}},
        {"a stand on a cow in a cart", {"minecart", "cow", "armor_stand"}}, {"a slime on a display", {"item_display", "slime"}},
        {"a cart on a boat", {"oak_boat", "minecart"}}, {"a pig on a phantom", {"phantom", "pig"}}};
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        auto t = quiet(version);
        if (!t) continue;
        auto recorded = recording("kept-" + version + ".jsonl");
        std::string line, differ;
        std::getline(recorded, line);
        while (std::getline(recorded, line)) {
            const auto row = auth::Json::parse(line);
            const std::string name(*row->string("case"));
            t->run("kill @e[type=!player]");
            t->ticks(22);
            t->h->answer();
            t->run("kill @e[type=!player]");
            t->ticks(2);
            if (name.starts_with("on an interaction")) {
                static const std::map<std::string, std::string> areas{{"plain", ""}, {"the usual height", "height:1f,"}, {"the usual size", "width:1f,height:1f,"},
                                                                      {"wide", "width:2f,"}, {"low", "height:0.5f,"}, {"high", "height:2f,"}};
                // Only its first row: `data modify` cannot change an area yet.
                const bool grows = name == "on an interaction that grows and shrinks";
                t->run(std::format("summon interaction 2.5 0 2.5 {{{}Tags:[part,p0]}}", grows ? "" : areas.at(name.substr(19))));
                t->run("summon pig 2.5 2 2.5 {NoAI:1b,Tags:[part,p1]}");
                t->ticks(2);
                t->run("ride @e[tag=p1,limit=1] mount @e[tag=p0,limit=1]");
                const auto& rows = row->find("value")->items();
                t->ticks(2);
                const auto want = rows[0].items()[1].items()[1].as_number() + 60;
                const auto state = t->h->engine->dump();
                for (const auto& e : state.level(level).entities)
                    if (e.kind == EntityKind::pig && e.position.y != want) differ += std::format("\n{}: {} instead of {}", name, e.position.y, want);
                continue;
            }
            if (const auto tower = towers.find(name); tower != towers.end()) {
                const auto& kinds = tower->second;
                for (std::size_t i = 0; i < kinds.size(); ++i) t->run(std::format("summon {} 2.5 {} 2.5 {{NoAI:1b,Tags:[part,p{}]}}", kinds[i], 3 * i, i));
                t->ticks(2);
                for (auto i = kinds.size() - 1; i; --i) t->run(std::format("ride @e[tag=p{},limit=1] mount @e[tag=p{},limit=1]", i, i - 1));
                t->ticks(2);
                (void)t->said();
                for (std::size_t i = 0; i < kinds.size(); ++i) {
                    t->run(std::format("data get entity @e[tag=p{},limit=1]", i));
                    t->ticks(1);
                    const auto answer = t->said();
                    bool good = answer.contains("commands.data.entity.query") && answer.contains("Passengers") == (i + 1 < kinds.size());
                    for (auto j = i + 1; j < kinds.size(); ++j) good = good && answer.contains("minecraft:" + kinds[j]) && answer.contains("p" + std::to_string(j));
                    if (!good) differ += std::format("\n{}, {}: {}", name, kinds[i], answer.substr(0, 200));
                }
                continue;
            }
            const auto kind = name.substr(8);
            require(row->find("value")->items().size() == 1 && row->find("value")->items()[0].as_string().contains("'low'") &&
                        row->find("value")->items()[0].as_string().contains("'part'"),
                    "the recorded small ones are alike");
            t->run(std::format("summon {} 2.5 0 2.5 {{Size:3,NoAI:1b,PersistenceRequired:1b,CustomName:\"Blob\",Tags:[part,low]}}", kind));
            t->ticks(2);
            t->run("kill @e[tag=low]");
            t->ticks(24);
            int small{};
            const auto state = t->h->engine->dump();
            for (const auto& e : state.level(level).entities) {
                const auto& tags = e.tags().values();
                ++small;
                if (!std::ranges::contains(tags, "low") || !std::ranges::contains(tags, "part")) differ += "\n" + name + ": without its tags";
            }
            if (small < 2 || small > 4) differ += std::format("\n{}: {} small ones", name, small);
            (void)t->said();
            t->run("execute as @e[tag=low] run data get entity @s Size");
            t->run("execute if entity @e[tag=low,nbt={Size:1,NoAI:1b,PersistenceRequired:1b}]");
            if (const auto answer = t->said(); !answer.contains("commands.execute.conditional.pass")) differ += "\n" + name + ": " + answer.substr(0, 300);
        }
        require(differ.empty(), version + differ);
    }
}
} // namespace circuit::test::avatar
