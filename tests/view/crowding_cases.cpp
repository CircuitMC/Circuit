// SPDX-License-Identifier: AGPL-3.0-only
// Creatures that share space push each other as on the official servers
// (tests/fixtures/behavior/crowding-*.txt).
#include "scene_fixture.hpp"
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>

namespace circuit::test::scene {
namespace {
struct Body {
    std::string name, kind, data, team;
    Vec3 start;
    std::map<int, std::pair<Vec3, Vec3>> at;
    EntityId id{};
};
struct Crowd {
    std::string name;
    std::vector<std::string> build;
    std::vector<Body> bodies;
};

std::vector<Crowd> recorded(std::string_view version) {
    std::ifstream file(std::format("{}/tests/fixtures/behavior/crowding-{}.txt", CIRCUIT_SOURCE_DIR, version.substr(5)));
    require(file.good(), "the recorded crowds");
    std::vector<Crowd> out;
    for (std::string line, word; std::getline(file, line);) {
        std::istringstream in(line);
        in >> word;
        if (word == "case") out.emplace_back().name = line.substr(5);
        else if (word == "set") out.back().build.push_back(line.substr(4));
        else if (word == "body") {
            auto& b = out.back().bodies.emplace_back();
            in >> b.name >> b.kind >> b.start.x >> b.start.y >> b.start.z >> std::ws;
            std::getline(in, b.data);
            if (const auto i = b.data.find(",Team:\""); i != std::string::npos) {
                b.team = b.data.substr(i + 7, b.data.find('"', i + 7) - i - 7);
                b.data.erase(i, b.team.size() + 8);
            }
        } else if (word == "at") {
            int turn{};
            Vec3 p, v;
            in >> turn >> p.x >> p.y >> p.z >> v.x >> v.y >> v.z;
            out.back().bodies.back().at[turn] = {p, v};
        }
    }
    return out;
}

// What Circuit's summon wants to be told.
std::string complete(const Body& b) {
    auto data = b.data;
    for (const std::string_view word : {"Silent:1b,", ",Invulnerable:1b"})
        if (const auto i = data.find(word); i != std::string::npos) data.erase(i, word.size());
    if (b.kind != "cow" && b.kind != "pig" && b.kind != "chicken" && b.kind != "sheep") return data;
    data.pop_back();
    if (!data.contains("NoAI:1b")) data += ",NoAI:0b,NoGravity:0b";
    if (b.kind == "chicken") data += ",EggLayTime:100000";
    if (b.kind == "sheep") data += ",Color:0b,Sheared:0b";
    return data + '}';
}

double apart(Vec3 a, Vec3 b) { return std::max({std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z)}); }

CIRCUIT_TEST("creatures that share space push each other as recorded") {
    for (const auto* version : releases) {
        int bodies{}, wrong{};
        std::string list;
        std::set<std::string> refused;
        for (auto& crowd : recorded(version)) {
            Scene h(version, 3);
            h.tick({SetDayTime{18000}, SetGameRule{"maxEntityCramming", 0}, SetGameRule{"mobGriefing", 0}, ticket(100, {}, 4)});
            for (int i = 0; i < 3; ++i) h.tick();
            int place = 0; // one block for each command
            if (crowd.name.starts_with("teams ")) {
                for (const auto* team : {"red", "blue"}) h.program({40 + place++, 4, 40}, std::format("team add {}", team));
                if (const auto rule = crowd.name.substr(6); rule != "always") h.program({40 + place++, 4, 40}, "team modify red collisionRule " + rule);
            }
            std::vector<CommandBody> build;
            for (const auto& line : crowd.build) {
                CommandQueue placed;
                require(server::enqueue_placement(server::command_words(line), {}, h.bundle, placed) && placed.size(), line);
                for (auto& c : placed.drain()) build.push_back(std::move(c.body));
            }
            h.tick(std::move(build));
            std::vector<Body*> sent;
            std::set<std::string> left_out;
            for (auto& b : crowd.bodies) {
                const auto next = h.queue.next_admission();
                h.command(std::format("summon {} {} {} {} {}", b.kind, b.start.x, b.start.y, b.start.z, complete(b)));
                h.sessions.process(h.network, h.out, *h.engine);
                if (h.queue.next_admission() != next) sent.push_back(&b);
                else {
                    refused.insert(b.kind);
                    left_out.insert(b.name.substr(1));
                }
            }
            h.tick();
            std::vector<EntityId> ids;
            (void)h.engine->visit_loaded_entities(level, [&](const Entity& e) { ids.push_back(e.id); });
            std::ranges::sort(ids);
            std::erase_if(ids, [&](EntityId id) { return h.engine->entity(level, id)->kind == EntityKind::item; });
            require(ids.size() == sent.size(), std::format("{} {}: {} of {} bodies appear", version, crowd.name, ids.size(), sent.size()));
            for (std::size_t i = 0; i < ids.size(); ++i) sent[i]->id = ids[i];
            for (const auto* b : sent)
                if (!b->team.empty())
                    h.program({40 + place++, 4, 40}, std::format("team join {} @e[type={},x={},y={},z={},sort=nearest,limit=1]", b->team, b->kind, b->start.x, b->start.y, b->start.z));
            h.rewrite([&](WorldDump& state) {
                for (auto& e : state.level(level).entities)
                    if (const auto b = std::ranges::find(sent, e.id, &Body::id); b != sent.end()) {
                        e.position = (*b)->start;
                        e.velocity = {};
                        e.on_ground = false;
                        e.fall_distance = 0;
                    }
            });
            const int last = crowd.bodies.front().at.rbegin()->first;
            for (int turn = 1; turn <= last; ++turn) {
                h.tick();
                for (const auto* b : sent) {
                    const auto found = b->at.find(turn);
                    if (found == b->at.end() || left_out.contains(b->name.substr(1))) continue;
                    ++bodies;
                    const auto e = h.engine->entity(level, b->id);
                    const auto& [p, v] = found->second;
                    if (e && apart(e->position, p) < 1e-9 && apart(e->velocity, v) < 1e-9) continue;
                    if (++wrong <= 40)
                        list += std::format("\n  {} {} {} {}, turn {}: {}", version, crowd.name, b->name, b->kind, turn,
                                            e ? std::format("at {:.5f} {:.5f} {:.5f} with {:.5f} {:.5f} {:.5f}, recorded {:.5f} {:.5f} {:.5f} with {:.5f} {:.5f} {:.5f}",
                                                            e->position.x, e->position.y, e->position.z, e->velocity.x, e->velocity.y, e->velocity.z,
                                                            p.x, p.y, p.z, v.x, v.y, v.z) : "gone");
                }
            }
        }
        std::string names;
        for (const auto& kind : refused) names += ' ' + kind;
        require(!wrong, std::format("{} of {} pushed bodies differ; refused:{}{}", wrong, bodies, names, list));
        require(bodies > 500, std::format("only {} bodies compared; refused:{}", bodies, names));
    }
}

CIRCUIT_TEST("the collision rule of a team decides who is pushed and who counts in a crowd") {
    for (const auto* version : releases) {
        struct Row {
            std::string what, rule, first, second, seen;
        };
        std::vector<Row> rows;
        std::ifstream file(std::format("{}/tests/fixtures/behavior/team_table-{}.txt", CIRCUIT_SOURCE_DIR, std::string_view(version).substr(5)));
        for (std::string line; std::getline(file, line);) {
            if (line.starts_with('#')) continue;
            std::istringstream in(line);
            auto& r = rows.emplace_back();
            in >> r.what >> r.rule >> r.first >> r.second >> r.seen;
        }
        require(rows.size() == 32, "the recorded table");
        std::string wrong;
        for (const auto& r : rows) {
            Scene h(version, 3);
            const bool crowd = r.what == "hurt";
            h.tick({SetDayTime{18000}, SetGameRule{"maxEntityCramming", crowd ? 4 : 0}, ticket(100, {}, 4)});
            for (int i = 0; i < 3; ++i) h.tick();
            int place = 0;
            for (const auto* team : {"red", "blue"}) h.program({40 + place++, 4, 40}, std::format("team add {}", team));
            if (r.rule != "always") h.program({40 + place++, 4, 40}, "team modify red collisionRule " + r.rule);
            const int count = crowd ? 6 : 2;
            // Three blocks apart until each is on its team.
            for (int i = 0; i < count; ++i) {
                h.command(std::format("summon zombie {}.5 0.0 0.5 {{NoAI:1b,NoGravity:1b,PersistenceRequired:1b}}", 3 * i));
                h.sessions.process(h.network, h.out, *h.engine);
            }
            h.tick();
            std::vector<EntityId> ids;
            (void)h.engine->visit_loaded_entities(level, [&](const Entity& e) { if (e.kind == EntityKind::zombie) ids.push_back(e.id); });
            std::ranges::sort(ids);
            require(static_cast<int>(ids.size()) == count, std::format("{} bodies", ids.size()));
            for (int i = 0; i < count; ++i)
                if (const auto& team = (crowd ? i % 2 == 1 : i == 0) ? r.first : r.second; team != "none")
                    h.program({40 + place++, 4, 40}, std::format("team join {} @e[type=zombie,x={}.5,y=0,z=.5,sort=nearest,limit=1]", team, 3 * i));
            h.rewrite([&](WorldDump& state) {
                for (auto& e : state.level(level).entities)
                    if (std::ranges::contains(ids, e.id)) {
                        e.position = {std::ranges::find(ids, e.id) - ids.begin() == 1 && !crowd ? .7 : .5, 0, .5};
                        e.velocity = {};
                        e.undead().health = 20;
                    }
            });
            std::string seen(crowd ? 6 : 1, '0');
            for (int turn = 0; turn < (crowd ? 100 : 3); ++turn) {
                h.tick();
                for (std::size_t i = 0; i < ids.size(); ++i) {
                    const auto e = h.engine->entity(level, ids[i]);
                    if (crowd ? !e || e->undead().health < 20 : e && std::abs(e->velocity.x) + std::abs(e->velocity.z) > 1e-3) seen[crowd ? i : 0] = '1';
                }
            }
            if (seen != r.seen) wrong += std::format("\n  {} {} {} {} {}: {} instead of {}", version, r.what, r.rule, r.first, r.second, seen, r.seen);
        }
        require(wrong.empty(), wrong);
    }
}
} // namespace
} // namespace circuit::test::scene
