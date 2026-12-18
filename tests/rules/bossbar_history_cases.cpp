// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace {
using namespace circuit::gameplay;
using circuit::test::require;
using Write = circuit::contracts::BossMutation;

CIRCUIT_TEST("canonical boss images retain the old representation until insertion history becomes observable") {
    BossBars bars;
    const Write first{"circuit:c1", Write::Create{{"One"}}};
    const Write second{"circuit:ao", Write::Create{{"Two"}}};
    require(bars.apply(first) && !bars.image().order && bars.apply(second), "create a nonlexical tie");
    const auto tied = bars.image();
    require(tied.order && tied.order->ranks == std::vector<std::uint8_t>{1, 0} && tied.valid_order(),
            "saved order references sorted keys");
    WorldDump a, b;
    a.bossbars = BossSnapshot(tied);
    require(bars.apply({first.id, Write::Remove{}}) && bars.apply(first), "move the first entry to the end");
    const auto canonical = bars.image();
    require(!canonical.order && canonical.entries == tied.entries, "the legacy image is sufficient");
    b.bossbars = BossSnapshot(canonical);
    require(a != b && digest(a) != digest(b) && first_difference(a, b) == "global boss bars", "history is state");
    BossBars restored;
    require(restored.restore(canonical) && restored.image() == canonical && restored.order() == bars.order(),
            "no guessed insertion time for old images");
    require(restored.restore(tied) && restored.order() == *tied.order &&
            restored.apply({first.id, Write::Value{22}}) && restored.order() == *tied.order,
            "a field edit is not a new insertion");
    const auto before = restored.image();
    auto invalid = tied;
    invalid.order = bars.order();
    require(!invalid.valid_order() && !restored.restore(invalid), "no redundant extension");
    invalid.order->ranks = {0, 0};
    require(!restored.restore(invalid) && !restored.apply(first) &&
            !restored.apply({"x:none", Write::Remove{}}) && restored.image() == before,
            "malformed images and failed commands leave the live order alone");
}

CIRCUIT_TEST("boss bar table capacity outlives its final key and resumes without shrinking") {
    BossBars bars;
    for (int i = 0; i < 97; ++i)
        require(bars.apply({"group:" + std::to_string(i), Write::Create{{"T"}}}).has_value(), "grow");
    for (int i = 0; i < 97; ++i)
        require(bars.apply({"group:" + std::to_string(i), Write::Remove{}}).has_value(), "clear");
    const auto empty = bars.image();
    require(empty.entries.empty() && empty.order && empty.order->bucket_bits == 8 && empty.order->ranks.empty(),
            "the table survives an empty registry");
    WorldDump retained, fresh;
    retained.bossbars = BossSnapshot(empty);
    require(!retained.bossbars.empty() && retained != fresh && digest(retained) != digest(fresh),
            "a retained table is a distinct snapshot");
    BossBars copy;
    require(copy.restore(empty).has_value(), "restore retained capacity");
    for (auto key : {"circuit:c1", "minecraft:time", "lane:clock"}) {
        Write cmd{key, Write::Create{{"M"}}};
        require(bars.apply(cmd) && copy.apply(cmd) && copy.image() == bars.image() &&
                copy.order().bucket_bits == 8, "continuation remains exact");
    }
}
} // namespace
