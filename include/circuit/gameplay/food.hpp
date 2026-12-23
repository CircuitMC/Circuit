// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/effects.hpp>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// Eating and drinking: the items players consume by holding use, as both
// official servers give them by default (client/eat). Nutrition and
// saturation from PrismarineJS minecraft-data foods.json: its foodPoints,
// and half its saturationRatio in pc/1.21.4 and pc/1.21.8 (the same for
// every food; pc/1.21.1 gives that as its saturation, and lists the ominous
// bottle as food, which both official servers do not treat as food); use
// times, the foods eaten with full hunger, what each leaves and its effects
// from minecraft.wiki ("Food", each item's page). Both official servers
// gave the same for the 18 kinds client/eat eats, in the ways it eats them.
namespace circuit::gameplay::food {

// The sound a use makes while it lasts, and a food's when it is eaten.
enum class Sound : std::uint8_t { eat, drink, honey_drink };
// What consuming does besides food and the item's effects.
enum class Special : std::uint8_t {
    none,
    clear_effects, // milk: every effect ends
    remove_poison, // honey
    teleport,      // chorus fruit: to a random place within 8 blocks
    stew,          // suspicious stew: the effects its stack names
    potion,        // a potion's effects, the instant ones at once
    ominous,       // an ominous bottle: bad omen at its stack's amplifier
};
// An effect consuming gives, in the item's order, with its chance.
struct Chance {
    std::string_view effect;
    std::int32_t amplifier{};
    std::int32_t duration{}; // ticks
    float probability{1.0f};
};
struct Consumable {
    std::string_view item;            // without "minecraft:"
    std::int32_t nutrition{};         // 0: no food (no hunger to wait for, no sounds at the end)
    float saturation_modifier{};      // saturation given: nutrition x modifier x 2
    bool always{};                    // eaten with full hunger
    std::int32_t ticks{32};           // the use's length
    Sound sound{Sound::eat};
    std::string_view remainder;       // the item left, "" for none
    std::span<const Chance> effects;
    Special special{};

    [[nodiscard]] bool food() const noexcept { return nutrition > 0; }
    [[nodiscard]] bool drink() const noexcept { return sound != Sound::eat; }
    [[nodiscard]] float saturation() const noexcept { return static_cast<float>(nutrition) * saturation_modifier * 2.0f; }
};

// Actions of an explicit consumable. Each group draws at most one
// probability decision for its entire list of levels. The sequence owns
// the resolved registry ids and complete sound holders for this use.
struct ApplyEffects {
    std::vector<std::pair<std::uint8_t, effects::Level>> effects;
    float probability{1.0f};
    bool operator==(const ApplyEffects&) const = default;
};
struct RemoveEffects {
    std::vector<std::uint8_t> effects;
    bool operator==(const RemoveEffects&) const = default;
};
struct ClearEffects {
    bool operator==(const ClearEffects&) const = default;
};
struct Teleport {
    float diameter{16.0f};
    bool operator==(const Teleport&) const = default;
};
struct PlaySound {
    std::vector<std::byte> sound;
    bool operator==(const PlaySound&) const = default;
};
using Action = std::variant<ApplyEffects, RemoveEffects, ClearEffects, Teleport, PlaySound>;

// Transient state of one successful protection, addressed by the event
// key. Actions omit failed chance rolls. One landing per teleport action
// distinguishes a failed attempt from a completed move.
struct Protection {
    contracts::Vec3 origin;
    std::vector<Action> actions;
    std::vector<std::optional<contracts::Vec3>> landings;
    std::vector<effects::Effect> prior;
    // Failed collision probes are visible to the affected player. The
    // outer index matches landings. Each trial returns to the prior spot.
    std::vector<std::vector<contracts::Vec3>> rejected{};
    bool operator==(const Protection&) const = default;
};

// Resolved for one use of one stack. Saturation is the amount added.
// Zero nutrition does not mean the food component was absent. Only the
// built-in effects borrow storage, from the static item table.
struct Use {
    bool modified{};
    bool food{};
    std::int32_t nutrition{};
    float saturation{};
    bool always{};
    std::int32_t ticks{};
    std::uint8_t animation{}; // 0 none, 1 eat, 2 drink
    bool particles{};
    std::vector<std::byte> sound; // complete sound holder in the active protocol
    contracts::ItemStack remainder;
    std::span<const Chance> effects;
    Special special{};
    std::vector<Action> actions;
    // The stack's resolved effects run before defaults and explicit actions.
    // An engaged empty group suppresses the legacy callback (e.g. an
    // ominous bottle with its amplifier removed). The chance is always 1.
    std::optional<ApplyEffects> component_effects;
    // Instant potion effects bypass the ordinary timed-effect update.
    // Stew and explicit consume actions keep the latter even for healing.
    bool instant_potion{};
};

[[nodiscard]] inline bool modified(const contracts::ComponentPatch& patch) noexcept {
    // The three consecutive ids are food, consumable and use_remainder.
    if (patch.empty()) return false;
    const auto first = patch.protocol() == 769 ? 21 : patch.protocol() == 772 ? 20 : 0;
    if (!first) return false;
    for (const auto& entry : patch.added())
        if (entry.type >= first && entry.type < first + 3) return true;
    for (auto id : patch.removed())
        if (id >= first && id < first + 3) return true;
    return false;
}

// The consumable an item is, if any.
const Consumable* of(std::uint16_t item);
// The stack-aware path also accounts for effects added to other foods,
// removals of native components and a drink's duration scale in 772.
[[nodiscard]] bool modified(const contracts::ItemStack& stack);
// What an item leaves when consumed, if anything.
std::optional<std::uint16_t> remainder(std::uint16_t item);
// Whether a use of `ticks` makes its sound in a tick that leaves it `left`
// ticks (0: the tick it ends): in a tick that starts with a multiple of 4
// left, once more than a fifth of the use has passed, and in its last
// (client/eat: 7 sounds in 32 ticks, 4 in 16, 8 in 40, one in a use let go
// after 10 ticks and two in one switched away from after 16).
bool use_sound(std::int32_t ticks, std::int32_t left) noexcept;

// The unmodified totem's ordered actions on both supported releases.
[[nodiscard]] std::vector<Action> totem();

} // namespace circuit::gameplay::food
