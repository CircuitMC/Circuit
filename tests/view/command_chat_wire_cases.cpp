// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../../src/server/registries.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <stdexcept>

namespace circuit::test {
namespace {
CIRCUIT_TEST("command chat uses the synchronized holder and sends the target only with a private echo") {
    using namespace protocol;
    using nbt::Tag;
    using Kind = server::Wire::CommandChat;
    for (const int version : {769, 772}) {
        const server::Wire wire(version);
        const auto& registries = *server::synced_registries(version);
        const auto chat = std::ranges::find(registries, "minecraft:chat_type", &server::RegistryEntries::registry);
        require(chat != registries.end(), "declared chat types");
        const auto text = Tag::string("Test"), name = Tag::string("Ada"), target = Tag::string("Fox");
        const auto check = [&](Kind kind, int index, std::string_view type) {
            require(chat->entries.at(index) == type, "type follows the actual registry");
            const bool outgoing = kind == Kind::outgoing;
            Writer gold;
            gold.varint(version == 769 ? 0x1e : 0x1d);
            gold.u8(8).u16(4).u8('T').u8('e').u8('s').u8('t').varint(index + 1);
            gold.u8(8).u16(3).u8('A').u8('d').u8('a').boolean(outgoing);
            if (outgoing) gold.u8(8).u16(3).u8('F').u8('o').u8('x');
            require(wire.command_chat(kind, text, name, outgoing ? &target : nullptr) == gold.take(),
                    "no signed-chat fields or delivery index");
            bool refused{};
            try {
                wire.command_chat(kind, text, name, outgoing ? nullptr : &target);
            } catch (const std::invalid_argument&) {
                refused = true;
            }
            require(refused, "private target only on an outgoing packet");
        };
        check(Kind::action, 1, "minecraft:emote_command");
        check(Kind::incoming, 2, "minecraft:msg_command_incoming");
        check(Kind::outgoing, 3, "minecraft:msg_command_outgoing");
        check(Kind::announce, 4, "minecraft:say_command");
    }
}
} // namespace
} // namespace circuit::test
