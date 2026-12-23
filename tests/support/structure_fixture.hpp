// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <bit>
#include <circuit/gameplay/structures.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::test::structure_fixture {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using contracts::ChunkPos;
inline constexpr auto overworld = contracts::DimensionId::overworld;

inline protocol::Bytes bytes(const Tag& t) {
    protocol::Writer writer;
    protocol::nbt::write_network(writer, t);
    return writer.take();
}
inline std::int64_t packed(ChunkPos c) {
    return std::bit_cast<std::int64_t>((std::uint64_t{static_cast<std::uint32_t>(c.z)} << 32) |
                                       static_cast<std::uint32_t>(c.x));
}
inline Tag index(ChunkPos pos, bool start, std::vector<ChunkPos> sources = {}) {
    auto result = Tag::compound();
    auto starts = Tag::compound();
    if (start) {
        auto entry = Tag::compound();
        entry.set("id", Tag::string("lab:bridge"));
        entry.set("ChunkX", Tag::int_(pos.x));
        entry.set("ChunkZ", Tag::int_(pos.z));
        entry.set("references", Tag::int_(1));
        auto pieces = Tag::list(TagType::compound);
        for (auto y : {20, 30}) {
            auto piece = Tag::compound();
            piece.set("id", Tag::string("lab:span"));
            piece.set("BB", Tag::int_array({-6, y, -14, 6, y + 2, -2}));
            piece.set("O", Tag::int_(-1));
            piece.set("GD", Tag::int_(0));
            auto extra = Tag::compound();
            extra.set("future", Tag::long_array({-3, 23551}));
            piece.set("extra", std::move(extra));
            pieces.push(std::move(piece));
        }
        entry.set("Children", std::move(pieces));
        starts.set("lab:bridge", std::move(entry));
        auto invalid = Tag::compound();
        invalid.set("id", Tag::string("INVALID"));
        starts.set("lab:empty", std::move(invalid));
    }
    result.set("starts", std::move(starts));
    auto refs = Tag::compound();
    if (!sources.empty()) {
        std::vector<std::int64_t> coords;
        for (auto c : sources) coords.push_back(packed(c));
        refs.set("lab:bridge", Tag::long_array(std::move(coords)));
    }
    result.set("References", std::move(refs));
    return result;
}
inline Tag unfinished(const contracts::VersionBundle& bundle, ChunkPos pos) {
    auto tag = Tag::compound();
    tag.set("DataVersion", Tag::int_(bundle.data_version));
    tag.set("xPos", Tag::int_(pos.x));
    tag.set("zPos", Tag::int_(pos.z));
    tag.set("Status", Tag::string("minecraft:structure_starts"));
    tag.set("structures", index(pos, true));
    tag.set("InhabitedTime", Tag::long_(0));
    tag.set("probe", Tag::int_array({1, 2, 3}));
    return tag;
}
} // namespace circuit::test::structure_fixture
