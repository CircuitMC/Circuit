// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/registry_projection.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace {
using namespace circuit;
using test::require;
using protocol::nbt::TagType;
using server::project_registry_entry;

// SHA-256 over each observed registry packet starting with its packet ID,
// for empty known-pack selection. Keep order and compare packet boundaries.
constexpr std::string_view packets_769[]{
    "6e10a64af4f6023a9ed1bec4c530992293ae6192953df3f9b0671be76099dcbe",
    "815b923c5994c378d0acbe618ac99b45927afd7f17e0f4e980e1128cc419de4e",
    "72678a53b63b7943c61c8176f725a59a1b4dd67340be312dcbe1c3d2d0a70305",
    "f63ed80b60ba9498d84a7efa69192649cc05e1e41e6e4945fcb6734c6b5ba819",
    "1cb258223d3c98fdfe2ddc19f433f7c9cfb9a297188e82e7b94e7200c61e14d5",
    "c93f6ea1e21b32e0cac82f9147b5b7cbdc1cd9684988555d6b1402a7e64f503e",
    "51d8ea2fb93e3bb314f9e022e29624143ba947da8577e82b4b97924f00a47ba8",
    "ed27438ac6c565897527363a8f79944582154a5a2ab393b8f86486b7e60d40f2",
    "1a9a097ec9b16e2f70c2eb4c3b901bd331e60c855f35bff650bce1ec757cf338",
    "cfc554f1290dd0f800a46cc1fa2769b5d81cc314af4df99a84b347676d60ff6b",
    "5cc182e3105d9c1c287c53c7904e497beca4e50683c3f5d91cffabac368e02e5",
    "d551db9b08f8a0a28a45a2e0ecceab99a5024e5690223080c254feffafff661b",
};
constexpr std::string_view packets_772[]{
    "aa8af6747c56e53c1de979223e5eee0d6fcd1015237d9d440df323151df01eb2",
    "815b923c5994c378d0acbe618ac99b45927afd7f17e0f4e980e1128cc419de4e",
    "813883a2259740f34ff786052a8df0a1f707b056aa5c3c85a9a0e8d7cd5ab759",
    "97ed2e263fb489baf2196e049bcc5784b6f0b777e6ee19858b67539894bc0049",
    "2de963a9cbe6c58f3feb42f2414c00b9f86e18c906c4d924ca2e4c8aac54078e",
    "60adaa2cc133d3a6dcc1eb6b15960a0a8f958d47e20f3e228ddf676dd57c34fc",
    "981041e2ea6f12828995a8994376a6723ff7972b28437a70612856d5236d5d65",
    "3ce4c3534c15c6f8392f4d53d4a04d75b720db30012b9c3e051c109fa50180b9",
    "d6b753da494ee28a7c0433bedab1a71929e8e63319d8b2ffd629b82802fc9534",
    "a8c258e0a6a1a6b7824ff7edea578f8446b3f8f37765f6ea2ba9cdc3d03288fe",
    "dc4d09bebfab67cc8d595dee1f45baa3a9aa0df902ac7a2e5143f059ee5ef69c",
    "2151a02471306669976e748bfa4e95a8541e85be163df8899b2f394838b2be44",
    "cc1deeb8792af416b470171e3ea58236dc52aa7e665b9bc251cdb241b082af9a",
    "ed27438ac6c565897527363a8f79944582154a5a2ab393b8f86486b7e60d40f2",
    "1a9a097ec9b16e2f70c2eb4c3b901bd331e60c855f35bff650bce1ec757cf338",
    "cfc554f1290dd0f800a46cc1fa2769b5d81cc314af4df99a84b347676d60ff6b",
    "6def3230382ef045e7b75ebe712c5d817d2add10be61cf7c01c98647ae2875da",
    "d551db9b08f8a0a28a45a2e0ecceab99a5024e5690223080c254feffafff661b",
    "a76c1b29762d73f3b1c6b5195905e8939b241de59c815b826407a7890fff958f",
    "40c12920ccbd800bc378f24819ef900518718ead8595024a94be90cc1a613853",
    "0da8ff4b9fcc722bbd36215f04e2383f3616a5021541f9fabf4d64f505f3623a",
};

