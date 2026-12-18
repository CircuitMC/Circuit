// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <algorithm>
#include <array>
#include <memory>
#include <string_view>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr auto level = DimensionId::overworld;
constexpr PlayerKey user{11, 17};
constexpr auto north = Direction::north, east = Direction::east;
using Input = std::vector<CommandBody>;

struct Ring {
    BlockPos center{15, 64, -16};
    static constexpr std::array<const char*, 4> facing{"south", "west", "north", "east"};

    BlockPos frame(int i) const {
        const auto offset = i % 3 - 1;
        switch (i / 3) {
        case 0: return center.relative(north, 2).relative(east, offset);
        case 1: return center.relative(east, 2).relative(north, offset);
        case 2: return center.relative(north, -2).relative(east, offset);
        default: return center.relative(east, -2).relative(north, offset);
        }
    }
    BlockPos inner(int i) const { return center.relative(east, i / 3 - 1).relative(north, 1 - i % 3); }
    static BlockState edge(int i, bool full) {
        return registry_block("end_portal_frame", {{"eye", full ? "true" : "false"}, {"facing", facing[i / 3]}});
    }
    Input make(int gap) const {
        Input body;
        for (int i = 0; i < 12; ++i) body.emplace_back(place(frame(i), edge(i, i != gap)));
        return body;
    }
};

struct Scene {
    const VersionBundle& bundle;
    Admissions admit;
    std::unique_ptr<rt::Engine> strict, oracle;
    explicit Scene(const char* id, std::string_view rules = player_rules)
        : bundle(**BundleRegistry::select_for_replay(id, rules)) {
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = circuit::entity::Uuid{3, 5};
        restore(state);
        step({ticket(1, {0, 0}, 2)});
    }
    void restore(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 17, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 17, {}, &state);
        require(strict->dump() == oracle->dump(), "reload all cells, pending ticks and players");
    }
    void step(Input body = {}, int failures = 0) {
        const auto input = admit(std::move(body), [](auto) { return level; });
        strict->advance(input);
        oracle->advance(input);
        require(strict->trace() == oracle->trace() && strict->dump() == oracle->dump(), "same command, update and save order");
        require(std::ranges::count(strict->trace(), TraceKind::command_rejected, &TraceRecord::kind) == failures,
                "expected command decisions");
    }
    void setup(Input body, bool survival = true, std::uint8_t slot = 36, std::uint8_t count = 3) {
        if (bundle.rules->id == player_rules) {
            body.emplace_back(PlayerPresence{user, {15.5, 64, -20.5}});
            body.emplace_back(PlayerMode{user, static_cast<std::uint8_t>(!survival)});
        }
        body.emplace_back(SetPlayerSlot{user, slot, {items::ender_eye, count}});
        step(std::move(body));
    }
    ItemStack held(std::uint8_t slot = 36) const {
        const auto d = strict->dump();
        const auto it = std::ranges::find(d.players, user, &PlayerInventory::player);
        return it == d.players.end() ? ItemStack{} : it->slots[slot];
    }
    BlockState read(BlockPos p) const { return strict->block(level, p).value(); }
    std::vector<TraceRecord> effects() const {
        std::vector<TraceRecord> out;
        for (const auto& e : strict->trace())
            if (e.kind == TraceKind::level_event) out.push_back(e);
        return out;
    }
    void plane(const Ring& r, bool active) const {
        const auto state = active ? registry_block("end_portal") : blocks::air();
        for (int i = 0; i < 9; ++i) require(read(r.inner(i)) == state, "all nine interior cells");
    }
};

PlayerUse click(BlockPos p, bool survival = true, std::uint8_t slot = 36, Direction face = Direction::up) {
    return {user, slot, p, face, north, north, false, survival, 3, 3};
}

CIRCUIT_TEST("an eye in every rim position can finish the same End portal across column edges") {
    const Ring r;
    for (auto version : releases)
        for (int i = 0; i < 12; ++i) {
            Scene s(version);
            const bool survival = (i % 4) < 2;
            const std::uint8_t slot = i % 2 ? offhand_slot : 36;
            const auto hit = r.frame(i);
            s.setup(r.make(i), survival, slot, 1);
            s.plane(r, false);
            s.step({click(hit, survival, slot, survival ? Direction::up : east)});
            require(s.read(hit) == Ring::edge(i, true), "install without changing facing");
            s.plane(r, true);
            require(s.held(slot) == (survival ? ItemStack{} : ItemStack{items::ender_eye, 1}), "the using hand pays in survival");
            const auto fx = s.effects();
            require(fx.size() == 2 && fx[0].a == 1503 && fx[0].pos == hit && !fx[0].b && !fx[0].c &&
                    fx[1].a == 1038 && fx[1].pos == r.center && !fx[1].b && fx[1].c == 1,
                    "local insertion followed by the global activation at the center");
            s.step({place(hit, blocks::air())});
            s.restore(s.strict->dump());
            s.plane(r, true);
            require(s.read(hit).is_air(), "removing a frame does not collapse an existing End portal");
        }
}

