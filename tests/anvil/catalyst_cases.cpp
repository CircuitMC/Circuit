// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/catalyst.hpp>
#include <circuit/server/anvil.hpp>
#include "../../src/server/sensor_data.hpp"

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
using fixture::Tag;
using fixture::TagType;

CIRCUIT_TEST("Anvil catalyst keeps cursor order, facings and independent delays") {
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{15, 14};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, "sculk_catalyst").value();
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(at, BlockState::registered(registry::block(type).default_state).raw());
        level.next_block_entity_order = 1;
        auto& be = level.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        namespace server = circuit::server;
        catalyst::Cursors records{{{15, 1, 6}, 5, 0, 1, {}}, {{-6, 3, 2}, 31, 7, 0, 0}, {{2, 1, 1}, 992, 1, 1, 35}};
        be.catalyst = catalyst::Record(records);
        constexpr BlockPos offset{-3, 71, 8};
        const auto coordinates = [&](const Tag& data) {
            return data.find("x") && data.find("x")->integer() == offset.x &&
                data.find("y") && data.find("y")->integer() == offset.y &&
                data.find("z") && data.find("z")->integer() == offset.z;
        };
        require(coordinates(server::catalyst_data(records, bundle.protocol, offset)) &&
                coordinates(server::sensor_data({}, bundle.protocol, offset)) &&
                coordinates(server::shrieker_data({}, bundle.protocol, offset)) &&
                coordinates(server::gateway_data({}, bundle.protocol, offset)),
                "each position is stored as three independent integer fields");
        fixture::Directory dir;
        const auto path = dir.root / "stored";
        const auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        const auto& values = row.find("cursors")->items();
        require(values.size() == 3 && !values.front().find("facings") &&
                values.at(1).find("facings")->items().empty() &&
                values.back().find("facings")->items().size() == 3, "distinct missing and empty face sets");
        require(*values.back().find("pos") == Tag::int_array({2,1,1}) &&
                *values.back().find("charge") == Tag::int_(992), "world coordinates and integer charge");
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
        require(loaded && loaded->state.overworld().block_entities.at(0).second == be, "exact catalyst after restore");
        const auto invalid = [&](auto name, Tag value) {
            auto bad = row;
            auto entries = Tag::list(TagType::compound);
            auto entry = values.front();
            entry.set(name, std::move(value));
            entries.push(std::move(entry));
            bad.set("cursors", std::move(entries));
            require(!server::read_catalyst_data(bad, bundle.protocol), "unsafe catalyst input");
        };
        invalid("pos", Tag::int_array({0,1}));
        invalid("charge", Tag::int_(1001));
        invalid("charge", Tag::int_(0));
        invalid("update_delay", Tag::int_(-1));
        invalid("decay_delay", Tag::int_(65536));
        auto sides = Tag::list(TagType::string);
        sides.push(Tag::string("east"));
        sides.push(Tag::string("east"));
        invalid("facings", sides);
    }
}

CIRCUIT_TEST("a cold gateway keeps age, precision and exit, and drops its short visual pulse") {
    constexpr BlockPos p{7, 74, 3};
    constexpr circuit::entity::Uuid space{72, 54};
    namespace server = circuit::server;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool linked : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(p, registry_block("end_gateway").raw());
        level.next_block_entity_order = 1;
        auto& box = level.block_entities.emplace_back(p, BlockEntity{}).second;
        box.kind = BlockType::other;
        auto& g = box.gateway.emplace();
        g.age = 2401;
        g.cooldown = 39;
        if (linked) {
            g.exit = BlockPos{1028, 80, -1};
            g.exact = true;
        }
        fixture::Directory dir;
        const auto path = dir.root / "gateway";
        auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved.has_value(), "export active gateway");
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(row.find("Age") && *row.find("Age") == Tag::long_(2401) &&
                bool(row.find("components")) == (bundle.protocol == 772) &&
                bool(row.find("exit_portal")) == linked && bool(row.find("ExactTeleport")) == linked,
                "wire-independent cold fields");
        auto loaded = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
        g.cooldown = 0;
        require(loaded && loaded->state.overworld().block_entities.at(0).second == box, "only the pulse is cold");
        auto bad = row;
        bad.set("exit_portal", Tag::int_array({1,2}));
        require(!server::read_gateway_data(bad, bundle.protocol), "short gateway exit");
        bad = row;
        bad.set("Age", Tag::long_(-1));
        require(!server::read_gateway_data(bad, bundle.protocol), "negative gateway age");
        const auto packet = server::gateway_data(g, bundle.protocol);
        require(!packet.find("x") && !packet.find("id") && !packet.find("components") &&
                packet.find("Age") && bool(packet.find("exit_portal")) == linked, "update omits disk framing");
    }
}
} // namespace
