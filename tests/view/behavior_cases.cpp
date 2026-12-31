// SPDX-License-Identifier: AGPL-3.0-only
#include "scene_fixture.hpp"
#include "probe.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

// Compares where creatures walk with recordings of the official servers
// (tests/fixtures/behavior/navigation.txt describes the format).
// Every answer takes long, so a run asks one try in forty.
//   CIRCUIT_BEHAVIOR=all        asks every try
//   CIRCUIT_BEHAVIOR=text       asks the tries whose line contains the text
//   CIRCUIT_BEHAVIOR_TABLE=1    print every answer
namespace circuit::test::scene {
namespace {
struct Body {
    std::string kind, data, target, target_data;
};
struct Stage {
    std::vector<std::string> build;
    std::vector<std::pair<int, std::string>> later;
    Vec3 from, to;
};
struct Try {
    std::string line, stage, body, flag, question;
    double a{}, b{};
    int ticks{};
    std::string answer[2];
    bool open[2]{};
};
struct Script {
    std::map<std::string, Body> bodies;
    std::map<std::string, Stage> stages;
    std::vector<Try> tries;
};

// A compound in braces, as one word.
std::string compound(std::istringstream& in) {
    std::string out;
    int depth = 0;
    in >> std::ws;
    for (char c; in.get(c);) {
        out += c;
        if (c == '{') ++depth;
        else if (c == '}' && !--depth) break;
    }
    return out;
}

const Script& script() {
    static const Script loaded = [] {
        Script s;
        std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/behavior/navigation.txt");
        require(file.good(), "the recorded ways");
        Stage* stage{};
        for (std::string line; std::getline(file, line);) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream in(line);
            std::string word;
            in >> word;
            if (word == "body") {
                std::string name;
                Body b;
                in >> name >> b.kind;
                b.data = compound(in);
                in >> b.target;
                b.target_data = compound(in);
                s.bodies.emplace(name, std::move(b));
            } else if (word == "scene") {
                in >> word;
                stage = &s.stages[word];
            } else if (word == "way") {
                in >> stage->from.x >> stage->from.y >> stage->from.z >> stage->to.x >> stage->to.y >> stage->to.z;
            } else if (word == "after") {
                int n{};
                in >> n >> std::ws;
                std::getline(in, word);
                stage->later.emplace_back(n, word);
            } else if (word == "try") {
                Try t;
                t.line = line;
                in >> t.stage >> t.body >> t.ticks >> t.question >> t.a;
                if (t.question == "route" || t.question == "reach") in >> t.b;
                in >> t.answer[0] >> t.answer[1];
                for (std::string name; in >> name;)
                    if (name.starts_with("open:")) t.open[name == "open:1.21.8"] = true;
                if (const auto at = t.body.find('@'); at != std::string::npos) {
                    t.flag = t.body.substr(at + 1);
                    t.body.resize(at);
                }
                s.tries.push_back(std::move(t));
            } else stage->build.push_back(line);
        }
        return s;
    }();
    return loaded;
}

// Moves the coordinates of `fill` and `setblock` to a corner.
std::string shifted(std::string_view text, BlockPos corner) {
    std::istringstream in{std::string(text)};
    std::string word, out;
    in >> out;
    const int count = out == "fill" ? 6 : 3;
    for (int i = 0; i < count; ++i) {
        int v{};
        in >> v;
        out += std::format(" {}", v + (i % 3 == 0 ? corner.x : i % 3 == 1 ? corner.y : corner.z));
    }
    std::getline(in, word);
    return out + word;
}

// The same for the positions in the data of a body.
std::string placed(std::string_view data, BlockPos corner) {
    std::string out(data);
    for (auto at = out.find("[I;"); at != std::string::npos; at = out.find("[I;", at + 1)) {
        int x{}, y{}, z{};
        const auto end = out.find(']', at);
        if (std::sscanf(out.c_str() + at, "[I;%d,%d,%d]", &x, &y, &z) != 3) continue;
        out.replace(at, end + 1 - at, std::format("[I;{},{},{}]", x + corner.x, y + corner.y, z + corner.z));
    }
    return out;
}

// The four farm animals are summoned with a fixed set of fields.
std::string complete(std::string_view kind, std::string data) {
    if (kind != "cow" && kind != "pig" && kind != "chicken" && kind != "sheep") return data;
    data.pop_back();
    const bool still = data.contains("NoAI:1b");
    data += still ? ",NoGravity:1b" : ",NoAI:0b,NoGravity:0b";
    if (kind == "chicken") data += ",EggLayTime:100000";
    if (kind == "sheep") data += ",Color:0b,Sheared:0b";
    return data + '}';
}

struct Trip {
    std::string answer, note;
    double far{-1e9}, low{1e9}, side{-1e9};
    int reached{};
    // What can still happen does not change the answer.
    [[nodiscard]] bool decided(const Try& t) const {
        return t.question == "far" ? far > t.a : t.question == "low" ? low < t.a : t.question == "reach" ? reached > 0 : far > t.b;
    }
};

struct Field : Scene {
    explicit Field(const char* version) : Scene(version, 3) {}
    std::string refused;
    std::set<EntityId> present() const {
        std::set<EntityId> ids;
        (void)engine->visit_loaded_entities(level, [&](const Entity& e) { ids.insert(e.id); });
        return ids;
    }
    // A large box takes more than one command.
    void edit(std::vector<CommandBody>& list, std::string_view text) const {
        CommandQueue placed;
        require(server::enqueue_placement(server::command_words(text), {}, bundle, placed) && placed.size(), text);
        for (auto& c : placed.drain()) list.push_back(std::move(c.body));
    }
    EntityId summon(std::string_view kind, Vec3 at, std::string_view data) {
        const auto before = present();
        const auto next = queue.next_admission();
        drain();
        command(std::format("summon {} {} {} {} {}", kind, at.x, at.y, at.z, complete(kind, std::string(data))));
        sessions.process(network, out, *engine);
        if (queue.next_admission() == next) {
            tick();
            std::string reply;
            for (const auto& frame : selected({packet("system_chat")}))
                for (const auto byte : frame) if (const auto c = std::to_integer<char>(byte); c >= ' ' && c <= '~') reply += c;
            refused = std::format(" {} refused: {}", kind, reply);
            return {};
        }
        tick();
        const auto expected = "minecraft:" + std::string(kind);
        for (const auto id : present()) {
            if (before.contains(id)) continue;
            const auto body = engine->entity(level, id);
            if (body && entity_kind_name(body->kind) == expected) return id;
        }
        refused = std::format(" no new {}", expected);
        return {};
    }
};

// Replay the bed corridors within earshot. Navigation records passage only.
// Also check Circuit's two-half update and the sound from blocks/hearing.
CIRCUIT_TEST("a villager on its way home after a restore opens both door halves with one sound") {
    constexpr BlockPos corner{0, 0, 3}, lower{7, 1, 4}, upper{7, 2, 4};
    for (auto version : releases) for (bool copper : {false, true}) {
        Field h(version);
        const auto& stage = script().stages.at(copper ? "doors/copper_closed/bed" : "doors/oak_closed_west/bed");
        const auto& walker = script().bodies.at(copper ? "villager_baby" : "villager");
        h.tick({SetDayTime{13000}, SetGameRule{"mobGriefing", 0}, ticket(100, {}, 1)});
        std::vector<CommandBody> build;
        for (const auto& text : stage.build) h.edit(build, shifted(text, corner));
        h.tick(std::move(build));
        const auto bottom = h.engine->block(level, lower).value(), top = h.engine->block(level, upper).value();
        require(bottom.is(BlockType::door) && top.is(BlockType::door) && !bottom.flag() && !top.flag(), "closed at dusk");
        const auto p = stage.from;
        const auto id = h.summon(walker.kind, {corner.x + p.x, corner.y + p.y, corner.z + p.z}, placed(walker.data, corner));
        require(id.value, "summon the resident");
        bool restored{}, opened{}, passed{};
        int heard{};
        for (int tick = 0; tick < 1200 && !passed; ++tick) {
            h.tick();
            heard += h.look().heard(copper ? "minecraft:block.copper_door.open" : "minecraft:block.wooden_door.open");
            const auto actor = h.engine->entity(level, id).value();
            if (!restored && actor.position.x > 3.5 && actor.ground_roam()) {
                h.rewrite([](WorldDump&) {});
                restored = true;
            }
            if (!opened && h.engine->block(level, lower).value().flag()) {
                require(restored && h.engine->block(level, lower).value() == bottom.with_flag(true) &&
                        h.engine->block(level, upper).value() == top.with_flag(true), "only the open bits change");
                opened = true;
            }
            passed = actor.position.x > 8.3;
        }
        require(passed && opened && heard == 1, "through the door with one opening sound for the spectator");
    }
}

// Each try has a world of its own, so that no other one can change it.
Trip walk(const char* version, const Try& t, const Stage* custom = nullptr) {
    constexpr BlockPos corner{48, 64, 48};
    const auto& stage = custom ? *custom : script().stages.at(t.stage);
    const auto& b = script().bodies.at(t.body);
    const auto place = [&](Vec3 p) { return Vec3{corner.x + p.x, corner.y + p.y, corner.z + p.z}; };
    Trip trip;
    Field h(version);
    h.tick({SetDifficulty{static_cast<std::uint8_t>(t.flag == "easy" ? 1 : t.flag == "hard" ? 3 : 2)}, SetDayTime{t.flag == "night" ? 13000 : 18000},
            SetGameRule{"mobGriefing", 0}, SetGameRule{"doFireTick", 0}, ticket(100, {4, 4}, 2)});
    for (int i = 0; i < 3; ++i) h.tick();
    std::vector<CommandBody> build;
    for (const auto& text : stage.build) h.edit(build, shifted(text, corner));
    h.tick(std::move(build));
    EntityId target{}, walker{};
    if (b.target == "-" || (target = h.summon(b.target, place(stage.to), placed(b.target_data, corner))).value)
        walker = h.summon(b.kind, place(stage.from), placed(b.data, corner));
    if (!walker.value) return {"missing", h.refused};
    if (target.value && !h.engine->entity(level, target)) return {"missing", " lost " + b.target};
    for (int age = 0; age <= t.ticks && !trip.decided(t); ++age) {
        std::vector<CommandBody> input;
        for (const auto& [when, text] : stage.later) {
            if (when != age) continue;
            if (!text.starts_with("target ")) { h.edit(input, shifted(text, corner)); continue; }
            std::istringstream in(text.substr(7));
            Vec3 p;
            in >> p.x >> p.y >> p.z;
            if (const auto body = h.engine->entity(level, target)) {
                StoredPlacement go{corner, corner, 0, false, {}, {}};
                go.return_only = true;
                go.operation = MoveActors{place(p), {{target, body->uuid.high, body->uuid.low, level}}};
                input.push_back(std::move(go));
            }
        }
        h.tick(std::move(input));
        const auto e = h.engine->entity(level, walker);
        if (!e) break;
        const Vec3 p{e->position.x - corner.x, e->position.y - corner.y, e->position.z - corner.z};
        trip.far = std::max(trip.far, p.x);
        trip.low = std::min(trip.low, p.y);
        trip.side = std::max(trip.side, p.z);
        if (t.question == "reach" && !trip.reached && std::abs(p.x - t.a) < 2.2 && std::abs(p.y - t.b) < 2.2) trip.reached = age + 1;
    }
    if (t.question == "route") trip.answer = trip.far <= t.b ? "no" : trip.side > t.a ? "ring" : "direct";
    else trip.answer = trip.decided(t) ? "yes" : "no";
    trip.note = std::format(" far {:.2f} low {:.2f} side {:.2f}", trip.far, trip.low, trip.side);
    if (trip.reached) trip.note += std::format(" after {}", trip.reached);
    return trip;
}

const Try& recorded_trial(const std::string& course) {
    const auto prefix = "try " + course + " ";
    const auto trial = std::ranges::find_if(script().tries, [&](const Try& t) { return t.line.starts_with(prefix); });
    require(trial != script().tries.end(), "no course for " + course);
    return *trial;
}

// Keep these short crossings in every run, independently of the one-in-forty
// sample. The door along the wall tests the route without requiring a break.
CIRCUIT_TEST("recorded door routes for breakers and piglins and the vindicator's trapdoor gap") {
    for (const std::string course : {"doors/oak_along_closed zombie_breaker", "doors/oak_along_closed husk_breaker",
                                     "doors/oak_closed_west piglin", "doors/copper_closed piglin_brute",
                                     "shapes/gap_1_trapdoor_open/11 vindicator"}) {
        const auto& trial = recorded_trial(course);
        for (auto version : releases) {
            const auto trip = walk(version, trial);
            const auto& expected = trial.answer[std::string_view(version).ends_with("8")];
            require(trip.answer == expected, std::format("{} {} recorded {}, here {}{}", version, course, expected, trip.answer, trip.note));
        }
    }
}

// The copies have different random draws. Ask the same question as the
// probe (arrival, fall, or route), and require an observed outcome.
void ways(const std::string& version) {
    replay_probe("creatures/ways", version, [&](const std::string& name, const auth::Json& value) -> std::string {
        Try t;
        Stage snow;
        if (name.starts_with("from slabs onto snow of ")) {
            const int layers = std::stoi(name.substr(std::string_view("from slabs onto snow of ").size()));
            snow.from = {2.5, .5, 1.5};
            snow.to = {12.5, 1.125, 1.5};
            snow.build = {"fill 0 -1 0 14 -1 2 stone", "fill 1 0 1 6 0 1 stone_slab[type=bottom]",
                          "fill 7 0 1 13 0 1 stone", std::format("fill 7 1 1 13 1 1 snow[layers={}]", layers),
                          "fill 0 0 0 13 4 0 stone", "fill 0 0 2 13 4 2 stone",
                          "fill 0 0 1 0 4 1 stone", "fill 14 0 0 14 4 2 stone"};
            t.body = "husk";
            t.question = "far";
            t.a = 9.4;
            t.ticks = 160;
        } else t = recorded_trial(name);
        const auto trip = walk(("java-" + version).c_str(), t, snow.build.empty() ? nullptr : &snow);
        require(trip.answer != "missing", name + trip.note);
        const auto* copies = value.find("copies");
        require(copies && !copies->items().empty(), name);
        for (const auto& copy : copies->items())
            if (copy.items().at(0).as_string() == trip.answer) return {};
        return trip.answer + trip.note;
    });
}

CIRCUIT_TEST("creatures take recorded routes in the ways probe (1.21.4)") { ways("1.21.4"); }
CIRCUIT_TEST("creatures take recorded routes in the ways probe (1.21.8)") { ways("1.21.8"); }


bool accepted(std::string_view answer, std::string_view recorded, bool open) {
    return answer != "missing" && (answer == recorded) != open;
}

CIRCUIT_TEST("an open navigation answer still requires both summons") {
    require(accepted("direct", "ring", true), "a known disagreement");
    require(!accepted("ring", "ring", true), "report an agreement");
    require(!accepted("missing", "ring", true), "a refused summon cannot stand in for a route");
}

void compare(const char* version, std::string_view topic) {
    const bool newer = std::string_view(version).ends_with("8");
    const char* only = std::getenv("CIRCUIT_BEHAVIOR");
    const bool table = std::getenv("CIRCUIT_BEHAVIOR_TABLE") != nullptr;
    std::string wrong;
    int count = 0, index = 0, trials = 0;
    for (const auto& t : script().tries) {
        if (!t.stage.starts_with(topic) || t.answer[newer] == "?" ||
            !(!only ? ++index % 40 == 1 : std::string_view(only) == "all" || t.line.contains(only))) continue;
        const auto trip = walk(version, t);
        ++trials;
        const bool same = trip.answer == t.answer[newer];
        if (table) std::cout << std::format("{} {} {} {} {} is {}{}\n", same ? "SAME" : "DIFF", version, t.stage,
                                            t.body + (t.flag.empty() ? "" : "@" + t.flag), t.answer[newer], trip.answer, trip.note) << std::flush;
        if (!accepted(trip.answer, t.answer[newer], t.open[newer]) && ++count <= 20)
            wrong += std::format("\n{} {} {}: recorded {}, here {}{}{}", version, t.stage, t.body, t.answer[newer], trip.answer,
                                 trip.note, same ? "; not open any more" : "");
    }
    require(trials > 0, std::format("{} {}: no recorded trials selected", version, topic));
    require(!count, std::format("{} answers{}", count, wrong));
}

CIRCUIT_TEST("creatures climb recorded steps like those of 1.21.4") { compare("java-1.21.4", "steps/"); }
CIRCUIT_TEST("creatures climb recorded steps like those of 1.21.8") { compare("java-1.21.8", "steps/"); }
CIRCUIT_TEST("creatures fit through recorded shapes like those of 1.21.4") { compare("java-1.21.4", "shapes/"); }
CIRCUIT_TEST("creatures fit through recorded shapes like those of 1.21.8") { compare("java-1.21.8", "shapes/"); }
CIRCUIT_TEST("creatures choose recorded ways by cost like those of 1.21.4") { compare("java-1.21.4", "cost/"); }
CIRCUIT_TEST("creatures choose recorded ways by cost like those of 1.21.8") { compare("java-1.21.8", "cost/"); }
CIRCUIT_TEST("creatures cross recorded water like those of 1.21.4") { compare("java-1.21.4", "water/"); }
CIRCUIT_TEST("creatures cross recorded water like those of 1.21.8") { compare("java-1.21.8", "water/"); }
CIRCUIT_TEST("creatures use recorded doors like those of 1.21.4") { compare("java-1.21.4", "doors/"); }
CIRCUIT_TEST("creatures use recorded doors like those of 1.21.8") { compare("java-1.21.8", "doors/"); }
CIRCUIT_TEST("creatures go down recorded drops like those of 1.21.4") { compare("java-1.21.4", "drops/"); }
CIRCUIT_TEST("creatures go down recorded drops like those of 1.21.8") { compare("java-1.21.8", "drops/"); }
} // namespace
} // namespace circuit::test::scene
