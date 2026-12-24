// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/structure_template.hpp"
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <array>
#include <limits>
#include <zlib.h>

namespace {
using namespace circuit::test;
using circuit::protocol::nbt::Tag;
using circuit::protocol::nbt::TagType;
using circuit::server::place_template;
using R = circuit::server::TemplateRotation;
using M = circuit::server::TemplateMirror;
constexpr auto world = DimensionId::overworld;
constexpr BlockPos pivot{-16, 64, -16};

Tag ints(int x, int y, int z) {
    auto t = Tag::list(TagType::int_);
    for (auto value : {x, y, z}) t.push(Tag::int_(value));
    return t;
}
Tag state(std::string name, std::string axis = {}) {
    auto t = Tag::compound();
    t.set("Name", Tag::string("minecraft:" + name));
    if (!axis.empty()) t.set("Properties", Tag::compound()).set("axis", Tag::string(std::move(axis)));
    return t;
}
Tag cell(int x, int y, int z, int index) {
    auto t = Tag::compound();
    t.set("pos", ints(x, y, z));
    t.set("state", Tag::int_(index));
    return t;
}
Tag entries(std::initializer_list<Tag> cells) {
    auto t = Tag::list(TagType::compound);
    for (const auto& e : cells) t.push(e);
    return t;
}
Tag asymmetric(const VersionBundle& bundle) {
    auto t = Tag::compound();
    t.set("DataVersion", Tag::int_(bundle.data_version));
    t.set("size", ints(3, 2, 2));
    t.set("palette", entries({state("oak_log", "x"), state("stone"), state("air"), state("structure_void")}));
    t.set("blocks", entries({cell(2, 1, 1, 0), cell(0, 0, 0, 1), cell(1, 0, 0, 2), cell(0, 0, 1, 3)}));
    t.set("entities", Tag::list(TagType::end));
    return t;
}
std::string encode(const Tag& tag, bool trailing = false) {
    circuit::protocol::Writer w;
    circuit::protocol::nbt::write_named(w, "", tag);
    if (trailing) w.u8(0);
    auto data = w.take();
    z_stream z{};
    require(deflateInit2(&z, 1, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK, "gzip writer");
    std::string output(deflateBound(&z, data.size()), '\0');
    z.next_in = reinterpret_cast<Bytef*>(data.data());
    z.avail_in = static_cast<uInt>(data.size());
    z.next_out = reinterpret_cast<Bytef*>(output.data());
    z.avail_out = static_cast<uInt>(output.size());
    const auto status = deflate(&z, Z_FINISH);
    const auto size = z.total_out;
    deflateEnd(&z);
    require(status == Z_STREAM_END, "complete test stream");
    output.resize(size);
    return output;
}

CIRCUIT_TEST("structure template mirrors precede quarter turns at a negative chunk corner") {
    constexpr std::array<BlockPos, 12> offsets{{
        {2,1,1}, {-1,1,2}, {-2,1,-1}, {1,1,-2},
        {2,1,-1}, {1,1,2}, {-2,1,1}, {-1,1,-2},
        {-2,1,1}, {-1,1,-2}, {2,1,-1}, {1,1,2}}};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, player_rules);
        const auto bytes = encode(asymmetric(bundle));
        std::size_t i = 0;
        for (auto mirror : {M::none, M::left_right, M::front_back}) {
            for (auto turn : {R::none, R::clockwise_90, R::clockwise_180, R::counterclockwise_90}) {
                const auto writes = place_template(bundle, bytes, world, pivot, turn, mirror);
                require(writes && writes->size() == 3, "missing cells and structure void preserve existing terrain");
                const auto offset = offsets.at(i);
                const auto log = registry_block("oak_log", {{"axis", (i++ & 1) ? "z" : "x"}});
                const auto& first = writes->front();
                require(first.pos == BlockPos{pivot.x + offset.x, 65, pivot.z + offset.z} &&
                        first.state == log.raw(), "pivot, handedness and log axis");
                require((*writes)[1].pos == pivot && (*writes)[1].state == blocks::stone().raw() &&
                        writes->back().state == blocks::air().raw(), "ordered writes include explicit air");
                require(std::ranges::all_of(*writes, [](const auto& c) {
                    return c.command_placement && !c.expected_generation;
                }), "player placement history");
            }
        }
        const auto& older = **BundleRegistry::select_for_simulation(game);
        const auto direct = place_template(older, bytes, world, pivot);
        require(direct && !direct->front().command_placement, "direct placement history");
    }
}

