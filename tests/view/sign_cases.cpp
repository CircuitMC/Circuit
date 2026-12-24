// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/sign.hpp>
#include "../../src/server/sign_data.hpp"

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("sign editor ownership and two-way updates are identical during frozen and normal ticks") {
    constexpr BlockPos base{0, 0, 1}, target{0, 1, 1};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool frozen : {false, true}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        std::size_t read{};
        h.network.admit({peer, {protocol::Uuid{8, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.tick({place(base, blocks::stone()), SetPlayerSlot{player, hotbar_first, {items::oak_sign, 1}}});
        h.tick();
        h.selected({});
        h.selected(bob, read, {});
        if (frozen) h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const std::vector ids{h.packet("sound"), h.packet("block_entity_data"), h.packet("open_sign_editor")};
        for (int step = 0; step < 2; ++step) {
            const auto pos = protocol::WirePosition{target.x, target.y, target.z};
            // The engine cannot be read while a prefix is open. The receipt
            // holds the sign then.
            const auto expect = [&](bool send, const gameplay::SignRecord* staged = nullptr) {
                const auto actor = h.selected(ids);
                const auto observer = h.selected(bob, read, ids);
                if (!send) {
                    require(actor.empty() && observer.empty(), "no repeated editor, sound or face update");
                    return;
                }
                gameplay::SignRecord found;
                if (staged) found = *staged;
                else if (const auto be = h.engine->block_entity(DimensionId::overworld, target); be && *be && (*be)->sign)
                    found = (*be)->sign;
                require(bool(found), "new sign is available");
                const auto& board = *found;
                const auto tag = server::sign_data(board, h.bundle.protocol);
                const auto tile = h.wire.block_entity_data(pos, 7, tag);
                if (!step) {
                    require(actor.size() == 2 && actor[0] == h.wire.open_sign_editor(pos, true) && actor[1] == tile,
                            "only the placer opens the sign");
                    require(observer.size() == 2 && protocol::open_packet(observer.front())->id == ids[0] &&
                            observer.back() == tile, "observer hears the placement before receiving the tile");
                } else {
                    require(board.front.lines[0] == "spoken" && board.back.lines[0].empty() &&
                            board.front.lines[2] == "line 3" && !tag.find("id") && !tag.find("components") &&
                            board.editor == PlayerKey{}, "submission consumes the lock");
                    require(actor.size() == 1 && observer == actor && actor.front() == tile,
                            "author and tracker see the new text once");
                }
            };
            if (!step) {
                h.input(h.play("use_item_on").varint(0).position({base.x, base.y, base.z}).varint(1)
                    .f32(.5f).f32(1.f).f32(.5f).boolean(false).boolean(false).varint(1).take());
            } else {
                h.input(h.play("sign_update").position(pos).boolean(true).string("\xc2\xa7" "6spoken", 384)
                    .string("", 384).string("line 3", 384).string("", 384).take());
            }
            if (!frozen) {
                h.tick();
                expect(true);
                continue;
            }
            runtime::EngineOptions options;
            options.overworld_floor_y = -1;
            const auto before = h.engine->dump();
            auto closed = engine_under_test()(h.bundle, 7, options, &before);
            h.sessions.process(h.network, h.out, *closed);
            const auto commands = h.queue.drain();
            require(commands.size() == 1, "one input");
            require(step ? contracts::holds_alternative<PlayerSignUpdate>(commands.front().body) :
                    contracts::get<PlayerUse>(commands.front().body).place_sign_only, "sign input routes");
            const auto receipt = h.engine->apply_command_prefix(commands);
            require(receipt.signs.size() == 1, "one final sign");
            for (unsigned fault = 0; fault < 6; ++fault) {
                auto bad = receipt;
                auto& saved = bad.signs.begin()->second;
                auto sign = *saved;
                if (fault == 0) sign.hanging = true;
                if (fault == 1) sign.editor = {77, 99};
                if (fault == 2) sign.front.color = 99;
                if (fault == 3) sign.front.lines[0] = step ? "other text" : std::string(385, 'A');
                saved = SignRecord(sign);
                if (fault == 4) bad.signs.clear();
                if (fault == 5) ++bad.events.back().c;
                bool refused{};
                try { h.sessions.commit_prefix(commands, bad); }
                catch (const std::logic_error&) { refused = true; }
                require(refused, "incompatible host, lock, text, actor or missing tile refused");
            }
            h.sessions.commit_prefix(commands, receipt);
            for (int pass : {0, 1}) {
                h.sessions.publish(*closed, h.out);
                h.out.flush();
                expect(!pass, &receipt.signs.begin()->second);
            }
            h.engine->advance({});
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            expect(false);
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
