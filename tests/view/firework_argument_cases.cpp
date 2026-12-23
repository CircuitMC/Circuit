// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include "../../src/server/server_data.hpp"

namespace circuit::test {
namespace {
CIRCUIT_TEST("fireworks commands and filters agree with the active rocket prototype and loaded charges") {
    using contracts::ComponentPatch;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto loaded = server::load_server_data(bundle, {jar, {}}).value();
        const auto& game = *loaded.game;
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
        const auto normal = parse("firework_rocket");
        const auto removed = parse("firework_rocket[!fireworks]");
        const auto empty = parse("firework_rocket[fireworks={}]");
        require(normal == parse("firework_rocket[fireworks={flight_duration:257}]") &&
                game.fireworks_of(normal.components)->flight == 1 && game.fireworks_of(removed.components)->flight == 0 &&
                game.fireworks_of(empty.components)->flight == 0, "prototype, removal and empty override");
        const auto present = test("*[fireworks]");
        require(present.matches(normal) && present.matches(empty) && !present.matches(removed) &&
                test("*[fireworks={}]").matches(empty) && !test("*[fireworks={}]").matches(normal) &&
                test("*[!fireworks]").matches(removed), "presence and exact filters");
        const auto extended = parse("firework_rocket[fireworks={flight_duration:255}]");
        require(extended == parse("firework_rocket[fireworks={flight_duration:-1b}]") &&
                game.fireworks_of(extended.components)->flight == 255, "low byte is unsigned on the wire");
        const auto loaded_bow = parse("crossbow[charged_projectiles=[{id:firework_rocket,count:2,components:{"
            "intangible_projectile:{},fireworks:{flight_duration:3,explosions:[{shape:burst,colors:[I;1,335577],"
            "fade_colors:[8,9],has_trail:true,has_twinkle:true},{shape:creeper}]}}}]]");
        const auto shots = game.charged_projectiles_of(loaded_bow.components).value();
        require(shots.size() == 1 && shots[0].count == 2 && game.intangible_projectile_of(shots[0].components),
                "full projectile and marker survive loading");
        const auto details = game.fireworks_of(shots[0].components).value();
        require(details.flight == 3 && details.explosions == 2 &&
                game.with_charged_projectiles({}, shots) == loaded_bow.components, "fuse and burst count");
        const auto star = parse("firework_star[firework_explosion={shape:star,colors:[1f,3.7f],has_twinkle:2b,extra:1}]");
        require(star == parse("firework_star[firework_explosion={shape:star,colors:[I;1,3],has_twinkle:true}]"),
                "command number conversion and ignored extra fields");
        for (auto bad : {"firework_rocket[fireworks={explosions:[{}]}]", "firework_rocket[fireworks={flight_duration:'0'}]",
                         "firework_star[firework_explosion={shape:ball}]", "firework_star[firework_explosion={shape:star,colors:1}]"})
            require(!server::item_argument(bad, tables, codec, ctx), bad);
        std::string capped = "firework_rocket[fireworks={explosions:[{shape:burst}";
        for (int i = 1; i < 256; ++i) capped += ",{shape:burst}";
        const auto full = parse(capped + "]}]");
        const auto max = game.fireworks_of(full.components).value();
        require(max.flight == 0 && max.explosions == 256 &&
                !server::item_argument(capped + ",{shape:burst}]}]", tables, codec, ctx),
                "256 bursts without narrowing and no 257th entry");
        const auto type = codec.type_id("fireworks").value();
        const auto truncated = ComponentPatch::make(bundle.protocol, {{type, {std::byte{1}, std::byte{1}}}}, {}, {});
        const auto foreign = ComponentPatch::make(bundle.protocol == 769 ? 772 : 769, {}, {type}, {});
        require(!game.fireworks_of(truncated) && !game.fireworks_of(foreign), "invalid data cannot become a default rocket");
    }
}
} // namespace
} // namespace circuit::test
