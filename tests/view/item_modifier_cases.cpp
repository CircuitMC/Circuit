// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_metadata.hpp"
#include "../../src/server/nested_argument.hpp"
#include "../../src/server/potion_components.hpp"
#include "../../src/server/reward_attributes.hpp"
#include "../../src/server/reward_tables.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/stew_components.hpp"
#include "command_exchange.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/items.hpp>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

namespace {
using namespace circuit;
using contracts::ComponentPatch;
using contracts::ItemStack;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using test::require;
namespace items = gameplay::items;

std::vector<std::string> columns(const std::string& line) {
    std::vector<std::string> out;
    std::istringstream in(line);
    for (std::string part; std::getline(in, part, '\t');) out.push_back(part);
    return out;
}

// A pack of one directory, removed at the end.
struct TinyPack {
    std::filesystem::path root;
    explicit TinyPack(const std::map<std::string, std::string>& files) {
        auto path = (std::filesystem::temp_directory_path() / "circuit-modifiers-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "temporary pack");
        root = path;
        std::ofstream(root / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"x"}})";
        for (const auto& [name, text] : files) {
            std::filesystem::create_directories((root / name).parent_path());
            std::ofstream(root / name) << text;
        }
    }
    ~TinyPack() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};

struct Lab {
    const contracts::VersionBundle& bundle;
    const protocol::ContentTables& tables;
    const protocol::ComponentCodec& codec;
    const server::ServerData& data;

    // A stack from its item, count and components as /data shows them.
    ItemStack stack(std::string_view name, int count, std::string_view components) const {
        const bool modern = bundle.protocol == 772;
        const auto id = items::by_name(name.contains(':') ? std::string(name) : "minecraft:" + std::string(name));
        require(id.has_value(), name);
        ItemStack out{*id, static_cast<std::uint8_t>(count)};
        const auto tag = server::storage_literal(components, modern);
        require(tag && tag->type() == TagType::compound, components);
        std::vector<ComponentPatch::Added> added;
        std::vector<std::uint16_t> removed;
        std::optional<std::int32_t> damage;
        server::nested_argument::Components nested{tables, codec, data.components};
        for (std::size_t i = 0; i < tag->keys().size(); ++i) {
            std::string_view key = tag->keys()[i];
            const auto& value = tag->items()[i];
            const bool gone = key.starts_with('!');
            key.remove_prefix(gone ? 11 : 10);
            const auto type = codec.type_id(key);
            require(type.has_value(), key);
            if (gone) {
                removed.push_back(*type);
                continue;
            }
            if (key == "damage") {
                damage = static_cast<std::int32_t>(value.integer());
                continue;
            }
            std::optional<protocol::Bytes> bytes;
            if (const auto form = server::anvil::nested::layout(key)) bytes = nested.encode(*form, value);
            else if (key == "potion_contents") bytes = server::potion_from_tag(value, server::potion_form(*id, true));
            else if (key == "suspicious_stew_effects") bytes = server::stew_from_tag(value, server::StewForm::saved);
            else if (server::item_metadata::firework(key)) bytes = server::item_metadata::encode(codec, *type, value, data.components);
            else {
                auto loaded = codec.from_save(*type, value, data.components);
                require(loaded.has_value(), loaded ? "" : loaded.error());
                bytes = std::move(*loaded);
            }
            require(bytes.has_value(), std::format("{}: {}", key, components));
            added.push_back({*type, std::move(*bytes)});
        }
        protocol::Writer w;
        w.varint(static_cast<std::int32_t>(added.size())).varint(static_cast<std::int32_t>(removed.size()));
        for (const auto& part : added) w.varint(part.type).raw(part.value);
        for (const auto type : removed) w.varint(type);
        protocol::Reader in(w.bytes());
        auto patch = codec.read(in, data.components);
        require(patch.has_value(), patch ? "" : patch.error());
        out.components = std::move(patch->rest);
        require(items::assign_damage(out, codec.protocol(), damage), "damage");
        return out;
    }
    std::string show(const ItemStack& s) const {
        std::string out = std::format("{} x{} damage {}", s.empty() ? "nothing" : items::info(s.item)->name, s.count, s.damage);
        for (const auto& part : s.components.added()) {
            out += std::format(" {}=", codec.type_name(part.type));
            for (const auto b : part.value) out += std::format("{:02x}", static_cast<unsigned>(b));
        }
        for (const auto type : s.components.removed()) out += std::format(" !{}", codec.type_name(type));
        return out;
    }
};

