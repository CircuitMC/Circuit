// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "scene_fixture.hpp"
#include <circuit/protocol/content.hpp>
#include <map>
#include <set>

namespace circuit::test::scene {
// Runs commands by blocks that are placed in one tick, in the given order.
// A world that failed is replaced, so one case reports every failure.
struct Matrix {
    explicit Matrix(const char* release, std::uint8_t mode) : version(release), mode(mode) { open(); }
    void open() {
        h = std::make_unique<Scene>(version, mode);
        h->tick({SetGameRule{"keepInventory", 1}, SetGameRule{"doImmediateRespawn", 1}, SetGameRule{"doMobLoot", 0},
                 SetGameRule{"mobGriefing", 0}, SetGameRule{"doFireTick", 0}});
        used = 0;
        born.clear();
        shown.clear();
    }
    // Returns how many of the commands succeeded, or nothing after a failure.
    std::optional<int> run(const std::string& what, const std::vector<std::string>& commands, int ticks) {
        try {
            std::vector<CommandBody> bodies;
            for (std::size_t i = 0; i < used; ++i) bodies.push_back(h->cell(at(i), "air"));
            const auto user = h->engine->player(player);
            if (user && user->avatar && user->avatar->living.dead) {
                h->input(h->play("client_command").varint(0).take());
                h->tick();
            }
            if (used) h->tick(std::move(bodies));
            bodies.clear();
            for (std::size_t i = 0; i < commands.size(); ++i)
                bodies.push_back(h->cell(at(i), std::format("command_block{{auto:1b,Command:'{}'}}", commands[i])));
            used = commands.size();
            h->tick(std::move(bodies));
            h->tick();
            int passed = 0;
            for (std::size_t i = 0; i < used; ++i) {
                const auto box = h->engine->block_entity(level, at(i));
                require(box && *box && (**box).program, "the command block is in place");
                if ((**box).program->success > 0) {
                    ++passed;
                    if (commands[i].starts_with("summon ")) ++summons;
                }
            }
            for (int i = 0; i < ticks; ++i) h->tick();
            answer();
            return passed;
        } catch (const std::exception& e) {
            failures[std::format("{}: {}", version, e.what())].insert(what);
            open();
            return {};
        }
    }
    // Does what a client does by itself, and notes the bodies it was shown.
    void answer() {
        const auto alive = h->packet("keep_alive"), moved = h->packet("player_position"), add = h->packet("add_entity");
        const auto orb = h->bundle.protocol == 769 ? h->packet("add_experience_orb") : -1;
        for (const auto& frame : h->selected({alive, moved, add, orb})) {
            auto opened = protocol::open_packet(frame).value();
            if (opened.id == alive) h->input(h->play("keep_alive").i64(opened.fields.i64().value()).take());
            else if (opened.id == moved) h->confirm(opened.fields.varint().value());
            else if (opened.id == orb) {
                shown.insert(protocol::ContentTables::for_protocol(h->bundle.protocol)->entity_type("minecraft:experience_orb").value());
            } else {
                born.push_back(opened.fields.varint().value());
                (void)opened.fields.uuid().value();
                const auto type = opened.fields.varint().value();
                shown.insert(type);
                if (!a_target(h->bundle, type)) born.pop_back();
            }
        }
        if (born.size() > 16) born.erase(born.begin(), born.end() - 16);
    }
    // The player hits everything that appeared lately, then waits.
    void strike(const std::string& what, int ticks) {
        try {
            for (const auto number : std::exchange(born, {})) {
                h->input(h->play("interact").varint(number).varint(1).boolean(false).take());
                h->input(h->play("swing").varint(0).take());
            }
            for (int i = 0; i < ticks; ++i) h->tick();
            answer();
        } catch (const std::exception& e) {
            failures[std::format("{}: {}", version, e.what())].insert(what);
            open();
        }
    }
    static BlockPos at(std::size_t i) { return {-6 + static_cast<int>(i % 6), 0, -6 + static_cast<int>(i / 6)}; }
    const char* version;
    std::uint8_t mode;
    std::unique_ptr<Scene> h;
    std::size_t used{};
    std::size_t summons{}; // across fresh worlds, for this sweep and release only
    std::vector<int> born{};
    std::set<int> shown{};
    std::map<std::string, std::set<std::string>> failures;
};

// Runs the same commands on every release and reports all failures at once.
template <class Body> void sweep(std::uint8_t mode, Body body) {
    std::map<std::string, std::set<std::string>> failures;
    for (auto version : releases) {
        Matrix m(version, mode);
        body(m);
        if (!m.summons) failures[std::format("{}: no successful summons", version)].insert("whole matrix");
        failures.merge(m.failures);
    }
    std::string text;
    for (const auto& [error, places] : failures) {
        text += "\n" + error + " (" + std::to_string(places.size()) + ")";
        int shown = 0;
        for (const auto& place : places) if (shown++ < 12) text += "\n    " + place;
    }
    require(failures.empty(), text);
}

// All combinations take half an hour. A normal run takes a part of them, with
// other kinds on each release. CIRCUIT_MATRIX=full runs everything.
inline bool full() {
    const char* choice = std::getenv("CIRCUIT_MATRIX");
    return choice && std::string_view(choice) == "full";
}

inline std::vector<std::string> kinds(const Matrix& m, std::size_t stride) {
    std::vector<std::string> out;
    for (std::uint8_t i = 0; i < entity_kind_count; ++i)
        if (const auto name = entity_kind_name(static_cast<EntityKind>(i)); !name.empty() && name != "player")
            out.emplace_back(name.starts_with("minecraft:") ? name.substr(10) : name);
    std::ranges::sort(out);
    out.erase(std::ranges::unique(out).begin(), out.end());
    if (full()) return out;
    std::vector<std::string> part;
    for (std::size_t i = m.version == releases[0] ? 0 : stride / 2; i < out.size(); i += stride) part.push_back(out[i]);
    return part;
}
} // namespace circuit::test::scene
