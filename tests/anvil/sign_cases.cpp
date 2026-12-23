// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/anvil_living_fields.hpp"
#include <circuit/gameplay/sign.hpp>
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
using fixture::Tag;
using fixture::TagType;

CIRCUIT_TEST("Anvil signs read plain components and retain styled and extended records without allowing edits") {
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{15, 14};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto name : {"oak_sign", "dark_oak_wall_hanging_sign"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, name).value();
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(at, BlockState::registered(registry::block(type).default_state).raw());
        level.next_block_entity_order = 1;
        auto& be = level.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        const bool hanging = std::string_view(name).ends_with("_hanging_sign");
        SignText record{.hanging = hanging, .editor = {6, 1}};
        record.front.lines = {"red", "\"quoted\"", "line 3", "line 4"};
        record.front.color = 14;
        record.back.glowing = true;
        be.sign = SignRecord(record);
        const anvil::ExportOptions out{.expected_entity_namespace = space};
        const anvil::ImportOptions in{.entity_namespace = space, .read_flat_biome = true};
        fixture::Directory dir;
        const auto path = dir.root / "stored";
        const auto saved = anvil::export_world(world, bundle, path, out);
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        const auto& messages = row.find("front_text")->find("messages")->items();
        require(*row.find("id") == Tag::string(hanging ? "minecraft:hanging_sign" : "minecraft:sign") &&
                messages.size() == 4 && messages[0] == Tag::string(bundle.protocol == 769 ? "\"red\"" : "red") &&
                *row.find("front_text")->find("color") == Tag::string("red") &&
                *row.find("back_text")->find("has_glowing_text") == Tag::byte(1), "per-version string representation");
        record.editor = {};
        be.sign = SignRecord(record);
        const auto loaded = anvil::import_world(path, bundle, in);
        require(loaded && loaded->state.overworld().block_entities.at(0).second == be, "typed round trip");
        auto sample = fixture::basic(bundle.data_version);
        for (const auto& part : column.find("sections")->items()) {
            if (part.find("Y")->integer() != 0) continue;
            auto section = Tag::compound();
            section.set("Y", Tag::byte(0));
            section.set("block_states", *part.find("block_states"));
            sample.set("sections", Tag::list(TagType::compound)).push(std::move(section));
        }
        for (int mode : {0, 1, 2, 3}) {
            auto trial = row;
            auto face = *row.find("front_text");
            if (mode == 0) {
                const bool modern = bundle.protocol == 772;
                auto lines = Tag::list(modern ? TagType::compound : TagType::string);
                for (int i = 0; i < 4; ++i) {
                    auto rich = Tag::compound();
                    rich.set("color", Tag::string("green"));
                    rich.set("text", Tag::string("safe"));
                    lines.push(modern ? rich : Tag::string(R"({"color":"green","text":"safe"})"));
                }
                face.set("messages", std::move(lines));
            } else if (mode == 1) {
                face.set("filtered_messages", *row.find("front_text")->find("messages"));
            } else if (mode == 2) {
                trial.set("unknown", Tag::int_(13));
            } else {
                auto components = Tag::compound();
                components.set("example:future", Tag::string("intact"));
                trial.set("components", std::move(components));
            }
            trial.set("front_text", face);
            sample.set("block_entities", Tag::list(TagType::compound)).push(trial);
            fixture::write(path, sample);
            const auto opaque = anvil::import_world(path, bundle, in);
            require(opaque && !opaque->state.overworld().block_entities.at(0).second.sign,
                    "styled or extended sign is not editable");
            const auto restored = dir.root / ("opaque" + std::to_string(mode));
            require(anvil::export_world(opaque->state, bundle, restored, out).has_value(), "opaque export");
            const auto again = fixture::read(restored);
            const auto& saved_sign = again.find("block_entities")->items().at(0);
            for (const auto& key : trial.keys())
                require(saved_sign.find(key) && circuit::server::anvil::living_nbt::same(*saved_sign.find(key), *trial.find(key)),
                        "all fields retained in any key order");
        }
    }
}
} // namespace
