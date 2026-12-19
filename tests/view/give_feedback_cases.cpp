// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/give_feedback.hpp"
#include "../support/check.hpp"
#include "../support/net_fakes.hpp"
#include <bit>
#include <limits>
#include <stdexcept>

namespace circuit::test {
namespace {

net::ConnId add_recipient(MemoryNetwork& network, int version) {
    net::JoinRequest j{};
    j.peer = network.connect(version);
    const auto id = j.peer->id();
    network.admit(std::move(j));
    return id;
}

std::string hex(const protocol::Bytes& bytes) {
    constexpr auto alphabet = "0123456789abcdef";
    std::string result;
    for (const auto byte : bytes) {
        const auto value = std::to_integer<unsigned>(byte);
        result += alphabet[value >> 4];
        result += alphabet[value & 15];
    }
    return result;
}

contracts::ComponentPatch extra(int version) {
    const auto tag = protocol::Writer().u8(10).u8(8).u16(4).raw(protocol::as_bytes("kind"))
        .u16(5).raw(protocol::as_bytes("extra")).u8(0).take();
    return contracts::ComponentPatch::make(version, {{0, tag}}, {}, {});
}

CIRCUIT_TEST("given items preserve the initial stack, yaw and version-specific motion repeat") {
    // Local three-player observations, normalized to a fixed synthetic UUID.
    // A fully accepted bow produces a single item. The second case has room
    // for 25 of 50 arrows. A full inventory drops all 66 tagged arrows in two stacks.
    struct Sample {
        int version;
        view::GivenItem item;
        std::vector<std::string> packets;
    };
    constexpr protocol::Uuid uuid{0x0123456789abcdefULL, 0xfedcba9876543210ULL};
    constexpr contracts::Vec3 pos{9.5, -58.68000000715256, 6.5};
    const Sample samples[]{
        {769, {4, uuid, pos, {-96/8000., 94/8000., 2335/8000.}, 104*360.f/256, {832, 1}},
         {"00", "01040123456789abcdeffedcba9876543210444023000000000000c04d570a3d800000401a00000000000000680000ffa0005e091f",
          "5d04080701c0060000ff", "5f04ffa0005e091f", "00"}},
        {772, {4, uuid, pos, {-77/8000., 641/8000., 2517/8000.}, 46*360.f/256, {858, 1}},
         {"00", "01040123456789abcdeffedcba9876543210454023000000000000c04d570a3d800000401a000000000000002e0000ffb3028109d5",
          "5c04080701da060000ff", "00"}},
        {769, {44, uuid, pos, {-52/8000., 932/8000., 2332/8000.}, 60*360.f/256, {833, 25}},
         {"00", "012c0123456789abcdeffedcba9876543210444023000000000000c04d570a3d800000401a000000000000003c0000ffcc03a4091c",
          "5d2c080719c1060000ff", "5f2cffcc03a4091c", "00"}},
        {772, {44, uuid, pos, {-110/8000., 806/8000., 2410/8000.}, 212*360.f/256, {859, 25}},
         {"00", "012c0123456789abcdeffedcba9876543210454023000000000000c04d570a3d800000401a00000000000000d40000ff920326096a",
          "5c2c080719db060000ff", "00"}},
        {769, {46, uuid, pos, {25/8000., 505/8000., 2460/8000.}, 103*360.f/256, {833, 64, 0, extra(769)}},
         {"00", "012e0123456789abcdeffedcba9876543210444023000000000000c04d570a3d800000401a00000000000000670000001901f9099c",
          "5d2e080740c1060100000a0800046b696e640005657874726100ff", "5f2e001901f9099c", "00"}},
        {769, {47, uuid, pos, {31/8000., 870/8000., 2481/8000.}, 86*360.f/256, {833, 2, 0, extra(769)}},
         {"00", "012f0123456789abcdeffedcba9876543210444023000000000000c04d570a3d800000401a00000000000000560000001f036609b1",
          "5d2f080702c1060100000a0800046b696e640005657874726100ff", "5f2f001f036609b1", "00"}},
        {772, {46, uuid, pos, {95/8000., 743/8000., 2349/8000.}, 190*360.f/256, {859, 64, 0, extra(772)}},
         {"00", "012e0123456789abcdeffedcba9876543210454023000000000000c04d570a3d800000401a00000000000000be0000005f02e7092d",
          "5c2e080740db060100000a0800046b696e640005657874726100ff", "00"}},
        {772, {47, uuid, pos, {128/8000., 879/8000., 2424/8000.}, 131*360.f/256, {859, 2, 0, extra(772)}},
         {"00", "012f0123456789abcdeffedcba9876543210454023000000000000c04d570a3d800000401a000000000000008300000080036f0978",
          "5c2f080702db060100000a0800046b696e640005657874726100ff", "00"}},
    };
    for (const auto& [version, item, packets] : samples) {
        const server::Wire wire(version, {});
        MemoryNetwork network(version == 769 ? -1 : 0);
        MemoryOutbox out(network);
        const auto recipient = add_recipient(network, version);
        const auto other = add_recipient(network, version);
        const auto metadata = send_given_item(wire, recipient, item, out);
        require(hex(metadata) == packets[2] && out.pending() == packets.size(), "exact reusable slot, no flush");
        out.flush();
        require(network.delivered(other).frames.empty(), "one recipient");
        const auto& frames = network.delivered(recipient).frames;
        require(frames.size() == packets.size(), "no sound or extra metadata");
        for (std::size_t i = 0; i < frames.size(); ++i) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(network.threshold());
            decoder.feed(frames[i]).value();
            require(hex(decoder.next().value().value()) == packets[i], "complete observed bundle in order");
        }
    }
}

CIRCUIT_TEST("given item pickup sounds carry the observed holder category pitch volume and seed") {
    const auto pickup = server::Wire::PlayerSound::item_pickup;
    const auto sound = [&](int version, std::uint32_t pitch, std::int64_t seed) {
        return hex(server::Wire(version, {}).player_sound(pickup, {9.5, -60, 6.5}, .2f, std::bit_cast<float>(pitch), seed));
    };
    require(sound(769, 0x401541a3, 5001743085055792129LL) ==
        "6f9306070000004cfffffe20000000343e4ccccd401541a34569c2d5e2845401", "769 pickup");
    require(sound(772, 0x40350c61, 4280242210223381792LL) ==
        "6eb206070000004cfffffe20000000343e4ccccd40350c613b66799cccff5d20", "772 pickup");
}

CIRCUIT_TEST("invalid given item fields fail before a bundle can open") {
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        MemoryNetwork network(-1);
        MemoryOutbox out(network);
        const auto recipient = add_recipient(network, version);
        const auto reject = [&](auto change) {
            view::GivenItem item{1, {}, {}, {}, 0, {1, 1}};
            change(item);
            bool refused{};
            try { (void)send_given_item(wire, recipient, item, out); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused && !out.pending(), "reject before any packet");
        };
        reject([&](auto& i) { i.stack.components = extra(version == 769 ? 772 : 769); });
        reject([](auto& i) { i.number = 0; });
        reject([](auto& i) { i.yaw = std::numeric_limits<float>::infinity(); });
        reject([](auto& i) { i.velocity.z = std::numeric_limits<double>::quiet_NaN(); });
        reject([](auto& i) { i.stack.item = 0; });
        reject([](auto& i) { i.stack.item = std::numeric_limits<int>::max(); });
        reject([](auto& i) { i.stack.count = 0; });
        reject([](auto& i) { i.stack.count = 100; });
        reject([](auto& i) { i.stack.damage = -1; });
    }
}
} // namespace
} // namespace circuit::test