// A matching fingerprint alone must not let the listener advertise a
// different set of features from the ones read by the simulation.
void check_flags(server::ServerData& data) {
    require(data.game && !data.registry_packets().empty(), "prepared flags agree");
    auto game = std::make_shared<gameplay::GameData>();
    game->fingerprint = data.game->fingerprint;
    game->minecart_improvements = data.game->minecart_improvements;
    game->redstone_experiments = data.game->redstone_experiments;
    game->trade_rebalance = data.game->trade_rebalance;
    auto original = std::exchange(data.game, game);
    for (auto* flag : {&game->minecart_improvements, &game->redstone_experiments, &game->trade_rebalance}) {
        *flag = !*flag;
        bool refused{};
        try { (void)data.registry_packets(); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a missing or additional gameplay feature invalidates the configuration");
        *flag = !*flag;
    }
    data.game = std::move(original);
}

void check_packets(const char* variable, std::string_view release, std::span<const std::string_view> expected) {
    const auto* jar = test::official_jar(variable);
    if (!jar) return;
    const auto& bundle = **contracts::BundleRegistry::find(release);
    auto packets = [&] {
        auto loaded = server::load_server_data(bundle, {jar, {}});
        require(loaded && loaded->packs, loaded ? "missing data pack" : loaded.error());
        check_flags(*loaded);
        const auto& packs = *loaded->packs;
        auto names = loaded->registries;
        auto projected = server::project_registries(bundle.protocol, packs, names);
        require(projected.has_value(), projected ? "" : projected.error());
        require(!server::project_registries(bundle.protocol == 769 ? 772 : 769, packs, names), "other release not accepted");
        require(!server::project_registries(bundle.protocol, {}, names), "no pack rejected");
        auto extra = names;
        extra.push_back(names.back());
        require(!server::project_registries(bundle.protocol, packs, extra), "unexpected trailing registry");
        auto& first = names.front().entries;
        require(first.size() >= 2, "first registry has at least two IDs");
        std::swap(first[0], first[1]);
        require(!server::project_registries(bundle.protocol, packs, names), "reordered IDs rejected");
        std::swap(first[0], first[1]);
        first[0] = first[1];
        require(!server::project_registries(bundle.protocol, packs, names), "duplicate entry rejected");
        first[0] = "test:missing";
        require(!server::project_registries(bundle.protocol, packs, names), "missing entry rejected");
        first.pop_back();
        require(!server::project_registries(bundle.protocol, packs, names), "short registry rejected");
        names.erase(names.begin());
        require(!server::project_registries(bundle.protocol, packs, names), "missing registry rejected");
        return std::move(*projected);
    }();
    require(packets.size() == expected.size(), "all observed packets present");
    for (std::size_t i = 0; i < packets.size(); ++i) {
        const auto& packet = packets[i];
        require(storage::sha256_hex(packet) == expected[i], std::format("{} registry packet {}", release, i));
        for (const auto threshold : {-1, 0, 256, static_cast<int>(packet.size()) + 1}) {
            const auto frame = protocol::encode_frame(packet, threshold);
            protocol::FrameDecoder decoder;
            decoder.set_compression(threshold);
            require(decoder.feed(frame).has_value(), "framed registry fits decoder");
            const auto decoded = decoder.next();
            require(decoded && *decoded && **decoded == packet && decoder.buffered() == 0, "owned registry bytes survive framing");
        }
    }
}

CIRCUIT_TEST("complete registry definitions match the observed empty negotiation on both protocols") {
    check_packets("CIRCUIT_VANILLA_JAR_1_21_4", "java-1.21.4", packets_769);
    check_packets("CIRCUIT_VANILLA_JAR_1_21_8", "java-1.21.8", packets_772);
}

// The probes sorted group and tag keys before hashing, never the member
// IDs. Recreate the compact array of [name, ids] pairs for each group.
std::string observed_tags(const std::vector<server::NumberedTags>& groups) {
    const auto sha = [](const std::string& text) { return storage::sha256_hex(std::as_bytes(std::span(text))); };
    std::string all;
    for (const auto& group : groups) {
        std::string pairs = "[";
        for (const auto& [name, ids] : group.tags) {
            if (pairs.size() > 1) pairs += ',';
            pairs += "[\"" + name + "\",[";
            for (std::size_t i = 0; i < ids.size(); ++i) {
                if (i) pairs += ',';
                pairs += std::to_string(ids[i]);
            }
            pairs += "]]";
        }
        pairs += ']';
        all += group.registry + ":" + sha(pairs) + ";";
    }
    return sha(all);
}

CIRCUIT_TEST("verified experiment projection preserves standard registry packets and ordered tag members") {
    // Both releases, with one experiment at a time. The tags for the two
    // feature-only experiments match vanilla. Only trade adds enchantment tags.
    struct Profile {
        std::string_view name, fingerprint_769, fingerprint_772;
    };
    constexpr Profile profiles[]{
        {"minecart_improvements", "data-00757d90f8d50b76", "data-5ede00a22e58fccf"},
        {"redstone_experiments", "data-9870536bf52ce1d9", "data-018676b59ee8de01"},
        {"trade_rebalance", "data-b9a82ce3e860e3aa", "data-57e245f454bb82db"},
    };
    for (bool modern : {false, true}) {
        const auto* jar = test::official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::find(modern ? "java-1.21.8" : "java-1.21.4");
        const std::span<const std::string_view> expected = modern ? std::span<const std::string_view>(packets_772)
                                                                 : std::span<const std::string_view>(packets_769);
        for (const auto& profile : profiles) {
            auto loaded = server::load_experimental_server_data(bundle, {jar, {}}, std::string(profile.name));
            require(loaded && loaded->packs && loaded->game, loaded ? "compiled experiment data" : loaded.error());
            check_flags(*loaded);
            const auto data = std::move(*loaded);
            const auto fingerprint = modern ? profile.fingerprint_772 : profile.fingerprint_769;
            require(data.experiment() == profile.name && data.experiment_protocol() == bundle.protocol &&
                        data.fingerprint() == fingerprint && data.game->fingerprint == fingerprint,
                    "the selected protocol, experiment and full pack identity survive a move");
            const auto definitions = data.registry_packets();
            require(definitions.size() == expected.size(), "all standard packets are prepared");
            for (std::size_t i = 0; i < definitions.size(); ++i)
                require(storage::sha256_hex(definitions[i]) == expected[i], "experimental packet matches the official empty response");
            const bool trade = profile.name == "trade_rebalance";
            const auto tag_digest = modern
                ? (trade ? "57e8526fe5e98a0d90431441631cfdf6074bda2cb4562409e0cd390ede47c971"
                         : "5f30023b872219d1e9d6309a1164a5e2524529f61ef396bf27883e10010abea7")
                : (trade ? "0e5983f6250360d01c886cf198e4520231fc00fb5aab3554c6d6fb3d9bec88f6"
                         : "6c3ef6ea6f17fb25e946645b8f3207eb7d0db6d622b5b5d25078b2a734bb2538");
            require(observed_tags(data.tags) == tag_digest, "all group names, keys and ID sequences match the official profile");
            require(!server::project_registries(bundle.protocol, *data.packs, data.registries),
                    "the default projector requires vanilla alone");
            require(!server::project_registries(bundle.protocol, *data.packs, data.registries,
                                               trade ? "redstone_experiments" : "trade_rebalance"),
                    "an unrelated selection cannot use this stack");
        }
    }
}

CIRCUIT_TEST("registry projection orders fields by protocol and checks the number or compound choice") {
    const std::string prefix = R"({"height":-2147483648,"ultrawarm":true,"has_ceiling":false,"min_y":111,)"
                               R"("piglin_safe":false,"natural":true,"ambient_light":2.75,"monster_spawn_block_light_limit":37,)"
                               R"("infiniburn":"#test:thing","respawn_anchor_works":true,"has_skylight":false,"bed_works":true,)"
                               R"("effects":"test:art","has_raids":true,"logical_height":89,"coordinate_scale":1234.5,)"
                               R"("monster_spawn_light_level":)";
    const auto convert = [&](int version, std::string_view suffix) {
        return project_registry_entry(version, "minecraft:dimension_type", "test:dim", prefix + std::string(suffix));
    };
    for (int version : {769, 772}) {
        const auto fixed = convert(version, R"(117,"fixed_time":9007199254740991})");
        require(fixed.has_value(), fixed ? "" : fixed.error());
        const auto& keys = fixed->keys();
        require(keys.size() >= 3 && keys.front() == "piglin_safe" && keys.back() == "height" && keys[keys.size() - 2] == (version == 769 ? "has_ceiling" : "ultrawarm"),
                "order follows selected protocol");
        const auto check = [&](std::string_view name, TagType type) {
            const auto* value = fixed->find(name);
            require(value && value->type() == type, name);
        };
        check("natural", TagType::byte_);
        check("ambient_light", TagType::float_);
        check("coordinate_scale", TagType::double_);
        check("fixed_time", TagType::long_);
        check("monster_spawn_light_level", TagType::int_);
        const auto dynamic = convert(version, R"({"type":"test:selector","max_inclusive":77,"min_inclusive":43}})");
        require(dynamic.has_value(), dynamic ? "" : dynamic.error());
        const auto* level = dynamic->find("monster_spawn_light_level");
        require(level && level->keys() == std::vector<std::string>{"min_inclusive", "max_inclusive", "type"}, "compound ordering");
        require(convert(version, R"(33,"cloud_height":17})").has_value() == (version == 772), "version-specific field");
        for (const auto* invalid : {R"(null})", R"(2147483648})", R"(-2147483649})", R"(1.5})", R"("37"})",
                                    R"(11,"fixed_time":9007199254740993})", R"(11,"fixed_time":-9223372036854775809})",
                                    R"({"type":"test:selector","max_inclusive":77}})"}) {
            const auto r = convert(version, invalid);
            require(!r && r.error().contains("test:dim"), "number range, precision or incomplete alternative");
        }
    }
}

CIRCUIT_TEST("registry projection bounds lists, nesting, UTF and identifiers and rejects incomplete structure") {
    const auto project = [](int version, std::string_view json) {
        return project_registry_entry(version, "minecraft:banner_pattern", "test:banner", json);
    };
    const auto good = R"({"asset_id":"test:ink","translation_key":"a\u0000\ud835\udd0d"})";
    require(!project(0, good), "unknown protocol");
    require(!project_registry_entry(772, "minecraft:no_such_registry", "test:banner", good), "unknown registry");
    for (const auto* id : {"", "absent_namespace", ":empty", "test:", "TEST:caps", "a:x:y", "test:bad space"})
        require(!project_registry_entry(772, "minecraft:banner_pattern", id, good), "invalid entry identifier");
    for (int version : {769, 772}) {
        const auto ok = project(version, good);
        require(ok && !ok->keys().empty() && ok->keys().front() == "translation_key", "synthetic banner translated");
        for (const auto* bad : {
                 R"({})", R"({"asset_id":"test:x","translation_key":"X","extra":false})",
                 R"({"asset_id":"test:x","translation_key":"X","\u0061sset_id":"test:y"})",
                 R"({"asset_id":"TEST:x","translation_key":"X"})", R"({"asset_id":"test:x","translation_key":null})",
                 R"({"asset_id":"test:x","translation_key":"\udc00"})", R"({"asset_id":"test:x","translation_key":"X"}x)"})
            require(!project(version, bad), "unexpected, duplicate, malformed or missing field");
        const auto text = [&](const std::string& s) {
            return project(version, R"({"asset_id":"test:x","translation_key":")" + s + R"("})");
        };
        require(text(std::string(65535, 'a')).has_value(), "maximum NBT string");
        require(!text(std::string(65536, 'a')) && !text(std::string(65534, 'a') + "\\u0000"), "modified UTF length");
        require(!text(std::string(1, static_cast<char>(0xFF))), "malformed UTF");
        require(!project(version, std::string(1 << 20, ' ')), "oversize input");
        const auto depth = project(version, std::string(100, '[') + std::string(100, ']'));
        require(!depth && depth.error().contains("deep"), "parser depth");
        std::string many = "[";
        for (int i = 0; i < 20000; ++i) many += "false,";
        const auto budget = project(version, many + "true]");
        require(!budget && budget.error().contains("nodes"), "JSON node budget");
        const auto chat = [&](std::string_view parameters) {
            return project_registry_entry(version, "minecraft:chat_type", "test:chat",
                R"({"chat":{"translation_key":"a","parameters":)" + std::string(parameters) +
                R"(},"narration":{"translation_key":"b","parameters":["lab"]}})");
        };
        const auto empty = chat("[]");
        require(empty.has_value(), empty ? "" : empty.error());
        const auto* decoration = empty->find("chat");
        const auto* params = decoration ? decoration->find("parameters") : nullptr;
        require(params && params->type() == TagType::list && params->element() == TagType::end, "empty list encodes end type");
        require(!chat(R"(["lab",true])") && !chat("[[]]") && !chat("{}"), "wrong or heterogeneous lists");
        const auto test = [&](std::string_view definitions) {
            return project_registry_entry(version, "minecraft:test_environment", "test:choice",
                R"({"type":"test:compound","definitions":)" + std::string(definitions) + "}");
        };
        require(test("[]").has_value() == (version == 772) && !test("[{}]"), "only observed environment shape");
        for (const auto* value : {"1e39", "-1e39", "1e-80", "1e999", "true", "null"}) {
            const auto bad = project_registry_entry(version, "minecraft:damage_type", "test:damage",
                std::string(R"({"message_id":"demo","scaling":"test","exhaustion":)") + value + "}");
            require(!bad && bad.error().contains("test:damage"), "invalid float");
        }
    }
}

CIRCUIT_TEST("registry projection distinguishes nested condition and level forms and rejects competing fields") {
    for (int version : {769, 772}) {
        const auto enchant = [&](std::string_view nested) {
            const std::string prefix = R"({"slots":["demo"],"max_cost":{"base":641,"per_level_above_first":-17},)"
                                       R"("min_cost":{"base":91,"per_level_above_first":19},"supported_items":"#test:input",)"
                                       R"("max_level":55,"description":{"translate":"demo"},"anvil_cost":913,"weight":733,)"
                                       R"("effects":{"minecraft:damage":[{"requirements":{"condition":"test:all","terms":[)"
                                       R"({"condition":"test:event","active":true}]},"effect":)";
            return project_registry_entry(version, "minecraft:enchantment", "test:synth", prefix + std::string(nested) + "}]}}");
        };
        require(enchant(R"({"type":"test:scale","value":1.875})").has_value(), "float level");
        require(enchant(R"({"type":"test:scale","value":{"base":2.375,"type":"test:linear","per_level_above_first":31}})").has_value(),
                "compound level with integer spelling of float");
        for (const auto* shape : {R"({"type":"test:scale","value":false})", R"({"type":"test:scale","amount":32,"value":11})",
                                  R"({"type":"test:scale","unknown":11})", R"({"value":11})", R"({"type":"test:scale","value":{"added":7}})"}) {
            const auto bad = enchant(shape);
            require(!bad && bad.error().contains("minecraft:damage") && bad.error().contains("effect"), "bad nested form includes context");
        }
    }
}

CIRCUIT_TEST("registry projection omits only known server fields and scopes texture layouts by protocol") {
    constexpr auto modern = R"({"assets":{"angry":"lab:angry","wild":"lab:wild","tame":"lab:tame"},"spawn_conditions":[{}]})";
    constexpr auto old = R"({"angry_texture":"lab:a","wild_texture":"lab:w","biomes":"#lab:b","tame_texture":"lab:t"})";
    for (int version : {769, 772}) {
        const auto wolf = [&](std::string_view value) {
            return project_registry_entry(version, "minecraft:wolf_variant", "test:shape", value);
        };
        const auto result = wolf(version == 769 ? old : modern);
        require(result.has_value(), result ? "" : result.error());
        require(!result->find("spawn_conditions") && (result->find("biomes") != nullptr) == (version == 769), "versioned fields");
        require(!wolf(version == 769 ? modern : old), "other version rejected");
        const auto model = [&](std::string_view value) {
            return project_registry_entry(version, "minecraft:cow_variant", "test:shape", value);
        };
        require(!model(R"({"asset_id":"lab:name","other":[]})"), "unknown key is not discarded");
        require(!model(R"({"asset_id":"lab:name","spawn_conditions":[{"a":true,"a":false}]})"), "duplicate nested key in omitted data");
        const auto trim = [&](std::string_view value) {
            return project_registry_entry(version, "minecraft:trim_pattern", "test:shape", value);
        };
        require(trim(R"({"asset_id":"lab:x","description":{"translate":"z"},"decal":true})").has_value() == (version == 772),
                "legacy template required");
        require(trim(R"({"asset_id":"lab:x","description":{"translate":"z"},"decal":true,"template_item":"lab:t"})").has_value() == (version == 769),
                "legacy template not available on newer protocol");
    }
}

} // namespace
