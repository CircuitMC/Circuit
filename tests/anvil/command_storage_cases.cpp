// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>
#include <filesystem>
#include <fstream>
#include <zlib.h>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace fs = std::filesystem;
namespace protocol = circuit::protocol;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
constexpr circuit::entity::Uuid space{41, 2};

struct Temp {
    fs::path root;
    Temp() {
        auto name = (fs::temp_directory_path() / "circuit-storage-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "make temporary directory");
        root = name;
    }
    ~Temp() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

WorldDump start() {
    WorldDump world;
    world.entity_namespace = space;
    world.next_entity_id = 1;
    world.level(DimensionId::overworld).chunks.push_back({.pos = {0, 0}});
    return world;
}

Tag field(std::string key, Tag value) {
    auto root = Tag::compound();
    root.set(std::move(key), std::move(value));
    return root;
}

StorageValue stored(const Tag& value) {
    protocol::Writer out;
    protocol::nbt::write_network(out, value);
    return StorageValue::read(out.bytes()).value();
}

Tag file_tag(std::int32_t version, Tag contents) {
    auto root = Tag::compound();
    root.set("DataVersion", Tag::int_(version));
    root.set("data", field("contents", std::move(contents)));
    return root;
}

void write(const fs::path& path, const Tag& tag, bool extra = false) {
    protocol::Writer writer;
    protocol::nbt::write_named(writer, "", tag);
    auto bytes = protocol::deflate_bytes(writer.bytes());
    if (extra) bytes.push_back(std::byte{});
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(out.flush().good(), "write command storage");
}

Tag read(const fs::path& path) {
    auto* file = gzopen(path.c_str(), "rb");
    require(file != nullptr, "exported saved data");
    std::array<std::byte, 4096> bytes{};
    const auto count = gzread(file, bytes.data(), bytes.size());
    const bool complete = gzeof(file) && !gzdirect(file);
    require(gzclose(file) == Z_OK && count > 0 && complete, "complete gzip stream");
    protocol::Reader in(std::span<const std::byte>(bytes).first(static_cast<std::size_t>(count)));
    std::string name;
    auto record = protocol::nbt::read_named(in, name, {.reject_duplicate_keys = true}).value();
    require(name.empty() && !in.remaining(), "single unnamed root");
    return record;
}

CIRCUIT_TEST("Anvil converts global command storage per namespace with independent paths and exact embedded types") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto& old = **BundleRegistry::select_for_replay(id, player_rules);
        Temp temp;
        const auto dir = temp.root / "world";
        const auto data = dir / "data";
        auto world = start();
        // The two observed namespaces share the path sample. Scalar, list
        // and nested values were still present on a second server start.
        auto sample = Tag::compound();
        sample.set("msg", Tag::string("hello world"));
        sample.set("world", Tag::string("overworld"));
        sample.set("copied", Tag::string("alpha"));
        sample.set("slice", Tag::string("1b"));
        auto pos = Tag::list(TagType::double_);
        for (auto n : {9.5, -60., 6.5}) pos.push(Tag::double_(n));
        sample.set("pos", std::move(pos));
        sample.set("hp", Tag::string("20.0f"));
        sample.set("box", field("name", Tag::string("alpha")));
        auto list = Tag::list(TagType::int_);
        for (int i = 0; i <= 4; ++i) list.push(Tag::int_(i));
        sample.set("list", std::move(list));
        sample.set("n", Tag::int_(17));
        sample.set("mark", Tag::byte(1));
        const auto other = field("key", Tag::string("other"));
        auto nested = field("名字", Tag::string(std::string("a\0b", 3)));
        nested.set("array", Tag::long_array({7}));
        world.command_storage = StorageSnapshot({{"audit:sample", stored(sample)}, {"audit:sub/key", stored(nested)},
                                                {"minecraft:sample", stored(other)}});
        require(anvil::export_world(world, bundle, dir, {.expected_entity_namespace = space}).has_value(), "export two namespaces");
        auto named = field("sample", sample);
        named.set("sub/key", nested);
        const auto audit = file_tag(bundle.data_version, std::move(named));
        const auto defaults = file_tag(bundle.data_version, field("sample", other));
        const auto same = [](const Tag& a, const Tag& b) { return protocol::nbt::canonical(a) == protocol::nbt::canonical(b); };
        require(same(read(data / "command_storage_audit.dat"), audit) &&
                same(read(data / "command_storage_minecraft.dat"), defaults), "namespace filenames and record shape");
        const auto load = [&] {
            return anvil::import_world(dir, bundle, {.unsupported = anvil::Unsupported::substitute, .entity_namespace = space});
        };
        require(load().value().state.command_storage == world.command_storage, "native round trip preserves entry order and types");
        write(data / "command_storage_minecraft.dat", file_tag(bundle.data_version, Tag::compound()));
        write(data / "command_storage_audit.dat", audit);
        require(load().value().state.command_storage == StorageSnapshot({{"audit:sample", stored(sample)},
                                                                        {"audit:sub/key", stored(nested)}}),
                "an empty namespace after removing its last key does not affect another");
        require(!anvil::export_world(world, old, temp.root / "legacy", {.expected_entity_namespace = space}) &&
                !fs::exists(temp.root / "legacy"), "legacy exports cannot lose storage");
        world.command_storage = StorageSnapshot({{"BAD:a", stored(other)}});
        require(!anvil::export_world(world, bundle, temp.root / "bad", {.expected_entity_namespace = space}) &&
                !fs::exists(temp.root / "bad"), "invalid image refused before output");
    }
}

