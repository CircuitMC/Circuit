// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../../src/view/command_feedback.hpp"
#include "../../src/server/wire.hpp"

namespace circuit::test {
// "Alice joined the game" or "Alice left the game" as official servers send it.
inline protocol::Bytes presence(const server::Wire& wire, protocol::Uuid id, const std::string& name, bool joined) {
    using protocol::nbt::Tag;
    auto with = Tag::list(protocol::nbt::TagType::compound);
    with.push(view::command_feedback::display_player(id, name, wire.protocol() == 772));
    auto line = Tag::compound();
    line.set("with", std::move(with));
    line.set("color", Tag::string("yellow"));
    line.set("translate", Tag::string(joined ? "multiplayer.player.joined" : "multiplayer.player.left"));
    return wire.system_chat(line);
}
} // namespace circuit::test
