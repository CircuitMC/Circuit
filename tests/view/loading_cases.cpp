// SPDX-License-Identifier: AGPL-3.0-only
// A client that still loads the world (probe travel/loading, both official
// servers): for 60 turns or until its word nothing harms the player, and what
// they do with hands and feet is ignored.
#include "avatar_fixture.hpp"
#include <format>

namespace circuit::test::avatar {
namespace {

struct Newcomer : Host {
    explicit Newcomer(const char* version) : Host(version, portal_rules, nullptr, 0, true) {
        network.ready_clients = false;
        join();
        tick();
    }
    PlayerAvatar self() const { return engine->player(player)->avatar.value(); }
    void blow() { tick({PlayerHurt{player, 1.f, static_cast<std::uint8_t>(Harm::magic)}}); }
    void loaded() { input(play("player_loaded").take()); }
};

CIRCUIT_TEST("nothing harms a player whose client still loads, until its word") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Newcomer h(version);
        require(h.self().loading == 59, "the first of 60 turns has passed");
        for (int i = 0; i < 10; ++i) h.blow();
        require(h.self().living.health == 20, "protected");
        h.loaded();
        h.blow();
        require(h.self().loading == 0 && h.self().living.health < 20, "the word ends it in the same turn");
    }
}

CIRCUIT_TEST("a client without a word counts as loaded after sixty turns") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Newcomer h(version);
        for (int i = 1; i < 60; ++i) {
            h.move(.5 + .1);
            h.blow();
            require(h.self().living.health == 20 && h.self().position.x == .5, std::format("turn {}", i));
        }
        h.move(.5 + .1);
        h.blow();
        require(h.self().living.health < 20 && h.self().position.x == .6, "hands, feet and harm return together");
    }
}

CIRCUIT_TEST("a loading client may choose a slot and speak, and its word frees the rest") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Newcomer h(version);
        h.input(h.play("set_carried_item").i16(3).take());
        h.move(1.);
        h.tick();
        require(h.self().held == 3 && h.self().position.x == .5, "the slot and not the step");
        h.loaded();
        h.move(1.);
        h.tick();
        require(h.self().position.x == 1., "the step after the word");
    }
}

CIRCUIT_TEST("protection belongs to the session: it is saved, ends with a departure and starts anew") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Newcomer h(version);
        const auto kept = h.engine->dump();
        h.network.leave(h.id);
        h.tick();
        h.tick();
        require(h.engine->player(player)->avatar->loading == 0, "nobody is there");
        // A save made while the client loads opens without a session.
        Host opened(version, portal_rules, &kept, 0, true);
        opened.tick();
        opened.join();
        for (int i = 0; i < 4; ++i) opened.tick(); // the word answers the login
        require(opened.engine->player(player)->avatar->loading == 0, "a client that loads at once");
        opened.tick({PlayerHurt{player, 1.f, static_cast<std::uint8_t>(Harm::magic)}});
        require(opened.engine->player(player)->avatar->living.health < 20, "no protection is left over");
    }
}

CIRCUIT_TEST("a new body after death is protected again") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Newcomer h(version);
        h.loaded();
        h.tick({PlayerHurt{player, 1000.f, static_cast<std::uint8_t>(Harm::magic)}});
        h.tick();
        require(h.self().living.dead, "dead");
        h.input(h.play("client_command").varint(0).take());
        for (int i = 0; i < 4 && h.self().living.dead; ++i) h.tick();
        require(!h.self().living.dead && h.self().loading > 50, "a new body");
        h.blow();
        require(h.self().living.health == 20, "protected");
        h.loaded();
        h.blow();
        require(h.self().living.health < 20, "and no longer");
    }
}

// The operation exists since v15, and a world of older rules never meets it.
CIRCUIT_TEST("a world of the rules before these knows no loading client") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto rules : {player_rules, identity_rules}) {
            Host h(version, rules, nullptr, 0, true);
            h.network.ready_clients = false;
            h.join();
            h.tick();
            h.tick({PlayerHurt{player, 1.f, static_cast<std::uint8_t>(Harm::magic)}});
            const auto a = h.engine->player(player)->avatar.value();
            require(!a.loading && a.living.health < 20, "nobody is protected");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar
