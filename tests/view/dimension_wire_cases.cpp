// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <bit>
#include <stdexcept>

namespace circuit::test {
namespace {
using server::Wire;
using enum contracts::DimensionId;

void invalid_join(auto encode) {
    try {
        (void)encode();
    } catch (const std::invalid_argument&) {
        return;
    }
    require(false, "invalid spawn description accepted");
}

CIRCUIT_TEST("login keeps the supplied world order and separates keys from negotiated type IDs") {
    // Two clients entering the same flat world on each official protocol.
    // The order is caller-supplied. It can differ even between fresh runs.
    for (int protocol : {769, 772}) {
        const Wire wire(protocol);
        Wire::JoinGame j{1, 20, 4, 4, 0, 0, 0x7a0b81a1f57055af};
        constexpr std::array other{overworld, the_end, the_nether};
        j.dimensions = protocol == 769 ? contracts::level_order : other;
        require(storage::sha256_hex(wire.join_game(j)) == (protocol == 769
            ? "cfec497f73c89ef8d6ce8165e2f69940b0a4c0c894ff24495cc6b3d05d9b637c"
            : "dc98d5c2955403e48c655b241e8095e936a571e5bebe61ec7a0d37afb26b59a4"), "login, first connection");
        j.entity_id = 2;
        require(storage::sha256_hex(wire.join_game(j)) == (protocol == 769
            ? "696b4f39e6e1c7eec8e2e813254c41ad10186aa7cd39dc5321af5d93775c806c"
            : "dde23f395b420a221704f0324002efcb14e75f16a58aaf0fcbe578cc76fb1961"), "login, second connection");
        j.game_mode = 1;
        j.keep_data = 3;
        struct Visit {
            contracts::DimensionId dimension;
            int type, sea, cooldown;
            std::string_view hash769, hash772;
        };
        constexpr Visit route[] = {
            {the_nether, 3, 32, 0, "6e152f0bbbc7d459f6f5c2a660a01f14bc4a32b721fe4eaded8cb6560a8fa0b4",
             "a4c2cc58cf0f951111362995d4acb99c691d0cfd33a77b5fcd134a229026194a"},
            {the_end, 2, 0, 0, "55abcb9d10eb18a905dc95a357b0c8b16a9f559775a9208371b6aaad7428c47e",
             "0e10d19feaf3c3fb76d17834e81cd551e2c7b92491f1c40d82418073156c429b"},
            {overworld, 0, -63, 0, "68adffe59cc1b30fb115193f8a0ba48fb63571d6b26793aa171711a9a7a5c24f",
             "ed0b0f75498b05ceb0c912099255f30760246ac621c0ab01fe7565f7a9653a7c"},
            {the_nether, 3, 32, 10, "417ee22a1bdc7f55e9be6d24769951a84c46e8994ab89109b0725e4e6368c94f",
             "4390e6e45a7a673d92eeb3865d4b668b345ce5c15016cf33e883ea0e57c8266a"},
            {the_end, 2, 0, 10, "a5800f5ae87bab9d2ea43a8f7bbafae4042ee459f012bdca769ac77dedbfc9e8",
             "eca8d33bc5a0eba60d5b22f40fefaccdcee93644c040622438f90056201dad59"},
        };
        for (const auto& v : route) {
            j.dimension = v.dimension;
            j.dimension_type = v.type;
            j.sea_level = v.sea;
            j.portal_cooldown = v.cooldown;
            require(storage::sha256_hex(wire.respawn(j)) == (protocol == 769 ? v.hash769 : v.hash772),
                    "same seed and flat flag, destination-specific fields");
        }
        j = {1, 20, 4, 4, 0, 1, std::bit_cast<std::int64_t>(UINT64_C(0xdcd06162b3a25ba8))};
        j.last_death = Wire::JoinGame::DeathLocation{overworld, {0, -60, 0}};
        require(storage::sha256_hex(wire.respawn(j)) == (protocol == 769
            ? "9d8b9c201f87d3934c898ab56803fbb31d11740c833e3245d6e63e1953a482ca"
            : "959a3beaaf08550309f6f6911ae3622f5a23b257e83792276cf48d30cf57a0e7"), "death includes the last position without preserving client data");
    }
}

CIRCUIT_TEST("one world login and respawn retain historical bytes until fields are set") {
    for (int version : {769, 772}) {
        const Wire wire(version);
        Wire::JoinGame j{7, 12, 2, 3, 5, 1, -42};
        for (const bool login : {true, false}) {
            const auto encode = [&] { return login ? wire.join_game(j) : wire.respawn(j); };
            const auto legacy = encode();
            protocol::Writer expected;
            const auto packet = login ? (version == 769 ? 44 : 43) : (version == 769 ? 76 : 75);
            expected.varint(packet);
            if (login)
                expected.i32(7).boolean(false).varint(1).string("minecraft:overworld").varint(12).varint(2).varint(3)
                    .boolean(false).boolean(true).boolean(false);
            expected.varint(5).string("minecraft:overworld").i64(-42).u8(1).i8(-1).boolean(false).boolean(true)
                .boolean(false).varint(0).varint(-63).u8(0);
            require(legacy == expected.take(), "legacy layout");

            j.dimensions = contracts::level_order;
            j.dimension = the_nether;
            j.dimension_type = 7;
            j.flat = false;
            j.portal_cooldown = 128;
            j.sea_level = 64;
            j.previous_game_mode = 3;
            j.last_death = Wire::JoinGame::DeathLocation{the_end, {-23, 58, 91}};
            j.keep_data = 1;
            const auto body = encode();
            protocol::Reader r(body);
            require(r.varint().value() == packet, "id");
            if (login) {
                require(r.i32().value() == 7 && !r.boolean().value() && r.varint().value() == 3, "world count");
                for (auto key : contracts::level_order) require(r.string().value() == contracts::dimension_name(key), "key order");
                require(r.varint().value() == 12 && r.varint().value() == 2 && r.varint().value() == 3 && !r.boolean().value() && r.boolean().value() && !r.boolean().value(),
                        "view and spawn options");
            }
            require(r.varint().value() == 7 && r.string().value() == "minecraft:the_nether" && r.i64().value() == -42 && r.u8().value() == 1 &&
                    r.i8().value() == 3 && !r.boolean().value() && !r.boolean().value() && r.boolean().value() && r.string().value() == "minecraft:the_end",
                    "a death in another world uses its own key");
            const auto pos = r.position().value();
            require(pos.x == -23 && pos.y == 58 && pos.z == 91 && r.varint().value() == 128 && r.varint().value() == 64 &&
                    r.u8().value() == (login ? 0 : 1) && !r.remaining(), "dimension-dependent fields and respawn-only mask");
            j = {7, 12, 2, 3, 5, 1, -42};
        }
    }
}

CIRCUIT_TEST("dimension membership and malformed spawn fields fail before packet delivery") {
    const Wire wire(772);
    Wire::JoinGame j;
    const auto login = [&] { return wire.join_game(j); };
    constexpr std::array duplicates{overworld, overworld};
    constexpr auto invalid = static_cast<contracts::DimensionId>(99);
    constexpr std::array unknown{overworld, invalid};
    for (const auto& keys : {duplicates, unknown}) {
        j.dimensions = keys;
        invalid_join(login);
    }
    j.dimensions = {};
    invalid_join(login);
    j.dimensions = std::span(contracts::level_order).subspan(1);
    invalid_join(login);
    j = {};
    const auto reject = [&](auto change) {
        auto bad = j;
        change(bad);
        invalid_join([&] { return wire.join_game(bad); });
        invalid_join([&] { return wire.respawn(bad); });
    };
    reject([&](auto& v) { v.dimension = invalid; });
    reject([](auto& v) { v.dimension_type = -1; });
    reject([](auto& v) { v.portal_cooldown = -1; });
    reject([](auto& v) { v.game_mode = 4; });
    reject([](auto& v) { v.previous_game_mode = -2; });
    reject([](auto& v) { v.previous_game_mode = 4; });
    reject([&](auto& v) { v.last_death = Wire::JoinGame::DeathLocation{invalid, {}}; });
    reject([](auto& v) { v.last_death = Wire::JoinGame::DeathLocation{overworld, {0, 2048, 0}}; });
    j.keep_data = 4;
    invalid_join([&] { return wire.respawn(j); });
}
CIRCUIT_TEST("portal movement carries only the requested relative fields and credits are explicit") {
    for (int version : {769, 772}) {
        const Wire wire(version);
        // The commands before the two portal entries specify absolute angles.
        // The Nether entry keeps both angles. The End sets yaw and keeps pitch.
        const auto commanded = wire.player_position(3, {8.5, 128, 8.5}, 37, -15);
        require(storage::sha256_hex(commanded) == (version == 769
            ? "acd258916504aec7b1e8bf90f1cd1453ef2e22320a68fa765bb0e4f272cc37d2"
            : "2fa7c3b4dcae18a54b9e3e0da2d1d14df4345cf62b3e0d1e19d77055d2e87c28"), "absolute command position");
        const auto nether = wire.player_position(version == 769 ? 7 : 8, {-9.5, 73, -5.5}, 0, 0, 504);
        require(storage::sha256_hex(nether) == (version == 769
            ? "9372b2a3f7e7c571b186aaeced678d840922d9f2166001023844bd44150915f7"
            : "d9d5eefd4eb8ac6df75b3c73497efe020acd1c7c14c8782091fd1432e035f1ba"), "relative heading");
        const auto end = wire.player_position(4, {100.5, 49, 0.5}, 90, 0, 496);
        require(storage::sha256_hex(end) == (version == 769
            ? "a14bc73f1cd26c01bc22a0f9619d175f29864df4a17ad484de215dcd7cf9b1ab"
            : "459d1c7f6b516cafff4f6bf13c01f07cf71753bc1c990654994bfc3b100d3d93"), "absolute yaw");
        const auto motion = wire.player_position(130, {1, 2, 3}, 70, -20, 511, {0.125, -0.25, 0.75});
        protocol::Writer expected;
        expected.varint(version == 769 ? 66 : 65).varint(130).f64(1).f64(2).f64(3)
            .f64(0.125).f64(-0.25).f64(0.75).f32(70).f32(-20).i32(511);
        require(motion == expected.take(), "nonzero velocity and all nine flags in wire order");
        invalid_join([&] { return wire.player_position(1, {}, 0, 0, 512); });
        require(storage::sha256_hex(wire.win_game()) == (version == 769
            ? "31a3e1831f8dc4844204d52eed462a4106ebf387cbc3511ee04ba63aa1274ef6"
            : "a6233002b2bd725a088815a92695570f5925a28a1b77a308feac914b2881c4d3"), "leave via the exit portal");
    }
}

} // namespace
} // namespace circuit::test
