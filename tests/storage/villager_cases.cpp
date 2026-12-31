// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>
#include <bit>

// The optional fields of a villager's record: each has a bit of the session
// byte, and a record without them keeps the bytes of earlier releases.
namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using Bytes = std::vector<std::byte>;
constexpr circuit::entity::Uuid ns{17, 19};

storage::Checkpoint hall(const char* id, std::uint16_t delay) {
    storage::Checkpoint c{id, std::string(portal_rules), 7, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 2;
    auto& level = c.state.level(DimensionId::overworld);
    level.chunks.push_back({{0, 0}, 1, ChunkLevel::unloaded, 34, 34});
    auto& e = level.entities.emplace_back(EntityKind::villager);
    e.position = {2.5, 64, 3.5};
    e.id = {1};
    e.uuid = {31, 41};
    e.seeded = true;
    e.mob().health = 20.f;
    e.edit_resident().gift_delay = delay;
    return c;
}

Bytes saved(const storage::Checkpoint& c) { return storage::encode_checkpoint(c, {.compression_level = 0}); }

// A checkpoint ends with the sizes of its body, the body as one stored
// zlib block and a SHA-256 of everything before.
constexpr std::size_t digest_size = 32, block_header = 7, block_end = 4;
std::size_t body_start(const Bytes& bytes) {
    for (std::size_t at = 8; at + 8 + block_header + block_end + digest_size < bytes.size(); ++at) {
        std::uint64_t size{};
        for (std::size_t i = 0; i < 8; ++i) size = (size << 8) | std::to_integer<std::uint64_t>(bytes[at + i]);
        if (size == bytes.size() - digest_size - at - 8 && bytes[at + 8] == std::byte{0x78}) return at + 8;
    }
    require(false, "the checkpoint has a body");
    return 0;
}

Bytes body(const Bytes& bytes) {
    const auto at = static_cast<std::ptrdiff_t>(body_start(bytes) + block_header);
    return {bytes.begin() + at, bytes.end() - static_cast<std::ptrdiff_t>(digest_size + block_end)};
}

Bytes with_body(const Bytes& bytes, const Bytes& next) {
    const auto start = body_start(bytes);
    const auto packed = protocol::deflate_bytes(next, 0);
    protocol::Writer w;
    w.raw(std::span(bytes).first(start - 16)).i64(static_cast<std::int64_t>(next.size())).i64(static_cast<std::int64_t>(packed.size())).raw(packed);
    auto out = w.take();
    const auto hex = storage::sha256_hex(out);
    for (std::size_t i = 0; i < hex.size(); i += 2) out.push_back(std::byte(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return out;
}

auto read(const Bytes& bytes) { return storage::decode_checkpoint(bytes, {.expected_entity_namespace = ns}); }
} // namespace

CIRCUIT_TEST("a villager's countdown to a gift is stored only when it runs") {
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto calm = hall(id, 0), waiting = hall(id, 0x1234);
        for (const auto* c : {&calm, &waiting}) {
            const auto back = read(saved(*c));
            require(back && *back == *c && digest(back->state) == digest(c->state), "the countdown survives");
        }
        require(digest(calm.state) != digest(waiting.state), "the digest covers the countdown");
        const auto before = body(saved(calm)), after = body(saved(waiting));
        require(with_body(saved(calm), before) == saved(calm), "the test rebuilds a checkpoint");
        const auto flags = static_cast<std::size_t>(std::ranges::mismatch(before, after).in1 - before.begin());
        auto expected = before;
        expected[flags] |= std::byte{0x80};
        const std::byte added[]{std::byte{0x20}, std::byte{0x12}, std::byte{0x34}};
        expected.insert(expected.begin() + static_cast<std::ptrdiff_t>(flags + 1), std::begin(added), std::end(added));
        require(after == expected, "a session byte with bit 5 and two bytes are all that is added to the earlier layout");

        const auto refused = [&](std::uint8_t session, std::uint16_t delay) {
            auto bad = after;
            bad[flags + 1] = std::byte{session};
            bad[flags + 2] = std::byte(delay >> 8);
            bad[flags + 3] = std::byte(delay & 255);
            return !read(with_body(saved(waiting), bad));
        };
        require(!refused(0x20, VillageState::longest_gift_delay), "the longest countdown is read");
        require(refused(0x20, 0), "a countdown of zero has no bit");
        require(refused(0x20, VillageState::longest_gift_delay + 1), "no countdown is longer than a gift's");
        require(refused(0x40, 1) && refused(0x80, 1) && refused(0, 1), "unknown bits and an empty session byte are refused");
    }
}
