// SPDX-License-Identifier: AGPL-3.0-only
// Where both official servers built or chose the other end of a Nether portal
// (probes travel/ground and travel/links), layout by layout.
#include "transit.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/physics.hpp>
#include <format>
#include <fstream>
#include <sstream>

namespace circuit::test::transit {
namespace {
using auth::Json;

BlockState block_of_text(const std::string& text) {
    const auto open = text.find('[');
    const auto block = registry::find_block("1.21.8", text.substr(0, open));
    require(block.has_value(), text);
    std::vector<std::string> pairs;
    if (open != text.npos) {
        std::istringstream list(text.substr(open + 1, text.size() - open - 2));
        for (std::string pair; std::getline(list, pair, ',');) pairs.push_back(pair);
    }
    std::vector<registry::Property> properties;
    for (const std::string_view pair : pairs) properties.push_back({pair.substr(0, pair.find('=')), pair.substr(pair.find('=') + 1)});
    const auto state = registry::state_of(*block, properties).value();
    return physics::modeled_state_of(state).value_or(BlockState::registered(state));
}

// "fill x y z x y z block" or "setblock x y z block"
void build(const std::string& line, std::vector<CommandBody>& out) {
    std::istringstream in(line);
    std::string word, block;
    BlockPos a, b;
    in >> word >> a.x >> a.y >> a.z;
    b = a;
    if (word == "fill") in >> b.x >> b.y >> b.z;
    in >> block;
    require(bool(in), line);
    const auto state = block_of_text(block);
    for (int y = a.y; y <= b.y; ++y)
        for (int z = a.z; z <= b.z; ++z)
            for (int x = a.x; x <= b.x; ++x) out.push_back(place({x, y, z}, state));
}

int number(const Json& list, std::size_t i) { return static_cast<int>(list.items().at(i).as_number()); }
Direction along(const Json& axis) { return axis.as_string() == "x" ? Direction::east : Direction::south; }

// The opening that the traveller leaves through, as the probe writes it.
std::string passage(const std::string& version, Opening entry, DimensionId from, const std::vector<std::string>& built,
                    const std::vector<Opening>& exits) {
    Transit world("java-" + version);
    const auto to = from == surface ? lower : surface;
    std::vector<CommandBody> ground{SetGameRule{"doTileDrops", 0}};
    const int reach = to == lower ? 3 : 2;
    const ChunkPos middle = chunk_of({to == lower ? entry.origin.x >> 3 : entry.origin.x * 8, 0,
                                      to == lower ? entry.origin.z >> 3 : entry.origin.z * 8});
    ground.push_back(ticket(7, middle, static_cast<std::uint8_t>(reach)));
    for (const auto& line : built) build(line, ground);
    // The flat ground of the recording.
    if (to == surface) build(std::format("fill {} -61 {} {} -61 {} grass_block", middle.x * 16 - 16, middle.z * 16 - 16,
                                         middle.x * 16 + 31, middle.z * 16 + 31), ground);
    world.advance(world.admit(std::move(ground), [&](auto) { return to; }));
    ignite(world, from, entry, 8);
    for (std::uint32_t i = 0; i < exits.size(); ++i) ignite(world, to, exits[i], 9 + i);
    const Vec3 at{entry.origin.x + (entry.along == Direction::east ? 1. : .5), entry.origin.y + .25,
                  entry.origin.z + (entry.along == Direction::east ? .5 : 1.)};
    world.advance(world.admit({SpawnItem{at, {}, {items::coal, 1}, 200, 20}}, [&](auto) { return from; }));
    for (int i = 0; i < 6; ++i) {
        const auto state = world.advance({});
        for (const auto& e : state.level(to).entities) {
            if (e.kind != EntityKind::item) continue;
            const auto gate = detail::nether_opening(block_of(e.position), [&](BlockPos p) { return state_at(state, p, to); });
            if (!gate) return "beside a portal";
            return std::format("{} {} {} {} {}x{}", gate->along == Direction::east ? "x" : "z", gate->origin.x, gate->origin.y,
                               gate->origin.z, gate->width, gate->height);
        }
    }
    return "stayed";
}

void replay(const std::string& probe, const std::string& version) {
    std::ifstream file(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/travel/" + probe + "-" + version + ".jsonl");
    std::string line, wrong;
    require(bool(std::getline(file, line)), "no recording of " + probe);
    int count = 0, differ = 0;
    while (std::getline(file, line)) {
        const auto row = Json::parse(line).value();
        const auto& name = *row.string("case");
        const auto& value = *row.find("value");
        const auto& entry = *value.find("entry");
        const auto& seen = *value.find("gate");
        std::vector<std::string> built;
        std::vector<Opening> exits;
        if (const auto* list = value.find("built"))
            for (const auto& l : list->items()) built.push_back(l.as_string());
        if (const auto* list = value.find("exits"))
            for (const auto& e : list->items())
                exits.push_back({{number(e, 0), number(e, 1), number(e, 2)}, along(e.items().at(3)), number(e, 4), number(e, 5)});
        const auto& corner = *seen.find("corner");
        const auto& size = *seen.find("size");
        const bool x = seen.find("axis")->as_string() == "x";
        const auto expected = std::format("{} {} {} {} {}x{}", x ? "x" : "z", number(corner, 0), number(corner, 1), number(corner, 2),
                                          number(size, x ? 0 : 2), number(size, 1));
        const auto here = passage(version, {{number(entry, 0), number(entry, 1), number(entry, 2)}, along(entry.items().at(3)), 2, 3},
                                  entry.items().at(4).as_string() == "overworld" ? surface : lower, built, exits);
        ++count;
        if (here != expected && ++differ <= 40) wrong += std::format("\n{}: recorded {}, here {}", name, expected, here);
    }
    require(count > 80 && !differ, std::format("{} {}: {} of {} differ{}", probe, version, differ, count, wrong));
}

CIRCUIT_TEST("new frames stand where the official servers build them (1.21.4)") { replay("ground", "1.21.4"); }
CIRCUIT_TEST("new frames stand where the official servers build them (1.21.8)") { replay("ground", "1.21.8"); }
CIRCUIT_TEST("a portal leads to the exit that the official servers choose (1.21.4)") { replay("links", "1.21.4"); }
CIRCUIT_TEST("a portal leads to the exit that the official servers choose (1.21.8)") { replay("links", "1.21.8"); }
} // namespace
} // namespace circuit::test::transit
