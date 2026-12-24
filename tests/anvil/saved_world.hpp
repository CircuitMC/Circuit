// SPDX-License-Identifier: AGPL-3.0-only
// Worlds saved by the official servers (tests/fixtures/anvil/README.md).
#pragma once
#include "column_fixture.hpp"
#include <iterator>
#include <string>

namespace circuit::test::saved_world {
namespace fs = std::filesystem;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

inline fs::path directory(std::string_view name) {
    return fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/anvil" / name;
}

inline protocol::Bytes bytes(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    require(in.good(), "open " + file.string());
    const std::string raw{std::istreambuf_iterator<char>(in), {}};
    protocol::Bytes out(raw.size());
    std::ranges::transform(raw, out.begin(), [](char c) { return static_cast<std::byte>(c); });
    return out;
}

inline void put(const fs::path& file, std::span<const std::byte> data) {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    require(out.good(), "write " + file.string());
}

// A gzip data file.
inline Tag load(const fs::path& file) {
    const auto packed = bytes(file);
    z_stream z{};
    require(inflateInit2(&z, 15 + 32) == Z_OK, "start inflating");
    protocol::Bytes raw(std::size_t{4} << 20);
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(packed.data()));
    z.avail_in = static_cast<uInt>(packed.size());
    z.next_out = reinterpret_cast<Bytef*>(raw.data());
    z.avail_out = static_cast<uInt>(raw.size());
    const auto rc = inflate(&z, Z_FINISH);
    raw.resize(raw.size() - z.avail_out);
    inflateEnd(&z);
    require(rc == Z_STREAM_END, "inflate " + file.string());
    protocol::Reader reader(raw);
    std::string name;
    auto root = protocol::nbt::read_named(reader, name, {.reject_duplicate_keys = true});
    require(root.has_value(), "read " + file.string());
    return std::move(*root);
}

inline void save(const fs::path& file, const Tag& root) {
    protocol::Writer w;
    protocol::nbt::write_named(w, "", root);
    z_stream z{};
    require(deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK, "start deflating");
    protocol::Bytes out(deflateBound(&z, static_cast<uLong>(w.bytes().size())) + 32);
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(w.bytes().data()));
    z.avail_in = static_cast<uInt>(w.bytes().size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    require(deflate(&z, Z_FINISH) == Z_STREAM_END, "deflate " + file.string());
    out.resize(out.size() - z.avail_out);
    deflateEnd(&z);
    put(file, out);
}
} // namespace circuit::test::saved_world