contracts::StorageValue stored(std::string_view text, bool modern) {
    const auto tag = server::storage_literal(text, modern);
    require(tag.has_value(), text);
    protocol::Writer w;
    protocol::nbt::write_network(w, *tag);
    auto value = contracts::StorageValue::read(w.bytes());
    require(value.has_value(), text);
    return *value;
}

template<class F>
void each_version(F body) {
    for (const auto& [release, variable] : {std::pair{"1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4"},
                                            std::pair{"1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8"}}) {
        const char* jar = test::official_jar(variable);
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(std::string("java-") + release, contracts::portal_rules);
        body(release, bundle, jar);
    }
}

CIRCUIT_TEST("item modify uses the loot programs for hotbar, chest and equipment writes") {
    each_version([](std::string release, const contracts::VersionBundle& bundle, const char* jar) {
        const TinyPack pack({
            {"data/t/item_modifier/add.json", R"({"function":"minecraft:set_count","count":4,"add":true})"},
            {"data/t/item_modifier/score.json", R"({"function":"minecraft:set_count","count":{"type":"minecraft:score","target":"this","score":"o"}})"},
            {"data/t/item_modifier/stored.json", R"({"function":"minecraft:set_count","count":{"type":"minecraft:storage","storage":"t:s","path":"v"}})"},
            {"data/t/function/change.mcfunction", "item modify entity @s hotbar.0 t:add\nitem modify entity @s hotbar.0 t:add\n"}});
        auto data = server::load_server_data(bundle, {jar, {pack.root}});
        require(data.has_value(), data ? "" : data.error());
        test::exchange::Server host(("java-" + release).c_str(), std::make_shared<const server::ServerData>(std::move(*data)));
        const auto hotbar = [&] {
            return host.engine->player({0x8e28915920343a16ULL, 0x96b99fa637848b3bULL})->slots.at(contracts::hotbar_first);
        };
        const auto run = [&](std::string_view line, int count) {
            const auto replies = host.command(line);
            require(hotbar().count == count, std::format("{} {}: {} ({})", release, line, hotbar().count,
                                                         replies.empty() ? "no reply" : replies.front()));
        };
        run("item replace entity @s hotbar.0 with stick", 1);
        run("item modify entity @s hotbar.0 t:add", 5);
        run("function t:change", 13);
        run("scoreboard objectives add o dummy", 13);
        run("scoreboard players set alice o 5", 13);
        run("item modify entity @s hotbar.0 t:score", 5);
        run("data modify storage t:s v set value 6", 5);
        run("item modify entity @s hotbar.0 t:stored", 6);
        run("item modify entity @s hotbar.0 t:missing", 6);
        run(R"(item modify entity @s hotbar.0 {"function":"minecraft:set_count","count":150})", 64);
        run(R"(item modify entity @s hotbar.0 {"function":"minecraft:set_count","count":0})", 0);
        (void)host.command("setblock 9 -60 9 chest");
        (void)host.command("item replace block 9 -60 9 container.0 with stick");
        (void)host.command("item modify block 9 -60 9 container.0 t:add");
        run("item replace entity @s hotbar.0 from block 9 -60 9 container.0", 5);
        (void)host.command(R"(summon zombie 3 -60 3 {NoAI:1b,Tags:["z"],PersistenceRequired:1b})");
        (void)host.command("item replace entity @e[tag=z] weapon with dirt");
        const auto replies = host.command(R"(item modify entity @e[tag=z] weapon {function:"set_count",count:7})");
        require(replies.size() == 1 && replies.front().contains("commands.item.entity.set.success.single") &&
                replies.front().contains("minecraft:dirt") && replies.front().contains("count:7"),
                replies.empty() ? "no equipment reply" : replies.front());
    });
}

