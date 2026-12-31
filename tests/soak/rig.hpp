// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../../app/world.hpp"
#include "../../src/view/sessions.hpp"
#include "../support/net_fakes.hpp"
#include "place.hpp"
#include "script.hpp"
#include <circuit/runtime/engine.hpp>
#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

// A saved world with its sessions and a few synthetic clients, driven through
// the calls of the server's loop, beside engines that must agree with it:
//   - the oracle gets the same commands from the first tick on;
//   - a twin is opened again and again from what the checkpoint codec returns
//     and then runs along.
namespace circuit::test::soak {
using namespace contracts;
using namespace gameplay;

// What ends a run. The kind and the message, without its numbers, tell two
// defects apart (signature()).
struct Failure : std::runtime_error {
    Failure(std::string kind, const std::string& what) : std::runtime_error(what), kind(std::move(kind)) {}
    std::string kind;
    Place thrown{}; // the frames of the last exception, named only when somebody asks
    std::string aside{}; // what the other engine did with the same tick
    Tick tick{};
    std::size_t line{}; // of the script, from 1
    [[nodiscard]] std::string place() const { return describe(thrown); }
    [[nodiscard]] std::string signature(bool placed = true) const;
};

// What a run did, for the report on coverage.
struct Tally {
    std::map<std::string, std::uint64_t> verbs, refused_verbs, kinds, commands, rejected, windows, kicks, replies;
    std::map<std::string, std::uint64_t> riders; // "rider on vehicle"
    std::map<std::string, std::uint64_t> blocks; // kinds of block entities
    std::map<std::string, std::uint64_t> records; // of the runtime's turns, by kind
    std::map<std::string, std::uint64_t> spent; // microseconds, by the kinds of failures it looked for
    std::map<std::string, std::uint64_t> mismatches; // that the sessions reported, by signature
    std::uint64_t ticks{}, checks{}, restarts{}, runs{};
    void add(const Tally& other);
    [[nodiscard]] std::string text() const;
};

struct Puppet {
    PlayerKey key{};
    std::string name;
    net::ConnId id{};
    bool online{}, fresh{};
    std::size_t read{};
    std::map<entity::Uuid, std::int32_t> numbers{}; // what this client calls the entities it sees
    std::int32_t self{}, window{}, state{}, slots{};
    std::string screen{};
    int sequence{};
    double fall{};
    bool moved{};
    std::optional<double> spring{};
    std::string asked{}; // the last command
};

class Rig {
public:
    static constexpr std::size_t most_players = 3;
    static constexpr int floor = -60; // where feet stand

    Rig(const Script& script, Tally& tally);
    ~Rig();
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    // Runs one line of a script; `wait` and restarts advance the world. An
    // action that does not apply (nobody of that name, no such creature) does
    // nothing, so that a script stays valid without some of its lines.
    // Returns whether it applied.
    bool run(std::string_view line);
    void tick();
    // Every check there is, including a crash and a clean restart.
    void finish();

    [[nodiscard]] const runtime::Engine& engine() const { return world_->read_engine(); }
    [[nodiscard]] const VersionBundle& bundle() const { return config_.bundle(); }
    [[nodiscard]] const std::array<Puppet, most_players>& puppets() const { return puppets_; }
    [[nodiscard]] std::optional<PlayerAvatar> avatar(const Puppet& p) const;
    // The entities of a level, nearest first.
    [[nodiscard]] std::vector<Entity> near(DimensionId level, Vec3 at, double distance) const;
    [[nodiscard]] std::size_t line() const { return line_; } // lines run, one more in finish()
    [[nodiscard]] const std::optional<Failure>& mismatch() const { return mismatch_; } // the first one shown to players
    [[nodiscard]] bool frozen() const { return frozen_; }
    [[nodiscard]] Tick time() const { return turns_; } // turns since the start, frozen ones included

private:
    struct Follower {
        std::string name;
        std::unique_ptr<runtime::Engine> engine;
        std::uint64_t left{}; // ticks until it is replaced; 0: never
    };
    struct Directory {
        std::filesystem::path path;
        Directory();
        ~Directory();
    };

    void add_oracle(const gameplay::WorldDump& state);
    void open();
    void close();
    void restart(bool clean);
    void check();
    void normal_turn();
    void frozen_turn();
    void follow(const std::vector<Command>& batch);
    void follow_prefix(const std::vector<Command>& batch, const runtime::CommandPrefix& receipt);
    void listen(Puppet& p);
    void physics(Puppet& p);
    [[nodiscard]] double support(DimensionId level, Vec3 at) const;
    void count(const std::vector<Command>& batch);
    [[nodiscard]] std::vector<Command> pending() const;
    [[nodiscard]] std::optional<std::pair<Entity, std::int32_t>> target(const Puppet& p, std::string_view kind, int n) const;
    void approach(Puppet& p, Vec3 to, double distance);
    protocol::Writer packet(std::string_view name) const;
    void send(Puppet& p, protocol::Writer& w);
    static std::string no_hint() { return {}; }
    template <class F, class Hint = std::string (*)()> auto guard(const char* kind, F&& body, Hint&& hint = no_hint);

    Directory dir_;
    app::Config config_;
    std::shared_ptr<const server::ServerData> data_;
    server::Wire wire_;
    std::uint32_t every_;
    bool oracle_; // the first follower
    Tally& tally_;
    std::array<Puppet, most_players> puppets_;
    std::unique_ptr<app::World> world_;
    std::unique_ptr<view::Sessions> sessions_;
    std::unique_ptr<MemoryNetwork> network_;
    std::unique_ptr<MemoryOutbox> out_;
    std::vector<Follower> followers_;
    std::vector<Command> staged_; // taken by a frozen world and not run yet
    std::uint64_t turns_{};
    int hot_{};
    bool frozen_{}, open_tick_{};
    std::uint32_t steps_{};
    std::string aside_;
    std::size_t line_{};
    std::optional<Failure> mismatch_;
    bool loud_{}; // CIRCUIT_SOAK_LOG: tell what happens
};

// Runs a script to its end. Nothing when no check failed.
// `ending`: with the restarts that every run ends with.
std::optional<Failure> play(const Script& script, Tally& tally, bool ending = true);

} // namespace circuit::test::soak
