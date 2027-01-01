// SPDX-License-Identifier: AGPL-3.0-only
#include "nested_fixture.hpp"
#include "../../src/server/anvil_knowledge.hpp"
#include "../../src/server/recipe_book.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <format>

namespace {
using namespace circuit::test;
namespace server = circuit::server;
namespace players = server::anvil::players;
using circuit::protocol::nbt::Tag;
using circuit::protocol::nbt::TagType;

server::RecipeBook definitions() {
    server::RecipeBook book;
    auto& step = book.advancements.emplace_back();
    step.id = "pack:travel";
    step.criteria.emplace_back().name = "a";
    step.criteria.emplace_back().name = "b";
    step.requirements = {{0}, {1}};
    book.advancement_ids.emplace(step.id, 0);
    return book;
}
Tag recipes() {
    auto book = Tag::compound();
    auto list = Tag::list(TagType::string);
    list.push(Tag::string("minecraft:oak_planks"));
    book.set("toBeDisplayed", list);
    list.push(Tag::string("removed:future"));
    book.set("recipes", list);
    book.set("isGuiOpen", Tag::boolean(true));
    book.set("isBlastingFurnaceFilteringCraftable", Tag::boolean(true));
    return book;
}

CIRCUIT_TEST("Anvil player progress ties highlights to stable names and derives completion across time zones") {
    const auto book = definitions();
    GameData game;
    game.crafting.emplace_back().id = "pack:other";
    game.crafting.emplace_back().id = "minecraft:oak_planks";
    server::anvil::PlayerFiles available{&book, &game};
    const auto recipe = recipes();
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto header = "{\"DataVersion\":" + std::to_string(bundle.data_version) + ",";
        const auto progress = header + R"("pack:travel":{"criteria":{"a":"1970-01-01 02:00:00 +0200"},"done":false}})";
        PlayerInventory p;
        require(players::read_progress(p, &recipe, progress, bundle, available).has_value(), "known partial advancement");
        const auto& saved = p.knowledge.data();
        require(p.known_crafting == std::vector<std::uint32_t>{1} && saved.recipes.at("minecraft:oak_planks") &&
                !saved.recipes.at("removed:future") && saved.settings == std::array<bool, 8>{true,false,false,false,false,true,false,false} &&
                saved.advancements.at("pack:travel").at("a") == 0, "display, settings and offset");
        auto data = saved;
        data.advancements["pack:travel"]["b"] = -1;
        p.knowledge = Knowledge::make(data).value();
        auto output = players::write_progress(p, bundle, available).value();
        require(output.recipes.find("recipes")->items().size() == 2 &&
                output.recipes.find("toBeDisplayed")->items().size() == 1 &&
                (output.recipes.find("isFilteringCraftable") == nullptr) == (bundle.protocol == 772) &&
                output.advancements.contains("1969-12-31 23:59:59 +0000") && output.advancements.contains("\"done\":true"),
                "two sibling lists, sparse modern flags and mathematical floor to UTC seconds");
        PlayerInventory back;
        data.advancements["pack:travel"]["b"] = -1000;
        require(players::read_progress(back, &output.recipes, output.advancements, bundle, available).has_value() &&
                back.knowledge.data() == data && back.known_crafting == p.known_crafting, "progress round trip");
        require(!players::write_progress(p, bundle, {.game = &game}), "completion needs the source definitions");
        p.known_crafting = {999};
        require(!players::write_progress(p, bundle, available), "stale index cannot silently retarget a recipe");
    }
}

CIRCUIT_TEST("a malformed criterion leaves the other acquisition dates and recipe highlights intact") {
    const auto book = definitions();
    const server::anvil::PlayerFiles available{&book};
    const auto recipe = recipes();
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto progress = "{\"DataVersion\":" + std::to_string(bundle.data_version) +
            R"(,"pack:travel":{"criteria":{"b":"now","a":"1970-01-01 00:00:03 +0000"},"done":true}})";
        PlayerInventory p;
        require(!players::read_progress(p, &recipe, progress, bundle, available), "strict import rejects the date");
        std::vector<std::string> losses;
        const auto report = [&](const auto& name, const auto& why) { losses.push_back(name + ": " + why); };
        const auto kept = players::read_progress(p, &recipe, progress, bundle, available, report);
        require(kept.has_value(), kept ? "" : kept.error());
        require(losses.size() == 2 && losses[0].contains("pack:travel: malformed criterion b") &&
                losses[1].contains("criteria missing"), "report the date and changed completion");
        const auto& data = p.knowledge.data();
        require(data.advancements.at("pack:travel") == KnowledgeData::Criteria{{"a", 3000}} &&
                data.recipes.at("minecraft:oak_planks"), "the other date and highlighted recipe");
        const auto out = players::write_progress(p, bundle, available).value();
        PlayerInventory back;
        require(out.advancements.contains("\"done\":false") &&
                players::read_progress(back, &out.recipes, out.advancements, bundle, available) &&
                back.knowledge == p.knowledge, "the partial advancement loads strictly");
    }
}

CIRCUIT_TEST("a bad criterion name or UTC year leaves the rest of the advancement readable") {
    const auto book = definitions();
    const server::anvil::PlayerFiles available{&book};
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        for (const auto* bad : {R"("b":"0001-01-01 00:00:00 +0100")", R"("b":"9999-12-31 23:59:59 -0100")",
                                R"("":"1970-01-01 00:00:00 +0000")", R"("b\u0000":"1970-01-01 00:00:00 +0000")"}) {
            const auto progress = "{\"DataVersion\":" + std::to_string(bundle.data_version) +
                R"(,"pack:travel":{"criteria":{"a":"1970-01-01 00:00:00 +0000",)" + bad + R"(},"done":false}})";
            PlayerInventory p;
            require(!players::read_progress(p, nullptr, progress, bundle, available), "strict import fails");
            std::vector<std::string> losses;
            const auto report = [&](const auto&, const auto& why) { losses.push_back(why); };
            require(players::read_progress(p, nullptr, progress, bundle, available, report) &&
                    p.knowledge.data().advancements.at("pack:travel") == KnowledgeData::Criteria{{"a", 0}} &&
                    losses.size() == 1 && losses.front().contains("malformed criterion"), bad);
        }
    }
}

CIRCUIT_TEST("Anvil player progress refuses duplicate criteria, false completion and invalid settings atomically") {
    auto book = definitions();
    server::anvil::PlayerFiles available{&book};
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    const auto original = recipes();
    PlayerInventory p;
    p.known_crafting = {3};
    const auto before = p;
    for (const auto bad : {
        R"({"DataVersion":4188})", R"({"DataVersion":4440,"DataVersion":4440})",
        R"({"DataVersion":4440,"pack:travel":{"criteria":{"a":"2025-02-29 00:00:00 +0000"},"done":false}})",
        R"({"DataVersion":4440,"pack:travel":{"criteria":{"a":"2024-02-29 00:00:00 +0000"},"done":true}})",
        R"({"DataVersion":4440,"pack:travel":{"criteria":{"a":"2025-02-28 00:00:00 +0000","a":"2025-02-28 00:00:00 +0000"},"done":false}})",
        R"({"DataVersion":4440,"pack:travel":{"criteria":{"b":"2025-03-01 00:00:00 +2460"},"done":false}})",
        R"({"DataVersion":4440,"pack:travel":{"criteria":{"c":"2025-01-01 00:00:00 +0000"},"done":false}})"}) {
        require(!players::read_progress(p, &original, bad, bundle, available) && p == before, bad);
    }
    auto bad = original;
    bad.set("isGuiOpen", Tag::int_(1));
    require(!players::read_progress(p, &bad, {}, bundle, available) && p == before, "flags are bytes");
    auto marks = Tag::list(TagType::string);
    marks.push(Tag::string("minecraft:unknown"));
    bad = original;
    bad.set("toBeDisplayed", marks);
    require(!players::read_progress(p, &bad, {}, bundle, available) && p == before, "orphan highlight");
    marks.push(Tag::string("minecraft:unknown"));
    bad.set("recipes", marks);
    require(!players::read_progress(p, &bad, {}, bundle, available) && p == before, "duplicate name");
}
} // namespace