CIRCUIT_TEST("structure templates reject foreign, ambiguous and lossy input before any writes") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_simulation(game);
        const auto good = asymmetric(b);
        const auto refuses = [&](std::string key, Tag value) {
            auto altered = good;
            altered.set(std::move(key), std::move(value));
            require(!place_template(b, encode(altered), world, pivot), "unsupported structure");
        };
        refuses("DataVersion", Tag::int_(b.data_version + 1));
        refuses("DataVersion", Tag::long_(b.data_version));
        refuses("palettes", Tag::list(TagType::list));
        refuses("entities", entries({Tag::compound()}));
        auto container = cell(2, 1, 0, 2);
        container.set("nbt", Tag::compound());
        refuses("blocks", entries({cell(0, 0, 0, 1), container}));
        refuses("blocks", entries({cell(0, 0, 0, 1), cell(0, 0, 0, 2)}));
        refuses("blocks", entries({cell(0, 0, 0, 1), cell(2, 1, 0, -1)}));
        refuses("blocks", entries({cell(0, 0, 0, 1), cell(2, 1, 0, 4)}));
        refuses("blocks", entries({cell(0, 0, 0, 1), cell(3, 0, 0, 1)}));
        refuses("blocks", entries({cell(0, -1, 0, 1)}));
        refuses("blocks", entries({cell(0, 0, 0, 3)}));
        refuses("blocks", entries({}));
        refuses("size", ints(3, 0, 2));
        refuses("size", ints(std::numeric_limits<int>::max(), 2, 2));
        for (const auto& unknown : {state("chest"), state("stone", "z"), state("oak_log", "q"), state("oak_log")})
            refuses("palette", entries({unknown, state("stone"), state("air"), state("structure_void")}));
        const auto valid = encode(good);
        for (const auto& input : {std::string{}, valid.substr(0, valid.size() - 1), valid + valid,
                                  valid + std::string(1, '\0'), encode(good, true), std::string((2 << 20) + 1, 'x')})
            require(!place_template(b, input, world, pivot), "non-exact input stream");
    }
}

CIRCUIT_TEST("structure template placement checks transformed extents against the selected level") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_simulation(game);
        const auto bytes = encode(asymmetric(b));
        for (auto level : level_order) {
            const auto shape = b.shape(level);
            const int y = shape.min_y + shape.height - 2;
            require(place_template(b, bytes, level, {-world_border, y, 0}).has_value(), "last legal top");
            require(!place_template(b, bytes, level, {0, y + 1, 0}), "one layer too tall");
            require(!place_template(b, bytes, level, {-world_border, y, 0}, R::none, M::front_back),
                    "reflected edge crosses world border");
            require(!place_template(b, bytes, level, {0, y, world_border - 2}, R::clockwise_90),
                    "width becomes depth");
        }
        require(!place_template(b, bytes, static_cast<DimensionId>(200), pivot), "foreign dimension");
        require(!place_template(b, bytes, world, pivot, static_cast<R>(13)), "invalid rotation");
        require(!place_template(b, bytes, world, pivot, R::none, static_cast<M>(-1)), "invalid mirror");
        require(!place_template(b, bytes, world, {std::numeric_limits<int>::min(), 4, 3}), "unsafe origin");
    }
}

CIRCUIT_TEST("fossil geometry and ore overlays keep independent order, orientations and v15 bounds") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto& old = **BundleRegistry::select_for_replay(game, player_rules);
        auto geometry = asymmetric(bundle);
        geometry.set("palette", entries({state("bone_block", "x"), state("bone_block", "y"),
                                         state("bone_block", "z"), state("structure_void")}));
        const auto bytes = encode(geometry);
        const auto turned = place_template(bundle, bytes, world, pivot, R::clockwise_90);
        require(turned && turned->size() == 3 &&
                turned->at(0).state == registry_block("bone_block", {{"axis","z"}}).raw() &&
                turned->at(1).state == registry_block("bone_block", {{"axis","y"}}).raw() &&
                turned->at(2).state == registry_block("bone_block", {{"axis","x"}}).raw() &&
                !place_template(old, bytes, world, pivot), "only horizontal bone axes change");
        for (auto name : {"coal_ore", "deepslate_coal_ore", "diamond_ore", "deepslate_diamond_ore"}) {
            geometry.set("palette", entries({state(name), state("air"), state("air"), state("structure_void")}));
            const auto overlay = place_template(bundle, encode(geometry), world, pivot, R::clockwise_90);
            require(overlay && overlay->front().pos == turned->front().pos &&
                    overlay->front().state == registry_block(name, {}).raw(), "the overlay uses the same pivot");
        }
        geometry.set("palette", entries({state("bone_block", "bad"), state("air"), state("air"),
                                          state("structure_void")}));
        require(!place_template(bundle, encode(geometry), world, pivot), "no fallback axis");
    }
}

CIRCUIT_TEST("prepared structures keep empty columns and do not depend on the source buffer") {
    const auto& a = **BundleRegistry::select_for_replay("java-1.21.4", player_rules);
    const auto& b = **BundleRegistry::select_for_replay("java-1.21.8", player_rules);
    auto sparse = asymmetric(a);
    sparse.set("size", ints(48, 5, 18));
    sparse.set("blocks", entries({cell(0, 0, 0, 1)}));
    const auto plan = circuit::server::prepare_template(a, encode(sparse));
    require(plan && plan->size == BlockPos{48, 5, 18} && plan->cell_count() == 1, "retain full sparse extent");
    const auto corner = plan->far_corner(a, world, pivot, R::clockwise_90, M::front_back);
    require(corner == BlockPos{-33, 68, -63}, "transform the empty part of the box");
    const BlockPos edge{world_border - 1, 64, 0};
    require(!plan->place(a, world, edge, R::none, M::none), "unwritten extent would cross border");
    require(!plan->place(b, world, pivot, R::none, M::none), "never reuse a palette across versions");
    const auto legal = plan->place(a, world, edge, R::none, M::front_back);
    require(legal && legal->size() == 1 && legal->front().pos == edge, "a failed call leaves the plan reusable");
}
} // namespace
