// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <circuit/gameplay/random_sequence.hpp>
#include <map>
#include <optional>
#include <string>
#include <vector>

// Loaded death tables and the experience effects of the killing weapon.
// Without a loaded table the rules retain their standalone species pools.
namespace circuit::gameplay::detail::mob_loot {

struct Kill {
    bool credited{}; // a player killed it, or wounded it lately
    // The main hand of that player.
    const contracts::ItemStack* weapon{};
    int looting{};
    bool smelts{};
    bool direct{}; // the blow was the player's own
    bool archer{}; // a skeleton's arrow
    bool returned_fireball{};
};

// The key and the state a table leaves behind. A table without a sequence of
// its own has no key and draws from the stream of the body.
struct Rolled {
    std::vector<contracts::ItemStack> stacks;
    std::string key;
    SequenceIdHash hash{};
    RandomSequence next{};
};

// A sweep or command can kill several species sharing one pack sequence.
// Publish the cursors only after the entire action has been admitted.
using Cursors = std::map<std::string, RandomSequence, std::less<>>;
[[nodiscard]] inline std::optional<RandomSequence> preview(const RuleContext& ctx, const std::string& name,
                                                           const SequenceIdHash& hash, const Cursors* cursors) {
    if (cursors)
        if (const auto it = cursors->find(name); it != cursors->end()) return it->second;
    return ctx.preview_random_sequence(name, hash);
}
[[nodiscard]] bool uses_table(const RuleContext&, EntityKind);
// A refused replacement gives nothing.
[[nodiscard]] Rolled roll(RuleContext&, const Entity& body, const Kill&, Cursors* cursors, LevelRandom& local);
void commit(RuleContext&, const Rolled&);

[[nodiscard]] int experience(const RuleContext&, EntityKind, int points, const contracts::ItemStack* weapon, LevelRandom& local);
// How many orbs the one to three points of an animal can become.
[[nodiscard]] unsigned animal_orbs(const RuleContext&, EntityKind, const contracts::ItemStack* weapon);

} // namespace circuit::gameplay::detail::mob_loot