CIRCUIT_TEST("Anvil rejects foreign or lossy command storage records even with block substitution") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto& old = **BundleRegistry::select_for_replay(id, player_rules);
        Temp temp;
        const auto dir = temp.root / "world";
        const auto file = dir / "data" / "command_storage_audit.dat";
        require(anvil::export_world(start(), bundle, dir, {.expected_entity_namespace = space}).has_value() &&
                !fs::exists(file), "no command storage by default");
        const auto load = [&](const auto& version) {
            return anvil::import_world(dir, version, {.unsupported = anvil::Unsupported::substitute, .entity_namespace = space});
        };
        const auto reject = [&](const Tag& record, bool extra = false) {
            write(file, record, extra);
            const auto result = load(bundle);
            require(result && result->state.command_storage.empty() && result->report.unsupported.at("command storage") == 1 &&
                    result->report.losses.at(0).place == "data/command_storage_audit.dat", "no silent replacement");
            const auto strict = anvil::import_world(dir, bundle, {.entity_namespace = space});
            require(!strict && strict.error().contains("command_storage_audit.dat"), "the default imports nothing");
        };
        const auto version = bundle.data_version;
        const auto value = field("key", Tag::byte(1));
        const auto entries = field("sub/path", value);
        reject(file_tag(version, entries), true);
        reject(file_tag(version + 1, entries));
        reject(file_tag(version, field("bad:path", value)));
        reject(file_tag(version, field("other", Tag::compound())));
        reject(file_tag(version, field("other", Tag::int_(2))));
        reject(file_tag(version, Tag::list(TagType::compound)));
        auto extra = file_tag(version, entries);
        extra.set("unrecognized", value);
        reject(extra);
        auto missing = file_tag(version, entries);
        missing.set("data", value);
        reject(missing);
        require(load(old).value().state.command_storage.empty(), "historical import behavior unchanged");
        write(file, file_tag(version, entries));
        fs::rename(file, dir / "data" / "command_storage_Bad.dat");
        const auto invalid = load(bundle);
        require(invalid && invalid->report.losses.at(0).place == "data/command_storage_Bad.dat", "name an invalid namespace");
    }
}
} // namespace
