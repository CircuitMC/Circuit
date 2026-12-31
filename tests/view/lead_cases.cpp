// SPDX-License-Identifier: AGPL-3.0-only
// Which bodies take a lead from a hand and give it back at the second click,
// kind by kind as both official servers did it (probe creatures/leads).
#include "advancement_trial.hpp"
#include <circuit/auth/json.hpp>

namespace circuit::test::avatar {

CIRCUIT_TEST("a lead ties the creatures that it ties on the official servers and no others") {
    const Probes empty(std::map<std::string, std::pair<std::string, std::string>>{});
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        std::optional<Trial> t;
        // Nobody answers the keep-alives here, so a player only serves for a few kinds.
        const auto renew = [&] {
            t = Trial::open(("java-" + version).c_str(), empty);
            if (!t) return false;
            t->run("difficulty normal");
            for (const auto* rule : {"doMobSpawning", "doMobLoot", "doDaylightCycle"}) t->run(std::string("gamerule ") + rule + " false");
            return true;
        };
        if (!renew()) continue;
        std::ifstream recorded(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/creatures/leads-" + version + ".jsonl");
        require(recorded.good(), "the recording is there");
        std::string line, differ, unknown;
        int tied{}, free{}, kinds{};
        std::getline(recorded, line);
        while (std::getline(recorded, line)) {
            const auto row = auth::Json::parse(line);
            require(row.has_value(), line);
            const auto* name = row->find("case");
            if (!name || name->as_string().contains(' ')) continue;
            const std::string kind(name->as_string());
            // Boats have clicks of their own.
            if (kind.ends_with("boat") || kind.ends_with("raft") || kind.ends_with("minecart")) continue;
            if (++kinds % 12 == 0) renew();
            t->run("summon " + kind + " 2.5 0 2.5");
            const auto state = t->h->engine->dump();
            std::optional<EntityId> body;
            for (const auto& e : state.level(level).entities)
                if ("minecraft:" + kind == gameplay::entity_kind_name(e.kind)) body = e.id;
            if (!body) {
                unknown += " " + kind;
                continue;
            }
            t->run("item replace entity @s weapon.mainhand with minecraft:lead 2");
            for (const auto& click : row->find("value")->items()) {
                t->h->tick({contracts::PlayerUseAnimal{player, *body, 0, true}});
                const auto after = t->h->engine->dump();
                const bool holds = std::ranges::any_of(after.level(level).entities, [&](const auto& e) { return e.id == *body && e.leash(); });
                if (holds != click.find("tied")->as_bool()) differ += " " + kind + (holds ? " tied" : " not tied");
                ++(holds ? tied : free);
            }
            t->run("kill @e[type=!player]");
            t->ticks(22);
        }
        require(differ.empty(), version + ":" + differ);
        require(tied > 30 && free > 60, std::format("{}: {} tied, {} not, unknown:{}", version, tied, free, unknown));
    }
}

} // namespace circuit::test::avatar
