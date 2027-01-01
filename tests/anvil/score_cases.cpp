// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>
#include <filesystem>
#include <fstream>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace fs = std::filesystem;
namespace protocol = circuit::protocol;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

struct Temp {
    fs::path root;
    Temp() {
        auto name = (fs::temp_directory_path() / "circuit-score-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "make temporary directory");
        root = name;
    }
    ~Temp() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

// An objective, the display of a holder and a team whose names are components of several parts.
Scoreboard::Image named_board() {
    const BossTitle name{R"({"extra":[{"color":"gold","text":"VIP"},{"text":"] "}],"text":"["})", std::string(BossTitle::whole)};
    auto style = name;
    style.text.clear();
    Scoreboard board;
    require(board.create("A", name.text, "dummy", style) && board.set({"x", "A"}, 1) &&
            board.control({ScoreControl::Action::name, "A", "x", 0, {}, name}), "named board");
    auto image = board.image();
    auto& team = image.teams["red"];
    team.display = team.prefix = team.suffix = name;
    return image;
}

CIRCUIT_TEST("Anvil keeps names of several parts of an objective, a holder and a team") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        Temp temp;
        WorldDump world;
        world.scores = ScoreSnapshot(named_board());
        require(anvil::export_world(world, bundle, temp.root / "world").has_value(), "written");
        const auto back = anvil::import_world(temp.root / "world", bundle);
        require(back.has_value(), back ? "" : back.error());
        require(back->state.scores.image() == world.scores.image(), "the same names");
    }
}

CIRCUIT_TEST("Anvil checks statistic objectives against the target release before exporting scores") {
    const auto& older = **BundleRegistry::select_for_replay("java-1.21.4", portal_rules);
    const auto& newer = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    Temp temp;
    const auto target = temp.root / "world";
    WorldDump world;
    Scoreboard board;
    const auto* criterion = "minecraft.custom:minecraft.happy_ghast_one_cm";
    require(board.create("travel", {}, criterion) && board.set({"Op", "travel"}, 7), "statistic and score");
    world.scores = ScoreSnapshot(board.image());
    const auto refused = anvil::export_world(world, older, target);
    require(!refused && refused.error().contains(criterion) && refused.error().contains("travel") &&
            !fs::exists(target) && !fs::exists(target.string() + ".partial"), "unknown in 1.21.4");
    require(anvil::export_world(world, newer, target).has_value(), "available in 1.21.8");
    const auto back = anvil::import_world(target, newer);
    require(back && back->state.scores.image() == world.scores.image(), "the same criterion and score");
}

CIRCUIT_TEST("Anvil imports scores, display slots and teams under v15 and refuses malformed global data") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto& previous = **BundleRegistry::select_for_replay(id, player_rules);
        constexpr circuit::entity::Uuid ns{19, 2};
        Temp temp;
        WorldDump world;
        world.entity_namespace = ns;
        world.next_entity_id = 1;
        world.level(DimensionId::overworld).chunks.push_back({.pos = {0, 0}});
        const auto input = temp.root / "world";
        require(anvil::export_world(world, bundle, input, {.expected_entity_namespace = ns}).has_value(), "plain input");
        const auto read = [&](const auto& rules, anvil::Unsupported policy) {
            return anvil::import_world(input, rules, {.unsupported = policy, .entity_namespace = ns});
        };
        require(read(bundle, anvil::Unsupported::substitute).has_value(), "no scoreboard");
        const auto file = input / "data" / "scoreboard.dat";
        fs::create_directories(file.parent_path());
        const auto save = [&](Tag data, bool trailing = false) {
            auto record = Tag::compound();
            record.set("DataVersion", Tag::int_(bundle.data_version));
            record.set("data", std::move(data));
            protocol::Writer payload;
            protocol::nbt::write_named(payload, "", record);
            auto bytes = protocol::deflate_bytes(payload.bytes());
            if (trailing) bytes.push_back(std::byte{});
            std::ofstream stream(file, std::ios::binary);
            stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            require(stream.flush().good(), "write synthetic saved data");
        };
        auto empty = Tag::compound();
        empty.set("DisplaySlots", Tag::compound());
        empty.set("Objectives", Tag::list(TagType::end));
        empty.set("PlayerScores", Tag::list(TagType::compound));
        empty.set("Teams", Tag::list(TagType::compound));
        save(empty);
        require(read(bundle, anvil::Unsupported::substitute).has_value(), "empty board unchanged");
        const auto reject = [&] {
            const auto result = read(bundle, anvil::Unsupported::substitute);
            require(result && result->report.unsupported.at("unreadable file") == 1 &&
                    result->report.losses.at(0).place == "data/scoreboard.dat" &&
                    result->state.scores.image() == ScoreSnapshot{}.image(), "no silent substitution");
            const auto strict = read(bundle, anvil::Unsupported::reject);
            require(!strict && strict.error().contains("scoreboard.dat"), "the default imports nothing");
            require(read(previous, anvil::Unsupported::substitute).has_value(), "v14 retains historical handling");
        };
        save(empty, true);
        reject();
        for (auto key : {"Objectives", "Teams", "PlayerScores", "unknown"}) {
            auto data = empty;
            data.set(key, Tag::list(TagType::compound)).push(Tag::compound());
            save(data);
            reject();
        }
        auto slots = Tag::compound();
        slots.set("sidebar", Tag::string("A"));
        empty.set("DisplaySlots", std::move(slots));
        save(empty);
        reject();
        Scoreboard board;
        require(board.create("A").has_value(), "empty definition");
        require(board.set({"x", "A"}, 0) && board.set({"#fake", "A"}, -123) &&
                board.display(1, "A") && board.display(2, "A") && board.render("A", true),
                "displayed objective and explicit zero");
        auto image = board.image();
        auto& team = image.teams["amber"];
        team.display.text = "Yellow Team";
        team.prefix = {"[A] ", "gold", 1, 1};
        team.suffix.text = " +1";
        team.color = 6;
        team.collision = 2;
        team.visibility = 2;
        team.deaths = 3;
        team.friendly_fire = team.see_invisible = false;
        team.members = {"alice", "unseen"};
        world.scores = ScoreSnapshot(image);
        const auto target = temp.root / "out";
        const auto old = anvil::export_world(world, previous, target, {.expected_entity_namespace = ns});
        require(!old && old.error().contains("scoreboard") && !fs::exists(target), "no partial legacy export");
        require(anvil::export_world(world, bundle, target, {.expected_entity_namespace = ns}).has_value(),
                "export a global v15 board");
        const auto back = anvil::import_world(target, bundle, {.entity_namespace = ns});
        require(back && back->state.scores.image().teams == image.teams, "exact offline team state");
        const auto fresh = Scoreboard::restore(back->state.scores.image());
        require(fresh && fresh->objectives() == board.objectives() && fresh->slots() == board.slots() &&
                fresh->membership("alice") == "amber", "logical rows, empty scores and repeated display");
    }
}
} // namespace
