// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/item_resistance.hpp>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace circuit::test {
namespace {
CIRCUIT_TEST("damage_resistant uses the active pack's damage type tags and preserves explicit prototype overrides") {
    struct Pack {
        std::filesystem::path root;
        Pack() {
            auto path = (std::filesystem::temp_directory_path() / "circuit-resistance-XXXXXX").string();
            require(::mkdtemp(path.data()) != nullptr, "temporary damage tags");
            root = path;
            std::filesystem::create_directories(root / "data/audit/tags/damage_type");
            std::ofstream(root / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})";
            std::ofstream(root / "data/audit/tags/damage_type/empty.json") << R"({"values":[]})";
        }
        ~Pack() {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
        void set(std::string_view source) const {
            std::ofstream(root / "data/audit/tags/damage_type/hot.json")
                << R"({"values":[")" << source << R"(","#minecraft:is_explosion"]})";
        }
    } pack;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const bool modern = bundle.protocol == 772;
        const auto jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        pack.set("minecraft:lava");
        const auto loaded = server::load_server_data(bundle, {jar, {pack.root}}).value();
        const auto& resists = loaded.game->item_resists;
        const auto ctx = server::component_context(bundle, loaded.registries);
        const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const auto parse = [&](std::string_view text) {
            const auto result = server::item_argument(text, tables, codec, ctx);
            require(result && result->consumed == text.size(), text);
            return result->stack;
        };
        const auto test = [&](std::string_view text) {
            std::size_t consumed{};
            const auto filter = server::parse_item_filter(text, tables, &ctx, consumed);
            require(filter && filter->filter && consumed == text.size(), text);
            return filter->bind(nullptr, &ctx).value();
        };
        const auto native = parse("netherite_helmet");
        const auto removed = parse("netherite_helmet[!damage_resistant]");
        const auto fire = parse("netherite_helmet[damage_resistant={types:'#is_fire',extra:1}]");
        const auto override = parse("netherite_helmet[damage_resistant={types:'#is_projectile'}]");
        const auto star = parse("nether_star");
        require(native == fire && resists(native, "minecraft:lava") && !resists(removed, "minecraft:lava") &&
                !resists(override, "minecraft:lava") && resists(override, "minecraft:arrow") &&
                !resists(override, "minecraft:fireworks"), "replacement swaps the prototype tag");
        require(resists(star, "minecraft:fireworks") && resists(star, "minecraft:explosion") &&
                !resists(star, "minecraft:in_fire") && !resists(parse("nether_star[!damage_resistant]"), "minecraft:fireworks"),
                "fireworks count as explosions");
        require(resists(parse("ancient_debris"), "minecraft:on_fire") &&
                !resists(parse("netherite_upgrade_smithing_template"), "minecraft:on_fire"), "fireproof prototypes");
        require(test("*[damage_resistant]").matches(native) && test("*[!damage_resistant]").matches(removed) &&
                test("*[damage_resistant={types:'#minecraft:is_fire'}]").matches(native) &&
                !test("*[damage_resistant={types:'#is_fire'}]").matches(override), "presence and exact filters");
        for (auto bad : {"stone[damage_resistant={}]", "stone[damage_resistant={types:lava}]",
                         "stone[damage_resistant={types:['#is_fire']}]", "stone[damage_resistant={types:'#Bad'}]"})
            require(!server::item_argument(bad, tables, codec, ctx), bad);
        const auto hot = parse("stone[damage_resistant={types:'#audit:hot'}]");
        const auto type = codec.type_id("damage_resistant").value();
        const auto& patch = hot.components;
        require(type == (modern ? 24 : 25) && patch.added().size() == 1 && patch.added().front().type == type &&
                patch.added().front().value == protocol::Writer{}.string("audit:hot").take(), "wire tag omits the hash");
        require(resists(hot, "minecraft:lava") && resists(hot, "minecraft:fireworks") && !resists(hot, "minecraft:cactus") &&
                !resists(parse("netherite_helmet[damage_resistant={types:'#audit:empty'}]"), "minecraft:lava") &&
                !resists(parse("netherite_helmet[damage_resistant={types:'#audit:missing'}]"), "minecraft:lava"),
                "nested, empty and unresolved tags");
        auto invalid = native;
        invalid.components = contracts::ComponentPatch::make(modern ? 769 : 772, {{type, patch.added().front().value}}, {}, {});
        require(!resists(invalid, "minecraft:lava"), "foreign patch cannot restore native immunity");
        auto trailing = patch.added().front().value;
        trailing.push_back(std::byte{});
        invalid.components = contracts::ComponentPatch::make(bundle.protocol, {{type, trailing}}, {}, {});
        require(!resists(invalid, "minecraft:lava"), "trailing bytes cannot restore native immunity");
        pack.set("minecraft:cactus");
        const auto fresh = server::load_server_data(bundle, {jar, {pack.root}}).value();
        require(fresh.game->item_resists(hot, "minecraft:cactus") && !fresh.game->item_resists(hot, "minecraft:lava") &&
                resists(hot, "minecraft:lava") && !resists(hot, "minecraft:cactus"), "reload retains the old snapshot");
    }
}
} // namespace
} // namespace circuit::test
