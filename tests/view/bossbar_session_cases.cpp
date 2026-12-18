// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/bossbar.hpp"

namespace {
using namespace circuit;
using namespace circuit::test;
using avatar::Host;
using Frames = std::vector<protocol::Bytes>;

protocol::Uuid display(const protocol::Bytes& packet) {
    auto data = protocol::open_packet(packet).value();
    const auto id = data.fields.uuid().value();
    require((id.high & 0xf000) == 0x4000 && (id.low >> 62) == 2, "live display id");
    return id;
}

Frames bars(Host& host) {
    return host.selected({host.packet("boss_event")});
}

void create(Host& host) {
    host.command(R"(bossbar add a "Bar")");
    host.command("bossbar set a players @a");
}

CIRCUIT_TEST("a committed boss bar has one display for all viewers until removal and survives a player reconnect") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host host(id, portal_rules, nullptr, 0, true);
        host.join();
        const auto peer = host.network.connect(host.bundle.protocol);
        const auto other = peer->id();
        host.network.admit({peer, {protocol::Uuid{1,6}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        host.tick();
        std::size_t offset{};
        const std::vector filter{host.packet("boss_event")};
        require(bars(host).empty() && host.selected(other, offset, filter).empty(), "empty world");
        create(host);
        host.sessions.process(host.network, host.out, *host.engine);
        host.out.flush();
        require(bars(host).empty() && host.selected(other, offset, filter).empty() &&
                host.engine->boss_snapshot().empty(), "no provisional display");
        host.tick();
        const auto first = bars(host);
        require(first.size() == 1 && first == host.selected(other, offset, filter), "shared creation");
        const auto shown = display(first.front());
        const auto initial = host.engine->boss_snapshot();
        require(initial.image().entries.size() == 1 &&
                view::boss_join(host.wire, shown, initial.image().entries.front().second, avatar::player) == first.front(),
                "complete initial state");
        host.network.leave(host.id);
        host.join();
        host.read = 0;
        host.tick();
        require(bars(host) == first && host.selected(other, offset, filter).empty(), "only the returning member receives add");
        host.command("bossbar set a value 75");
        host.command("bossbar set a value 75");
        host.command("bossbar set a visible false");
        host.command("bossbar set a value 100");
        host.tick();
        const Frames remove{host.wire.boss_progress(shown, .75f), host.wire.boss_remove(shown)};
        require(bars(host) == remove && host.selected(other, offset, filter) == remove,
                "unchanged and hidden values have no delta");
        host.command("bossbar set a visible true");
        host.command("bossbar set a players @s");
        host.tick();
        const auto returned = bars(host);
        require(returned.size() == 1 && display(returned.front()) == shown &&
                host.selected(other, offset, filter) == Frames{returned.front(), host.wire.boss_remove(shown)},
                "visible identity retained while membership changes");
        host.command("bossbar remove a");
        create(host);
        host.tick();
        const auto next = bars(host);
        require(next.size() == 2 && next.front() == host.wire.boss_remove(shown) && display(next.back()) != shown &&
                host.selected(other, offset, filter) == Frames{next.back()}, "replacement uses a different identity");
        const auto saved = host.engine->dump();
        Host restored(id, portal_rules, &saved, 0, false);
        restored.join();
        restored.tick();
        const auto login = bars(restored);
        require(login.size() == 1 && view::boss_join(restored.wire, display(login.front()),
                saved.bossbars.image().entries.front().second, avatar::player) == login.front(),
                "cold login receives saved membership without an operator grant");
        restored.command("bossbar remove a");
        restored.tick();
        require(restored.engine->boss_snapshot() == saved.bossbars && bars(restored).empty(), "no unauthorized mutation");
    }
}

CIRCUIT_TEST("a frozen HUD publishes mixed receipts and queries in order exactly once across the closing advance") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        (void)bars(h);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto state = h.engine->dump();
        auto previous = runtime::strict_engine_factory()(h.bundle, 7, {}, &state);
        const auto publish = [&] {
            h.sessions.publish(*previous, h.out);
            h.out.flush();
        };
        const auto freeze = [&](bool check) {
            h.sessions.process(h.network, h.out, *previous);
            const auto commands = h.queue.drain();
            const auto receipt = h.engine->apply_command_prefix(commands);
            if (check) {
                require(receipt.bossbars.size() == 2 && receipt.scores.size() == 2, "mixed prefix");
                const auto reject = [&](const runtime::CommandPrefix& broken) {
                    bool failed = false;
                    try { h.sessions.commit_prefix(commands, broken); }
                    catch (const std::logic_error&) { failed = true; }
                    require(failed, "reject before any projection");
                };
                auto bad = receipt;
                bad.bossbars.pop_back();
                reject(bad);
                bad = receipt;
                bad.bossbars.front().result = std::unexpected(BossError::duplicate);
                reject(bad);
                bad = receipt;
                bad.bossbars.front().admission = bad.scores.front().admission;
                reject(bad);
                bad = receipt;
                bad.bossbars.front().command.id = "other:foreign";
                reject(bad);
                bad = receipt;
                bad.bossbars.push_back(bad.bossbars.back());
                reject(bad);
            }
            h.sessions.commit_prefix(commands, receipt);
            publish();
        };
        h.command("scoreboard objectives add Count dummy");
        h.command("scoreboard players set @s Count 1");
        create(h);
        h.command("scoreboard players get @s Count");
        freeze(true);
        const std::vector filter{h.packet("boss_event"), h.packet("system_chat")};
        const auto frames = h.selected(filter);
        require(frames.size() == 6 && protocol::open_packet(frames[3])->id == h.packet("boss_event") &&
                frames.back() == h.wire.system_chat(protocol::nbt::text("Alice has 1 [Count]")),
                "read follows the preceding boss write");
        const auto shown = display(frames[3]);
        h.command("bossbar set a value 50");
        h.command("scoreboard players get @s Count");
        h.command("scoreboard players set @s Count 2");
        h.command("bossbar set a value 75");
        freeze(false);
        const auto more = h.selected(filter);
        require(more.size() == 6 && more[0] == h.wire.boss_progress(shown, .5f) && more[2] == frames.back() &&
                more[4] == h.wire.boss_progress(shown, .75f), "second prefix only with interleaved query");
        publish();
        require(h.selected(filter).empty(), "no duplicate frozen update");
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected(filter).empty() && h.engine->boss_updates().size() == 4 &&
                h.engine->boss_snapshot().image().entries.front().second.value == 75, "no repeated close");
    }
}

CIRCUIT_TEST("a disconnected command source never leaks a boss bar reply to the next slot generation") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        const auto old = h.id;
        create(h);
        h.network.leave(old);
        h.join();
        h.read = 0;
        h.tick();
        require(h.id.slot == old.slot && h.id.generation != old.generation, "reused connection slot");
        const auto observed = h.selected({h.packet("boss_event"), h.packet("system_chat")});
        require(observed.size() == 1 && protocol::open_packet(observed.front())->id == h.packet("boss_event"),
                "current membership only, no success feedback from the stale connection");
        Host earlier(id, player_rules, nullptr, 0, true);
        earlier.join();
        earlier.tick();
        create(earlier);
        earlier.tick();
        require(earlier.engine->boss_snapshot().empty() && bars(earlier).empty(), "no legacy delivery");
    }
}
} // namespace