CIRCUIT_TEST("a misplaced frame, missing eye, reversed direction or gap permits insertion but no portal") {
    const Ring r;
    for (auto version : releases)
        for (int bad = 0; bad < 5; ++bad) {
            Scene s(version);
            auto body = r.make(0);
            const auto other = r.frame(7);
            if (bad == 0 || bad == 1) body.emplace_back(place(other, blocks::air()));
            if (bad == 1) body.emplace_back(place(other.relative(Direction::up), Ring::edge(7, true)));
            if (bad == 2) body.emplace_back(place(other, Ring::edge(7, false)));
            if (bad == 3) body.emplace_back(place(other, Ring::edge(4, true)));
            if (bad == 4) body.emplace_back(place(r.frame(0), Ring::edge(6, false)));
            s.setup(std::move(body));
            s.step({click(r.frame(0))});
            require(s.read(r.frame(0)) == Ring::edge(bad == 4 ? 6 : 0, true), "the clicked frame still accepts the eye");
            require(s.held() == ItemStack{items::ender_eye, 2}, "one eye spent");
            const auto fx = s.effects();
            require(fx.size() == 1 && fx.front().a == 1503 && fx.front().pos == r.frame(0), "only insertion");
            s.plane(r, false);
        }
}

CIRCUIT_TEST("filled frames, pre-player rules and unreachable targets never spend an eye") {
    const Ring r;
    for (auto version : releases)
        for (int bad = 0; bad < 3; ++bad) {
            Scene s(version, bad == 1 ? identity_rules : player_rules);
            s.setup(r.make(bad == 0 ? -1 : 0));
            auto action = click(r.frame(0));
            if (bad == 2) action.reach = 2;
            s.step({action}, 1);
            require(s.held() == ItemStack{items::ender_eye, 3} && s.effects().empty(), "no activation from the rejected input");
            s.plane(r, false);
        }
}

CIRCUIT_TEST("opening an occupied End portal replays the version-specific replacement events in order") {
    const Ring r;
    for (auto version : releases)
        for (auto state : {blocks::stone(), registry_block("bedrock"), registry_block("end_portal")}) {
            const bool current = std::string_view(version) == "java-1.21.8";
            Scene s(version);
            auto body = r.make(5);
            for (int n = 0; n < 9; ++n) body.emplace_back(place(r.inner(n), state));
            s.setup(std::move(body));
            s.step({click(r.frame(5))});
            const auto fx = s.effects();
            require(fx.size() == (current ? 11 : 2) && fx.front().a == 1503 && fx.back().a == 1038, "bounded effects");
            if (current)
                for (int i = 0; i < 9; ++i) {
                    const auto& event = fx[i + 1];
                    require(event.a == 2001 && event.b == state.raw() && !event.c && event.pos == r.inner(i),
                            "previous state in X then Z order, including prior portal cells");
                }
            s.plane(r, true);
            require(count_items(s.strict->dump(), items::cobblestone) == (current && state == blocks::stone() ? 9u : 0u),
                    "the later release drops each displaced stone");
        }
}

CIRCUIT_TEST("an End frame changes a direct or conducted comparator after insertion") {
    const Ring r;
    for (auto version : releases)
        for (int gap = 0; gap < 3; ++gap) {
            const auto hit = r.frame(0);
            const auto output = hit.relative(north, gap ? 2 : 1);
            const auto dust = output.relative(north);
            Scene s(version);
            Input body{place(hit, Ring::edge(0, false)), place(output.relative(Direction::down), blocks::stone()),
                       place(dust.relative(Direction::down), blocks::stone()), place(output, blocks::comparator(north)),
                       place(dust, blocks::wire())};
            if (gap) body.emplace_back(place(hit.relative(north), gap == 1 ? blocks::stone() : blocks::glass()));
            s.setup(std::move(body));
            s.step();
            s.step();
            require(s.read(dust).level() == 0, "empty frame");
            s.step({click(hit)});
            s.restore(s.strict->dump());
            s.step();
            s.step();
            require(s.read(dust).level() == (gap == 2 ? 0 : 15), "glass does not carry the reading");
            s.step({place(hit, blocks::air())});
            s.step();
            s.step();
            require(s.read(dust).level() == (gap == 1 ? 15 : 0), "remote reading remains until a neighbor update");
        }
}

CIRCUIT_TEST("the End opening sound can be local and displaced blocks can omit drops") {
    const Ring r;
    for (auto version : releases) {
        Scene s(version);
        auto body = r.make(1);
        body.emplace_back(SetGameRule{"doTileDrops", 0});
        body.emplace_back(SetGameRule{"globalSoundEvents", 0});
        body.emplace_back(place(r.center, blocks::stone()));
        s.setup(std::move(body));
        s.restore(s.strict->dump());
        s.step({click(r.frame(1))});
        const auto fx = s.effects();
        require(fx.size() == (std::string_view(version) == "java-1.21.4" ? 2 : 3) &&
                fx.back().pos == r.center && fx.back().a == 1038 && !fx.back().c,
                "a local sound still plays at the actual center and break events are independent of drops");
        require(!count_items(s.strict->dump(), items::cobblestone), "disabled drops");
        s.plane(r, true);
    }
}

CIRCUIT_TEST("an unobservable End frame never completes a ring in only one column") {
    const Ring r{{15, 64, 0}};
    for (auto version : releases) {
        Scene s(version);
        s.setup(r.make(10));
        s.step({RemoveTicket{1}, ticket(2, {-2, 0}, 0)});
        require(!s.strict->block(level, r.frame(4)), "east edge is unloaded");
        s.step({click(r.frame(10))});
        const auto fx = s.effects();
        require(s.read(r.frame(10)) == Ring::edge(10, true) && fx.size() == 1 && fx.front().a == 1503,
                "only insertion where part of the rim is hidden");
        s.step({ticket(3, {0, 0}, 2)});
        s.plane(r, false);
        require(s.read(r.frame(4)) == Ring::edge(4, true), "no deferred changes to the hidden column");
    }
}
} // namespace
