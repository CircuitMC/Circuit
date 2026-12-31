// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "rig.hpp"
#include <deque>
#include <initializer_list>
#include <random>
#include <string>
#include <vector>

// Chooses what happens next in a random play test. The seed decides the
// release, the creatures and devices of the world and how often each kind of
// action is chosen: many differently lopsided runs reach more states than one
// that does everything equally often. A choice may look at the world, but it
// is written down as a line that no longer depends on this class.
namespace circuit::test::soak {

class Wanderer {
public:
    explicit Wanderer(std::uint64_t seed);
    // The script so far, to which run() appends.
    Script script;
    // Lets the players do things until the world has run for `ticks`.
    // Returns the failure that ended the run, if any.
    std::optional<Failure> run(std::uint64_t ticks, Tally& tally);

private:
    using Text = std::string_view;
    std::uint64_t draw(std::uint64_t n) { return n ? random_() % n : 0; }
    int between(int a, int b) { return a + static_cast<int>(draw(static_cast<std::uint64_t>(b - a + 1))); }
    bool chance(int percent) { return static_cast<int>(draw(100)) < percent; }
    template <class T> const T& pick(const std::vector<T>& from) { return from[draw(from.size())]; }
    Text any(std::initializer_list<Text> from) { return from.begin()[draw(from.size())]; }

    void push(std::string line) { next_.push_back(std::move(line)); }
    void op(std::string command);           // by whoever is online
    void rest(int most);                    // a pause of up to so many ticks
    void prologue();
    void choose(const Rig& rig);
    std::string who(const Rig& rig);        // an online player, or empty
    std::string near_spot();                // "x y z" on the ground of the arena
    std::string item();                     // an item argument
    std::string stack(Text id, int count = 1);
    std::string creature(Text kind); // its NBT
    std::string summon(Text kind);
    void birth_of(Text kind);               // summoned, now and then with a rider
    void step_up(const Rig& rig);
    bool mount_up(const Rig& rig);
    std::string device(int x, int z);       // a command that builds something at a cell
    std::string hurting_block();
    std::string selector();                 // of some entity, mostly the one in focus
    void refocus(const Rig& rig);
    void menu(const Rig& rig, const std::string& name);

    std::mt19937_64 random_;
    bool old_{}; // 1.21.4
    std::deque<std::string> next_;
    std::vector<std::string> living_, cast_; // every creature, and those of this run
    std::string focus_{"any"};
    std::vector<std::string> devices_; // "x y z" of the cells that hold one
    std::vector<int> weights_;
    std::string player_{"Alice"};
    int players_{1};
};

} // namespace circuit::test::soak
