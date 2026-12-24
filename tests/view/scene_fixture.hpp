// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../../src/protocol/sound_tables.hpp"
#include "../../src/server/block_interpreter.hpp"
#include "../../src/server/entity_data.hpp"
#include "../../src/server/functions.hpp"
#include "../../src/server/storage_edit.hpp"
#include "avatar_fixture.hpp"
#include <format>
#include <string>
#include <vector>

// One player in a world whose command blocks run. Every turn goes through the
// calls of the server's loop, so an exception from the presentation fails the
// case the way it would have stopped the server.
namespace circuit::test::scene {
using namespace avatar;
inline constexpr const char* releases[]{"java-1.21.4", "java-1.21.8"};

inline std::unique_ptr<runtime::Engine> programmed(const VersionBundle& bundle, std::uint64_t seed,
                                                   const runtime::EngineOptions& options, const WorldDump* state) {
    static const server::ServerData none{};
    auto with = options;
    with.block_interpreter = server::command_interpreter(none);
    with.load_entity = server::entity_loader(none);
    with.store_number = server::storage_edit::assign;
    return runtime::server_engine_factory()(bundle, seed, with, state);
}

struct Scene : Host {
    // With a sink for faults the sessions recover like those of a server.
    explicit Scene(const char* version, std::uint8_t mode = 1, std::function<void(std::string_view)> fault = {})
        : Host(version, portal_rules, nullptr, mode, true, {}, false, 2, false, programmed,
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, {}, std::move(fault)) {
        join();
        tick({SetGameRule{"doMobSpawning", 0}, SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doDaylightCycle", 0},
              SetCommandBlocks{true}, SetDifficulty{2}});
        tick();
        drain();
    }
    void drain() { selected({}); }
    // The body of one placement command.
    CommandBody cell(BlockPos p, std::string_view token) const {
        const auto text = std::format("setblock {} {} {} {}", p.x, p.y, p.z, token);
        CommandQueue placed;
        require(server::enqueue_placement(server::command_words(text), {}, bundle, placed) && placed.size() == 1, text);
        return std::move(placed.drain().front().body);
    }
    // A command of the player that has to be admitted.
    void run(std::string_view text) {
        const auto next = queue.next_admission();
        command(text);
        sessions.process(network, out, *engine);
        require(queue.next_admission() != next, text);
        tick();
    }
    // Runs one command from a block that is powered on placement.
    void program(BlockPos p, std::string_view text, std::vector<CommandBody> with = {}) {
        with.push_back(cell(p, std::format("command_block{{auto:1b,Command:'{}'}}", text)));
        tick(std::move(with));
        tick();
        const auto box = engine->block_entity(level, p);
        std::string answer;
        if (box && *box && (**box).program)
            for (const auto b : (**box).program->output.bytes())
                if (const auto c = std::to_integer<char>(b); c >= ' ' && c <= '~') answer += c;
        require(box && *box && (**box).program && (**box).program->success > 0, std::format("the block ran {}: {}", text, answer));
    }
    // Replaces the world between two turns. The sessions keep their state.
    template <class Edit> void rewrite(Edit edit) {
        auto state = engine->dump();
        edit(state);
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        engine = programmed(bundle, 7, options, &state);
    }
    std::vector<Entity> bodies(EntityKind kind) const {
        std::vector<Entity> result;
        for (const auto& l : engine->dump().levels)
            for (const auto& e : l.entities) if (e.kind == kind) result.push_back(e);
        return result;
    }
    struct Cue {
        std::string_view name;
        Vec3 at;
    };
    // What the player received since the last look, in order.
    struct Seen {
        std::vector<Cue> sounds;
        std::vector<int> born, gone, effects;             // network numbers and level events
        std::vector<std::pair<int, int>> status;          // network number, code
        std::vector<int> order;                           // packet ids of all of these
        [[nodiscard]] int heard(std::string_view name) const {
            return static_cast<int>(std::ranges::count(sounds, name, &Cue::name));
        }
        // For the message of a failure.
        [[nodiscard]] std::string text() const {
            std::string out = std::format("; {} born, {} gone, effects", born.size(), gone.size());
            for (int n : effects) out += std::format(" {}", n);
            out += ", status";
            for (const auto& [id, code] : status) out += std::format(" {}:{}", id, code);
            out += ", sounds";
            for (const auto& s : sounds) out += std::format(" {}", s.name);
            return out;
        }
    };
    Seen look() {
        Seen seen;
        const auto sound = packet("sound"), add = packet("add_entity"), remove = packet("remove_entities"),
                   effect = packet("level_event"), event = packet("entity_event");
        for (const auto& frame : selected({sound, add, remove, effect, event})) {
            auto opened = protocol::open_packet(frame).value();
            auto& r = opened.fields;
            seen.order.push_back(opened.id);
            if (opened.id == sound) {
                const auto holder = r.varint().value();
                require(holder > 0, "a registered sound");
                (void)r.varint().value();
                const auto x = r.i32().value(), y = r.i32().value(), z = r.i32().value();
                seen.sounds.push_back({protocol::detail::sound_table(bundle.protocol)[static_cast<std::size_t>(holder - 1)],
                                       {x / 8., y / 8., z / 8.}});
            } else if (opened.id == add) seen.born.push_back(r.varint().value());
            else if (opened.id == remove) {
                for (auto n = r.varint().value(); n > 0; --n) seen.gone.push_back(r.varint().value());
            } else if (opened.id == effect) seen.effects.push_back(r.i32().value());
            else {
                const auto id = r.i32().value();
                seen.status.emplace_back(id, int{r.u8().value()});
            }
        }
        return seen;
    }
    // Moves the player there and answers the server's correction.
    void stand(Vec3 at, float yaw = 0, float pitch = 0) {
        command(std::format("tp @s {:.3f} {:.3f} {:.3f} {} {}", at.x, at.y, at.z, yaw, pitch));
        tick();
        confirm(++moves + 1);
        tick();
    }
    int moves{}, sequence{};
};

// The turns of a frozen server: only the players act. The engine that the
// server reads from stays at the state before the freeze.
struct Frozen {
    explicit Frozen(Scene& scene) : h(scene) {
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto initial = h.engine->dump();
        still = programmed(h.bundle, 7, options, &initial);
    }
    // Returns the commands that were refused.
    std::size_t turn(bool players = true) {
        h.sessions.process(h.network, h.out, *still);
        if (players) h.sessions.prepare_frozen_players(*still);
        const auto commands = h.queue.drain();
        if (commands.empty()) return 0;
        const auto receipt = h.engine->apply_command_prefix(commands);
        h.sessions.commit_prefix(commands, receipt);
        h.sessions.publish(*still, h.out);
        h.out.flush();
        return static_cast<std::size_t>(std::ranges::count(receipt.events, TraceKind::command_rejected, &TraceRecord::kind));
    }
    void thaw() {
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.sessions.process(h.network, h.out, *still);
        h.sessions.prepare_tick(*still);
        h.engine->advance(h.queue.drain());
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
    }
    Scene& h;
    std::unique_ptr<runtime::Engine> still;
};
} // namespace circuit::test::scene
