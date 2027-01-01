// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../support/check.hpp"
#include <circuit/server/anvil.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <zlib.h>

namespace circuit::test::column_fixture {
namespace fs = std::filesystem;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

struct Directory {
    fs::path root;
    Directory() {
        auto name = (fs::temp_directory_path() / "circuit-column-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "make column test directory");
        root = name;
    }
    ~Directory() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

inline Tag basic(int version) {
    auto tag = Tag::compound();
    tag.set("DataVersion", Tag::int_(version));
    tag.set("xPos", Tag::int_(0));
    tag.set("zPos", Tag::int_(0));
    tag.set("Status", Tag::string("minecraft:full"));
    return tag;
}

// An uncompressed record at [0,0] immediately after the two header sectors.
inline void write(const fs::path& world, const Tag& column) {
    protocol::Writer data;
    protocol::nbt::write_named(data, "", column);
    const auto length = data.bytes().size();
    const auto sectors = (length + 5 + 4095) / 4096;
    require(sectors < 256, "a record of the region itself");
    auto region = protocol::Writer{}.i32(static_cast<std::int32_t>(0x200 + sectors)).take();
    region.resize(8192);
    const auto bytes = protocol::Writer{}.i32(static_cast<std::int32_t>(length + 1)).u8(3).raw(data.bytes()).take();
    region.insert(region.end(), bytes.begin(), bytes.end());
    region.resize(8192 + 4096 * sectors);
    std::ofstream file(world / "region/r.0.0.mca", std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(region.data()), static_cast<std::streamsize>(region.size()));
    require(file.good(), "write column record");
}

// Inspect the real export independently of the world importer.
inline Tag read(const fs::path& world, std::string_view folder = "region", unsigned slot = 0) {
    std::ifstream file(world / folder / "r.0.0.mca", std::ios::binary);
    file.seekg(4 * slot);
    const auto number = [&](int bytes) {
        std::uint32_t value{};
        while (bytes--) {
            const auto next = file.get();
            require(next >= 0, "complete sector header");
            value = (value << 8) | static_cast<unsigned>(next);
        }
        return value;
    };
    const auto offset = number(3);
    require(offset >= 2 && number(1), "region slot allocated");
    file.seekg(static_cast<std::streamoff>(offset) * 4096);
    const auto length = number(4);
    require(length > 1 && length < 65536 && number(1) == 2, "small zlib column");
    std::vector<Bytef> input(length - 1);
    file.read(reinterpret_cast<char*>(input.data()), length - 1);
    require(file.good(), "entire column");
    protocol::Bytes data(1024 * 1024);
    uLongf size = data.size();
    require(::uncompress(reinterpret_cast<Bytef*>(data.data()), &size, input.data(), input.size()) == Z_OK, "decompress column");
    data.resize(size);
    protocol::Reader reader(data);
    std::string name;
    const auto root = protocol::nbt::read_named(reader, name, {.reject_duplicate_keys = true});
    require(root && name.empty() && !reader.remaining(), "single unnamed root");
    return *root;
}
// Whether some loss stands at the place and says the text.
inline bool names(const server::anvil::ImportReport& report, std::string_view place, std::string_view text) {
    return std::ranges::any_of(report.losses, [&](const auto& loss) {
        return loss.place.contains(place) && server::anvil::loss_text(loss).contains(text);
    });
}
// A refused actor in front of a good one is one named loss: it is left out, or
// kept without the field in the way. The good one is as it was.
inline bool names_only(const server::anvil::ImportResult& read, std::string_view id, const std::vector<gameplay::Entity>& good) {
    const auto& found = read.state.overworld().entities;
    const auto& losses = read.report.losses;
    if (losses.size() != 1 || losses[0].count != 1 || !losses[0].kind.contains(id) || losses[0].place.empty()) return false;
    if (found.size() == 1) return losses[0].kind.starts_with("entity ") && read.state.next_entity_id == 2 && found == good;
    return losses[0].kind.contains(" field ") && found.size() == 2 && found.back().uuid == good.front().uuid &&
           found.back().position == good.front().position && found.front().kind == good.front().kind;
}

} // namespace circuit::test::column_fixture