CIRCUIT_TEST("item modifiers change a stack as on both official servers") {
    each_version([](std::string release, const contracts::VersionBundle& bundle, const char* jar) {
        const TinyPack pack({{"data/t/item_modifier/m.json",
            R"([{"function":"minecraft:set_count","count":3},{"function":"minecraft:set_name","name":"ref"}])"}});
        const auto data = server::load_server_data(bundle, {jar, {pack.root}});
        require(data.has_value(), data ? "" : data.error());
        const bool modern = bundle.protocol == 772;
        const Lab lab{bundle, *protocol::ContentTables::for_protocol(bundle.protocol),
                      *protocol::ComponentCodec::for_protocol(bundle.schema.component_schema), *data};
        gameplay::RewardContext context;
        context.subject.type = "minecraft:player";
        context.subject.holder = "alice";
        context.subject.player = {0x40f5db53a47a33ee, 0xb1f6db0e20deded4};
        context.queries.score = [](std::string_view holder, std::string_view objective) -> std::optional<std::int32_t> {
            if (objective != "o") return {};
            return holder == "alice" ? std::optional(5) : holder == "fake" ? std::optional(9) : std::nullopt;
        };
        context.queries.storage = [&](std::string_view id) -> contracts::StorageValue {
            if (id != "t:s") return {};
            return stored(R"({v:6,o:{a:2,b:3},list:[1,2,3],objs:[{a:1},{b:2}],str:"q"})", modern);
        };
        context.queries.data = [&](gameplay::RewardSource source) -> std::optional<contracts::StorageValue> {
            if (source != gameplay::RewardSource::subject) return {};
            return stored("{Health:20.0f,Air:300s,SelectedItemSlot:0}", modern);
        };
        std::ifstream in(std::format("{}/tests/fixtures/loot/modifiers-{}.tsv", CIRCUIT_SOURCE_DIR, release));
        std::size_t cases{};
        std::string failures;
        for (std::string line; std::getline(in, line);) {
            if (line.starts_with('#')) continue;
            const auto row = columns(line);
            require(row.size() == 5, line);
            ++cases;
            const auto fail = [&](const std::string& what) { failures += std::format("\n{} {}: {}", release, row[0], what); };
            try {
                const auto json = auth::Json::parse(row[3]);
                require(json.has_value(), "JSON");
                const auto program = server::compile_item_modifier(*json, *data->game, *data->packs, lab.tables, lab.codec, data->components);
                if (row[4] == "invalid") {
                    if (program) fail("accepted");
                    continue;
                }
                if (!program) {
                    fail("not compiled");
                    continue;
                }
                const auto base = lab.stack(row[1], 1, row[2]);
                gameplay::RewardRandom random{gameplay::LevelRandom(9)};
                const auto got = program->apply(*data->game, random, context, base);
                if (row[4] == "fails") {
                    if (got) fail("succeeded");
                    continue;
                }
                if (!got) {
                    fail("no result");
                    continue;
                }
                ItemStack want;
                if (row[4] != "empty") {
                    std::istringstream text(row[4]);
                    std::string name, components;
                    int count{};
                    text >> name >> count >> std::ws;
                    std::getline(text, components);
                    want = lab.stack(name, count, components);
                }
                // The horn is drawn from a tag: the recording shows one of the
                // possible draws, not which one a given seed takes.
                bool drawn = *got == want;
                for (std::uint64_t seed = 0; !drawn && row[0] == "set_instrument" && seed < 64; ++seed) {
                    gameplay::RewardRandom other{gameplay::LevelRandom(seed * 0x9e3779b97f4a7c15ULL)};
                    const auto again = program->apply(*data->game, other, context, base);
                    drawn = again && *again == want;
                }
                if (!drawn) fail(std::format("{}, not {}", lab.show(*got), lab.show(want)));
            } catch (const std::exception& e) {
                fail(e.what());
            }
        }
        require(cases == 173, "all recorded cases");
        require(failures.empty(), failures);
    });
}

CIRCUIT_TEST("default attribute modifiers match the official item reports") {
    for (const auto& [release, version] : {std::pair{"1.21.4", 769}, std::pair{"1.21.8", 772}}) {
        std::ifstream in(std::format("{}/tests/fixtures/items/attributes-{}.tsv", CIRCUIT_SOURCE_DIR, release));
        std::map<std::string, std::vector<std::string>> want;
        for (std::string line; std::getline(in, line);)
            if (!line.starts_with('#')) want[line.substr(0, line.find('\t'))].push_back(line.substr(line.find('\t') + 1));
        require(want.size() == (version == 769 ? 62 : 70), "report");
        for (const auto& info : items::registry()) {
            std::vector<std::string> got;
            const auto item = *items::by_name(info.name);
            const auto list = server::rewards::default_attributes(item, version);
            for (const auto& m : list.items()) {
                const auto* display = m.find("display");
                got.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}", m.find("type")->text(), m.find("id")->text(),
                                          m.find("amount")->real(), m.find("operation")->text(), m.find("slot")->text(),
                                          display ? display->find("type")->text() : ""));
            }
            const auto it = want.find(std::string(info.name));
            auto expected = it == want.end() ? std::vector<std::string>{} : it->second;
            for (auto& row : expected)
                if (const auto at = row.find(".0\t"); at != row.npos) row.erase(at, 2);
            if (!protocol::ContentTables::for_protocol(version)->item_id(info.name)) continue;
            require(got == expected, std::format("{} {}: {}", release, info.name, got.empty() ? "none" : got.front()));
        }
    }
}
} // namespace
