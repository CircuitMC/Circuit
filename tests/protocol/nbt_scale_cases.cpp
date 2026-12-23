// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/nbt.hpp>
#include <chrono>
#include <string>

namespace circuit::test {
namespace {
namespace nbt = protocol::nbt;

protocol::Bytes fields(int count, int first = 0) {
    protocol::Writer w;
    w.u8(10);
    for (int i = 0; i < count; ++i) {
        const auto key = std::to_string(first + i);
        w.u8(1).u16(static_cast<std::uint16_t>(key.size()));
        for (char c : key) w.u8(static_cast<std::uint8_t>(c));
        w.u8(static_cast<std::uint8_t>(i));
    }
    return w.u8(0).take();
}

nbt::Tag decode(const protocol::Bytes& bytes) {
    protocol::Reader r(bytes);
    return nbt::read_network(r).value();
}

CIRCUIT_TEST("a compound of many fields decodes in time proportional to its size") {
    using Clock = std::chrono::steady_clock;
    const auto measure = [](int count) {
        const auto bytes = fields(count);
        auto best = Clock::duration::max();
        for (int i = 0; i < 3; ++i) {
            const auto start = Clock::now();
            const auto tag = nbt::canonical(decode(bytes));
            best = std::min(best, Clock::now() - start);
            require(tag.keys().size() == static_cast<std::size_t>(count), "every field is kept");
        }
        return best;
    };
    // Sixteen times the fields cost about 256 times as much when every
    // field scans its predecessors, and about 20 times with an index.
    const auto small = measure(1000), large = measure(16000);
    require(large < 100 * small, "decoding is not quadratic");
}

CIRCUIT_TEST("repeated names in large and small compounds keep their first place and last value") {
    for (int count : {3, 15, 16, 17, 18, 40, 1000}) {
        auto bytes = fields(count);
        bytes.pop_back();
        // Repeat the middle name with a different type, then the last.
        for (int key : {count / 2, count - 1}) {
            const auto name = std::to_string(key);
            protocol::Writer w;
            w.u8(8).u16(static_cast<std::uint16_t>(name.size()));
            for (char c : name) w.u8(static_cast<std::uint8_t>(c));
            w.u16(1).u8('x');
            bytes.insert(bytes.end(), w.bytes().begin(), w.bytes().end());
        }
        bytes.push_back({});
        const auto tag = decode(bytes);
        auto expected = nbt::Tag::compound();
        for (int i = 0; i < count; ++i)
            expected.set(std::to_string(i), i == count / 2 || i == count - 1
                ? nbt::Tag::string("x") : nbt::Tag::byte(static_cast<std::int8_t>(i)));
        require(tag == expected, "order and last value");
        protocol::Reader r(bytes);
        require(nbt::read_network(r, {.reject_duplicate_keys = true}).error() == protocol::CodecError::malformed,
                "strict readers still reject the repetition");
        const auto unique = fields(count);
        protocol::Reader accepted(unique);
        require(nbt::read_network(accepted, {.reject_duplicate_keys = true}).has_value(), "unique names pass");
    }
}

} // namespace
} // namespace circuit::test
