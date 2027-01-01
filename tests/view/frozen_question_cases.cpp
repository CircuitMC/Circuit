// SPDX-License-Identifier: AGPL-3.0-only
#include "live_world.hpp"

// A frozen world still gives its players their turns. They leave every block
// and every other entity alone, so questions about those have an answer.
namespace circuit::test::live {
namespace {
struct Questions : Live {
    std::size_t seen{};
    explicit Questions(const char* version) : Live(version, nullptr) {
        turn({SetBlock{{9, 2, 9}, blocks::stone().raw()}});
        // The column needs some turns before it takes a creature.
        for (int i = 0; i < 20 && world->read_engine().dump().levels[0].entities.empty(); ++i) {
            command("summon cow 10.5 2 10.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}");
            turn();
            turn();
        }
        const auto said = answer();
        require(!world->read_engine().dump().levels[0].entities.empty(), "a cow: " + said);
    }
    std::string answer() {
        std::string text;
        for (const auto& packet : selected(id, seen, "system_chat"))
            for (const auto b : packet)
                if (const auto c = static_cast<char>(b); c >= ' ' && c <= '~') text += c;
        return text;
    }
    std::string ask(std::string_view question) {
        command(question);
        (void)frozen_turn();
        return answer();
    }
    void expect(std::string_view question, std::string_view reply, std::string_view when) {
        const auto said = ask(question);
        require(said.contains(reply), std::string(when) + ": " + std::string(question) + " -> " + said.substr(0, 200));
    }
};
} // namespace

CIRCUIT_TEST("blocks and entities are readable while a frozen world holds only the turns of its players") {
    for (const auto* version : releases) {
        Questions h(version);
        h.freeze();
        for (const auto when : {"first turn", "second turn", "third turn"}) {
            require(h.frozen_turn(), when);
            h.expect("execute if block 9 2 9 stone", "Test passed", when);
            h.expect("execute if loaded 9 2 9", "Test passed", when);
            h.expect("execute if entity @e[type=cow]", "conditional.pass_count", when);
            h.expect("data get entity @e[type=cow,limit=1] Health", "commands.data.entity.query", when);
            h.expect("execute if entity @a[level=0]", "conditional.pass_count", when);
        }
        // A step is a turn of the player as well.
        h.input(h.packets.play("move_player_pos").f64(8.6).f64(middle.y).f64(8.5).u8(1).take());
        h.expect("execute if block 9 2 9 stone", "Test passed", "after a step");
    }
}

CIRCUIT_TEST("a frozen world withholds its blocks once a change waits for the next tick") {
    for (const auto* version : releases) {
        Questions h(version);
        h.freeze();
        require(h.frozen_turn(), "a turn of the player");
        require(h.world->commands().admit(SetBlock{{9, 2, 9}, blocks::glass().raw()}).has_value(), "a change");
        require(!h.frozen_turn(), "it waits for the tick");
        h.expect("execute if block 9 2 9 stone", "may be pending", "before the tick");
        require(!h.ask("data get entity @s Pos").contains("commands.data.entity.query"), "the player may be changed too");
        h.freeze(false);
        h.turn();
        h.freeze();
        (void)h.answer();
        h.expect("execute if block 9 2 9 glass", "Test passed", "after the tick");
    }
}

CIRCUIT_TEST("the word of a loading client passes while the world is frozen") {
    for (const auto* version : releases) {
        Questions h(version);
        h.network->ready_clients = false;
        const PlayerKey bob{11, 12};
        const auto peer = h.join(bob, "Bob");
        require(h.world->read_engine().player(bob)->avatar->loading > 0, "a new body is protected");
        h.freeze();
        require(h.frozen_turn(), "a turn of both players");
        h.network->receive(peer, h.packets.play("player_loaded").take());
        require(h.frozen_turn(), "the word belongs to the players' own turns");
        (void)h.answer();
        h.expect("execute if block 9 2 9 stone", "Test passed", "after the word");
        h.freeze(false);
        h.turn();
        require(h.world->read_engine().player(bob)->avatar->loading == 0, "the protection is over");
    }
}
} // namespace circuit::test::live
