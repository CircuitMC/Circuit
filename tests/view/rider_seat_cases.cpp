// SPDX-License-Identifier: AGPL-3.0-only
// The seat of every kind for every rider, as both official servers saved it
// two ticks after `/ride` (probe vehicles/stacks).
#include "advancement_trial.hpp"
#include "../../src/gameplay/entity_travel.hpp"
#include <circuit/auth/json.hpp>
#include <cmath>

namespace circuit::test::avatar {
namespace {
constexpr std::string_view still = "NoAI:1b";

// The `summon` data of a name in the recording: the kind and what sets it apart.
std::pair<std::string, std::string> recorded_body(const std::string& name) {
    static const std::map<std::string, std::pair<std::string, std::string>> others{
        {"sitting camel", {"camel", "LastPoseTick:-100L"}}, {"small stand", {"armor_stand", "Small:1b"}},
        {"marker stand", {"armor_stand", "Marker:1b"}}, {"sitting cat", {"cat", "Sitting:1b,Tame:1b"}},
        {"big display", {"item_display", "width:2f,height:2f"}}, {"wide interaction", {"interaction", "width:2f,height:3f"}}};
    if (const auto it = others.find(name); it != others.end()) return it->second;
    const auto space = name.find(' ');
    if (space == std::string::npos) return {name, ""};
    const auto kind = name.substr(0, space), what = name.substr(space + 1);
    if (what != "young") return {kind, "Size:" + what + ",size:" + what};
    for (const auto* baby : {"zombie", "husk", "drowned", "zombie_villager", "zombified_piglin", "piglin", "zoglin"})
        if (kind == baby) return {kind, "IsBaby:1b"};
    return {kind, "Age:-24000"};
}

Vec3 place(const auth::Json& row) { return {row.items()[0].as_number(), row.items()[1].as_number(), row.items()[2].as_number()}; }
} // namespace

CIRCUIT_TEST("every kind seats its riders where the official servers seat them") {
    const Probes empty(std::map<std::string, std::pair<std::string, std::string>>{});
    const std::map<std::string, std::pair<bool, int>> tables{ // whether the cow rides, and the heading
        {"a cow on every kind, heading 0", {true, 0}}, {"every kind on a cow, heading 0", {false, 0}},
        {"a cow on every kind, heading 90", {true, 90}}, {"every kind on a cow, heading 90", {false, 90}},
        {"a cow on the young", {true, 0}}, {"the young on a cow", {false, 0}}, {"a cow on sizes", {true, 0}}, {"sizes on a cow", {false, 0}}};
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        std::optional<Trial> t;
        const auto renew = [&] {
            t = Trial::open(("java-" + version).c_str(), empty);
            if (!t) return false;
            t->run("difficulty normal");
            for (const auto* rule : {"doMobSpawning", "doMobLoot", "doDaylightCycle"}) t->run(std::string("gamerule ") + rule + " false");
            return true;
        };
        if (!renew()) continue;
        std::ifstream recorded(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/vehicles/stacks-" + version + ".jsonl");
        require(recorded.good(), "the recording is there");
        std::string line, differ, unknown;
        int same{}, pairs{};
        std::getline(recorded, line);
        while (std::getline(recorded, line)) {
            const auto row = auth::Json::parse(line);
            const auto table = tables.find(*row->string("case"));
            if (table == tables.end()) continue;
            const auto [cow_rides, heading] = table->second;
            for (const auto& [name, value] : row->find("value")->members()) {
                // Null: the official server did not make this carrier.
                if (value.items().empty()) continue;
                if (++pairs % 12 == 0) renew();
                t->h->answer(); // or the server sends the player away while the pairs go on
                // A tag per pair: the children of a split slime keep those of their parent.
                const auto low_tag = std::format("low{}", pairs), top_tag = std::format("top{}", pairs);
                const auto summon = [&](const std::string& body, const std::string& tag) {
                    const auto [kind, data] = recorded_body(body);
                    t->run(std::format("summon {} 2.5 {} 2.5 {{Rotation:[{}f,0f],{},Tags:[{}]{}{}}}", kind, tag == low_tag ? 0 : 4, heading, still, tag,
                                       data.empty() ? "" : ",", data));
                };
                summon(cow_rides ? name : "cow", low_tag);
                summon(cow_rides ? "cow" : name, top_tag);
                (void)t->said();
                t->run(std::format("ride @e[tag={},limit=1] mount @e[tag={},limit=1]", top_tag, low_tag));
                t->ticks(2);
                const auto state = t->h->engine->dump();
                const Entity *low{}, *top{};
                for (const auto& e : state.level(level).entities)
                    for (const auto& tag : e.tags().values())
                        if (tag == low_tag) low = &e;
                        else if (tag == top_tag) top = &e;
                const bool seated = value.items().size() > 1;
                if (!low || !top) unknown += unknown.empty() ? " " + name + " (" + t->said().substr(0, 900) + ")" : " " + name;
                else {
                    const auto riders = gameplay::detail::travel::riders(*low);
                    const bool rides = !riders.empty() && riders.front() == top->id;
                    if (rides != seated) differ += std::format("\n{} | {}: {} ({})", table->first, name, rides ? "rides" : "does not ride", t->said().substr(0, 300));
                    else if (rides) {
                        const auto foot = place(value.items()[0]), seat = place(value.items()[1].items()[0]);
                        const Vec3 want{seat.x - foot.x, seat.y - foot.y, seat.z - foot.z};
                        const Vec3 have{top->position.x - low->position.x, top->position.y - low->position.y, top->position.z - low->position.z};
                        // A save keeps a rider over the middle of what carries it, so the
                        // recording cannot tell how far ahead a boat seats it.
                        const bool boat = low->kind == EntityKind::boat;
                        // The recording stood elsewhere, where a place has other bits to spare.
                        if ((!boat && std::abs(want.x - have.x) > 1e-9) || std::abs(want.y - have.y) > 1e-9 || (!boat && std::abs(want.z - have.z) > 1e-9))
                            differ += std::format("\n{} | {}: {} {} {} instead of {} {} {}", table->first, name, have.x, have.y, have.z, want.x, want.y, want.z);
                        else ++same;
                    } else ++same;
                }
                // A slime leaves smaller ones with its tags. The recording cleared the place as often.
                for (int i = 0; i < 3; ++i) {
                    t->run("kill @e[type=!player]");
                    t->ticks(22);
                }
            }
        }
        require(differ.empty(), version + differ);
        require(same > 400, std::format("{}: {} of {} pairs, unknown:{}", version, same, pairs, unknown));
    }
}

// A command seats a player on any body, also on one that is no mount.
CIRCUIT_TEST("a command that moves a ridden body of any kind tells its angles") {
    const Probes empty(std::map<std::string, std::pair<std::string, std::string>>{});
    for (const char* version : {"java-1.21.4", "java-1.21.8"})
        for (const char* kind : {"zombie", "skeleton", "creeper", "cow", "cod", "endermite", "slime", "armor_stand"}) {
            auto t = Trial::open(version, empty);
            if (!t) continue;
            t->run("difficulty normal"); // without one it is peaceful, and no monster stays
            t->run(std::format("summon {} 2.5 0 2.5 {{NoAI:1b,Tags:[low]}}", kind));
            t->run("ride @p mount @e[tag=low,limit=1]");
            t->arrive();
            require(t->h->engine->player(player)->avatar->vehicle.value != 0, std::format("{} {} carries the player: {}", version, kind, t->said()));
            (void)t->h->selected({t->h->packet("teleport_entity")});
            t->run("tp @e[tag=low] 5.5 0 5.5 90 10");
            const auto sent = t->h->selected({t->h->packet("teleport_entity")});
            require(!sent.empty(), std::format("{} {}: the rider is told: {}", version, kind, t->said()));
            auto place = protocol::open_packet(sent.front())->fields;
            (void)place.varint();
            for (int i = 0; i < 6; ++i) (void)place.f64();
            const auto yaw = place.f32().value(), pitch = place.f32().value();
            require(yaw == 90 && pitch == 10, std::format("{} {} faces {} {}", version, kind, yaw, pitch));
        }
}

} // namespace circuit::test::avatar
