// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {

CIRCUIT_TEST("container projection rejects damage counters which would wrap in a gameplay stack") {
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("container").value();
        const auto damage = codec.type_id("damage").value();
        const protocol::ComponentContext context{.items = 16};
        const auto project = [&](std::int32_t amount) {
            protocol::Writer writer;
            writer.varint(1).varint(1).varint(1).varint(1).varint(0).varint(damage).varint(amount);
            const auto value = codec.canonical_value(type, writer.bytes(), context);
            require(value.has_value(), "an in-range protocol VarInt");
            const auto patch = contracts::ComponentPatch::make(version, {{type, *value}}, {}, {});
            return codec.container_of(patch, context, [](std::int32_t id) -> std::optional<std::uint16_t> {
                if (id == 1) return 1;
                return {};
            });
        };
        const auto max = project(65535);
        require(max && max->size() == 1 && max->front().damage == 65535, "upper stored counter survives");
        auto bad = *max;
        bad.front().components = contracts::ComponentPatch::make(version, {{damage, {std::byte{0}}}}, {}, {});
        const auto map = [](std::uint16_t) { return std::optional<std::int32_t>{1}; };
        require(!codec.with_container({}, bad, context, map), "no raw damage without item defaults");
        require(!project(65536) && !project(65537), "neither zero nor one after truncation");
    }
}

CIRCUIT_TEST("container projection distinguishes sparse slots and absent components from incompatible or malformed data") {
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto& other = *protocol::ComponentCodec::for_protocol(version == 769 ? 772 : 769);
        const auto type = codec.type_id("container").value();
        const protocol::ComponentContext ctx{.items = 16};
        const auto map = [](auto id) -> std::optional<std::uint16_t> {
            if (id == 1) return 1;
            return {};
        };
        const auto empty = codec.container_of({}, ctx, map);
        require(empty && empty->empty(), "an absent component denotes an empty box");
        const auto removed = contracts::ComponentPatch::make(version, {}, {type}, {});
        require(codec.container_of(removed, ctx, map) == empty, "a removed default has no contents");
        require(!other.container_of(removed, ctx, map) && !other.with_container(removed, {}, ctx, map),
                "a patch from another protocol is never empty by accident");
        std::vector<contracts::ItemStack> slots(256);
        slots[255] = {1, 2};
        const auto encoded = codec.with_container({}, slots, ctx, map).value();
        const auto decoded = codec.container_of(encoded, ctx, map);
        require(decoded && *decoded == slots, "sparse slot 255 and all preceding empty slots");
        require(!codec.container_of(encoded, ctx, {}), "missing mapping");
        require(!codec.container_of(encoded, ctx, [](auto) { return std::optional<std::uint16_t>(0); }), "no item zero");
        slots.push_back({1, 1});
        require(!codec.with_container({}, slots, ctx, map), "no slot 256");
        slots.resize(1);
        slots.front() = {1, 1, 0, removed};
        require(!other.with_container({}, slots, ctx, map), "nested child protocol mismatch");

        // A replay patch is length-delimited independently of the nested protocol value.
        // Feed a well-framed outer patch whose container bytes are malformed.
        const auto from_replay = [&](const protocol::Bytes& bytes) {
            std::vector<std::byte> record;
            const auto put = [&](std::uint32_t v, unsigned n) {
                while (n--) { record.push_back(static_cast<std::byte>(v & 255)); v >>= 8; }
            };
            put(version, 4);
            put(1, 2);
            put(type, 2);
            put(static_cast<std::uint32_t>(bytes.size()), 4);
            record.insert(record.end(), bytes.begin(), bytes.end());
            record.resize(record.size() + 8);
            std::span<const std::byte> input(record);
            const auto patch = contracts::read_patch(input);
            require(patch && input.empty(), "whole replay value");
            return codec.container_of(*patch, ctx, map);
        };
        const auto holes = from_replay(protocol::Writer{}.varint(2).varint(0).varint(0).take());
        require(holes && *holes == std::vector<contracts::ItemStack>(2), "slots are empty, not a decode failure");
        for (const auto& bytes : std::vector<protocol::Bytes>{
                {}, protocol::Writer{}.varint(0).u8(1).take(), protocol::Writer{}.varint(1).varint(0).u8(0).take(),
                protocol::Writer{}.varint(257).take(), protocol::Writer{}.varint(1).varint(100).take(),
                protocol::Writer{}.varint(1).varint(1).varint(0).take(), protocol::Writer{}.varint(1).varint(1).varint(1).take(),
                protocol::Writer{}.varint(1).varint(1).varint(2).varint(0).varint(0).take()})
            require(!from_replay(bytes), "malformed or unresolvable content is not an empty projection");
    }
}

CIRCUIT_TEST("bundle projection preserves ordered nested stacks beside sparse containers on both releases") {
    using Stack = contracts::ItemStack;
    constexpr auto dense = protocol::ComponentCodec::StackList::bundle;
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto& other = *protocol::ComponentCodec::for_protocol(version == 769 ? 772 : 769);
        const auto type = codec.type_id("bundle_contents").value();
        const protocol::ComponentContext context{.items = 16};
        const auto map = [](auto id) { return std::optional<std::uint16_t>(id); };
        const auto read = [&](const contracts::ComponentPatch& patch) {
            return codec.container_of(patch, context, map, nullptr, dense);
        };
        const auto write = [&](std::vector<Stack> items, const contracts::ComponentPatch& base = {}) {
            return codec.with_container(base, items, context, map, nullptr, dense);
        };
        require(write({})->empty() && read({})->empty(), "plain bundle");
        const auto full = write({{1, 64}}).value();
        require(full.added().size() == 1 && full.added().front().type == type &&
                read(full).value() == std::vector<Stack>{{1, 64}}, "one full stack");
        require(codec.container_of(full, context, map)->empty(), "the regular container stays empty");
        const std::vector<Stack> slots{{}, {3, 2}};
        const auto sparse = codec.with_container({}, slots, context, map).value();
        const std::vector<Stack> nested{{2, 1, 0, write({{3, 2}}).value()}, {4, 1, 123}, {1, 3}};
        const auto combined = write(nested, sparse).value();
        require(read(combined).value() == nested && codec.container_of(combined, context, map).value() == slots,
                "nested bundle, damaged stack and unrelated sparse list");
        require(write({}, combined).value() == sparse, "last withdrawal restores the original patch");
        require(!other.container_of(combined, context, map, nullptr, dense), "no foreign component ids");
        const auto disabled = contracts::ComponentPatch::make(version, {}, {type}, {});
        require(!read(disabled) && !write({{1, 1}}, disabled), "explicit removal stays disabled");
        require(!write({{}, {1, 1}}) && !write({{1, 1}, {}}) && !write({{1, 100}}), "no holes or oversized children");
        const auto hole = contracts::ComponentPatch::make(version, {{type, {std::byte{1}, std::byte{0}}}}, {}, {});
        require(!read(hole), "a malformed wire value is never an empty bundle");
    }
}
} // namespace
} // namespace circuit::test
