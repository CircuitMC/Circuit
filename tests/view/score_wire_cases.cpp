// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/score_wire.hpp"
#include <circuit/protocol/nbt.hpp>

namespace {
using namespace circuit;
using namespace circuit::server;
using circuit::test::require;
using protocol::Bytes;

// Unframed packets written independently from the protocol field layouts.
Bytes packet(int id, std::initializer_list<unsigned> body) {
    Bytes bytes{static_cast<std::byte>(id)};
    for (auto byte : body) bytes.push_back(static_cast<std::byte>(byte));
    return bytes;
}

CIRCUIT_TEST("scoreboard wire primitives distinguish removal, display clearing and resets on both protocols") {
    for (int version : {769, 772}) {
        ScoreWire wire(version);
        const int id = version == 769 ? 0x64 : 0x63;
        const int display = version == 769 ? 0x5c : 0x5b;
        const int set = version == 769 ? 0x68 : 0x67;
        const int reset = version == 769 ? 0x49 : 0x48;
        Scoreboard board;
        require(board.create("A").has_value(), "objective");
        require(wire.objective(board, "A") == packet(id, {1,'A',0,8,0,1,'A',0,0}), "integer objective");
        require(board.rename("A", "🪣") && board.render("A", true), "modify");
        require(wire.objective(board, "A", true) ==
                packet(id, {1,'A',2,8,0,6,0xed,0xa0,0xbe,0xed,0xba,0xa3,1,0}), "modified UTF-8 and hearts");
        require(wire.remove("A") == packet(id, {1,'A',1}), "remove has no presentation fields");
        require(wire.display(1, "A") == packet(display, {1,1,'A'}) &&
                wire.display(18, {}) == packet(display, {18,0}), "clear uses an empty string");
        require(wire.score({"#x","A"}, -1) == packet(set, {2,'#','x',1,'A',255,255,255,255,15,0,0}) &&
                wire.score({"x","A"}, 0) == packet(set, {1,'x',1,'A',0,0,0}), "signed score and absent formatting");
        require(wire.reset("x", "A") == packet(reset, {1,'x',1,1,'A'}) &&
                wire.reset("x", {}) == packet(reset, {1,'x',0}), "reset uses optional objective");
    }
}

CIRCUIT_TEST("score snapshots define only displayed objectives once before any references") {
    for (int version : {769, 772}) {
        ScoreWire wire(version);
        Scoreboard board;
        require(board.create("z") && board.create("off") && board.create("a") && board.set({"#x","z"}, -2) &&
                board.set({"Bob","z"}, 0) && board.set({"Bob","off"}, 10), "three objectives");
        require(wire.snapshot(board).empty(), "an unbound score stays off the wire");
        require(board.display(18, "z") && board.display(0, "z") && board.display(1, "a"), "three slots");
        const auto expected = std::vector<Bytes>{
            wire.objective(board, "z"), wire.display(0, "z"), wire.display(18, "z"), wire.score({"#x","z"}, -2),
            wire.score({"Bob","z"}, 0), wire.objective(board, "a"), wire.display(1, "a")};
        const auto before = board;
        require(wire.snapshot(board) == expected && board == before, "read-only, no duplication");
        require(board.remove("z") && wire.snapshot(board) == std::vector<Bytes>{wire.objective(board, "a"), wire.display(1, "a")},
                "no dangling references");
    }
}

CIRCUIT_TEST("score snapshots project one holder order across objectives and retain arithmetic zeros") {
    for (int version : {769, 772}) {
        const ScoreWire wire(version);
        Scoreboard board;
        require(board.create("rank") && board.create("side") && board.display(1, "rank") &&
                board.display(2, "side"), "bind independent objectives");
        require(board.set({"Aa", "side"}, 9) && board.set({"BB", "rank"}, -1) &&
                board.set({"BB", "side"}, 1) && board.set({"Aa", "rank"}, 2), "equal holder hashes");
        require(board.operate({"Missing", "rank"}, ScoreOperation::divide, {"Missing", "rank"}) ==
                std::unexpected(ScoreError::division_by_zero), "the arithmetic operation fails");
        const auto expected = std::vector<Bytes>{
            wire.objective(board, "rank"), wire.display(1, "rank"), wire.score({"Missing", "rank"}, 0),
            wire.score({"BB", "rank"}, -1), wire.score({"Aa", "rank"}, 2),
            wire.objective(board, "side"), wire.display(2, "side"), wire.score({"BB", "side"}, 1),
            wire.score({"Aa", "side"}, 9)};
        require(wire.snapshot(board) == expected, "same relative order across slots, no record dropped");
    }
}

CIRCUIT_TEST("score packets validate identifiers before encoding and preserve component boundaries") {
    const auto rejected = [](auto fn) {
        try { (void)fn(); } catch (const std::invalid_argument&) { return true; }
        return false;
    };
    require(rejected([] { return ScoreWire(-1); }), "no unknown table");
    ScoreWire wire(772);
    Scoreboard board;
    require(rejected([&] { return wire.objective(board, "missing"); }) &&
            rejected([&] { return wire.remove(""); }) &&
            rejected([&] { return wire.display(Scoreboard::slot_count, "x"); }) &&
            rejected([&] { return wire.display(0, ""); }) &&
            rejected([&] { return wire.score({"x", "bad id"}, 0); }) &&
            rejected([&] { return wire.reset("*", {}); }) &&
            rejected([&] { return wire.reset("x", "bad id"); }), "invalid references");
    const std::string title(Scoreboard::max_display_bytes, '\0');
    require(board.create("n", title).has_value(), "maximum component");
    const auto packet = wire.objective(board, "n");
    protocol::Reader in(packet);
    require(in.varint() == 0x63 && in.string() == "n" && in.u8() == 0 &&
            protocol::nbt::read_network(in) == protocol::nbt::text(title) && in.varint() == 0 &&
            in.boolean() == false && in.remaining() == 0, "full modified UTF component and exact field boundaries");
}
} // namespace
