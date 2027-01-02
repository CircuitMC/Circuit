// SPDX-License-Identifier: AGPL-3.0-only
// Which bodies a cart that rolls into them and a boat beside them take aboard,
// kind by kind as both official servers did it (probe vehicles/pickup).
#include "advancement_trial.hpp"
#include "../../src/gameplay/entity_travel.hpp"
#include <sstream>

namespace circuit::test::avatar {

CIRCUIT_TEST("carts and boats take aboard what they take on the official servers") {
    const Probes empty(std::map<std::string, std::pair<std::string, std::string>>{});
    const std::map<std::string, std::string> needs{
        {"item", ",Item:{id:stone,count:1},PickupDelay:32767s"}, {"item_display", ",item:{id:stone,count:1}"}, {"tnt", ",fuse:400"},
        {"falling_block", ",BlockState:{Name:sand}"}, {"experience_orb", ",Value:3"}, {"block_display", ",block_state:{Name:stone}"}};
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        std::ifstream recorded(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/vehicles/pickup-" + version + ".tsv");
        require(recorded.good(), "the recording is there");
        std::optional<Trial> t;
        const auto renew = [&] {
            t = Trial::open(("java-" + version).c_str(), empty);
            if (!t) return false;
            t->run("difficulty normal");
            for (const auto* rule : {"doMobSpawning", "doMobLoot", "doDaylightCycle"}) t->run(std::string("gamerule ") + rule + " false");
            t->run("fill 1 3 1 14 3 14 stone");
            t->run("fill 1 4 1 14 8 14 air");
            return true;
        };
        if (!renew()) continue;
        std::string line, differ, unknown;
        int bodies{}, aboard{};
        while (std::getline(recorded, line)) {
            if (line.starts_with('#')) continue;
            std::istringstream fields(line);
            std::string hull, kind, rider;
            int taken{};
            fields >> hull >> kind >> rider >> taken;
            if (++bodies % 12 == 0) renew();
            const bool cart = hull == "minecart";
            t->run("fill 4 4 8 9 4 8 " + std::string(cart ? "rail[shape=east_west]" : "air"));
            const auto more = needs.find(kind);
            const auto riders = rider == "-" ? std::string{} : ",Passengers:[{id:" + rider + ",NoAI:1b}]";
            // Both in one tick: the cart rolls at once.
            t->h->command(std::format("summon {} {} 4 8.5 {{NoAI:1b,Tags:[body]{}{}}}", kind, cart ? 7.5 : 5.5,
                                      more == needs.end() ? "" : more->second, riders));
            t->h->command(std::format("summon {} {} {} 8.5 {{{}Tags:[hull]}}", hull, cart ? 4.5 : 4.7, cart ? 4.0625 : 4., cart ? "Motion:[.39d,0d,0d]," : ""));
            t->ticks(13);
            const auto state = t->h->engine->dump();
            const Entity* vehicle{};
            for (const auto& e : state.level(level).entities)
                for (const auto& tag : e.tags().values()) if (tag == "hull") vehicle = &e;
            if (!vehicle) unknown += unknown.empty() ? " " + kind + " (" + t->said().substr(0, 900) + ")" : " " + kind;
            else if (const bool has = !gameplay::detail::travel::riders(*vehicle).empty(); has != static_cast<bool>(taken))
                differ += std::format(" {}/{}{}", hull, kind, has ? " taken" : " left");
            else aboard += has;
            t->run("kill @e[type=!player]");
            t->ticks(22);
        }
        require(differ.empty(), version + ":" + differ);
        require(aboard > 120, std::format("{}: {} of {} taken, unknown:{}", version, aboard, bodies, unknown));
    }
}

} // namespace circuit::test::avatar
