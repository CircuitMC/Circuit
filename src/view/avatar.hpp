// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include "item_cooldown.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/player.hpp>
#include <bitset>
#include <map>
#include <memory>
#include <set>
#include <circuit/net/link.hpp>

namespace circuit::view {

// Per connection. The simulation owns durable state. This remembers only
// the last presentation, controls held across input batches and uses
// awaiting their command verdict.
struct AvatarView {
    static AvatarView& of(std::shared_ptr<AvatarView>& view) {
        if (!view) view = std::make_shared<AvatarView>();
        return *view;
    }
    struct Use {
        contracts::ItemStack stack;
        std::uint8_t slot;
        std::int32_t ticks, left;
        bool shield, with_components{};
        std::optional<std::uint64_t> admission{};
        [[nodiscard]] bool instrument() const noexcept {
            return stack.item == gameplay::items::spyglass || stack.item == gameplay::items::goat_horn;
        }
    };
    std::vector<contracts::PlayerEffect> effect_commands;
    std::vector<protocol::Bytes> effect_feedback, kill_feedback, beacon_sounds;
    std::optional<Use> use;
    std::optional<contracts::Vec3> spawn;
    std::optional<contracts::Tick> swing;
    std::optional<std::uint8_t> released;
    std::optional<std::uint64_t> attack_admission;
    std::map<std::uint64_t, std::vector<std::uint8_t>> swings;
    std::optional<std::size_t> effects_before_attack;
    std::vector<protocol::Bytes> after_attack;
    bool lifted{}, burning{}, sneak_submitted{};
    [[nodiscard]] bool needs_sneak(bool sneaking, bool spectator) const {
        return sneaking && !spectator && !sneak_submitted && !respawning && previous && !previous->living.dead;
    }
    std::optional<float> completion_health;
    std::optional<protocol::Bytes> respawn_attributes;
    std::int32_t forced_pose{};
    double impact_y{-0.0784};
    std::vector<std::pair<std::uint8_t, server::WireStack>> changed_equipment, pending_wear;
    bool swapped{};
    // Keep only the changing slots until an admitted use is resolved.
    // Component bytes belong to the known stacks, never to a trace fingerprint.
    struct EquipmentUse {
        struct Change {
            std::uint8_t slot;
            contracts::ItemStack before, after;
        };
        std::vector<Change> changes;
        std::uint8_t target{};
        bool full{}, overflow{}, confirmed{};

        [[nodiscard]] const auto& worn() const { return changes.at(full ? 1 : 0).after; }
        [[nodiscard]] bool matches(std::span<const contracts::TraceRecord> group, contracts::PlayerKey owner) const {
            if (group.size() <= changes.size()) return false;
            auto key = group.front().key;
            for (std::size_t i = 0; i < changes.size(); ++i) {
                const auto& change = changes[i];
                const auto& e = group[i + 1];
                ++key.seq;
                if (e.kind != contracts::TraceKind::player_slot_changed || e.key != key ||
                    e.dimension != group.front().dimension || e.a != owner.hi || e.b != owner.lo ||
                    e.c != ((std::uint64_t{change.slot} << 48) | contracts::pack_stack(change.after))) return false;
            }
            return true;
        }
    };
    std::map<std::uint64_t, EquipmentUse> equipment_uses;

    using EffectMask = std::bitset<gameplay::effects::count>;
    EffectMask splash_shown;
    struct TickEvents {
        struct Injury {
            std::uint64_t flags;
            contracts::BlockPos cell;
            bool cauldron{};
        };
        std::vector<Injury> injuries;
        std::bitset<contracts::player_slots> placed;
        EffectMask splash;
        std::uint16_t ordered_breaks{}; // Hotbar or offhand breaks published by the action.
        bool attacked{}, lethal{}, wear{}, emptied{}, hand_swap{}, sprint_hit{}, relocated{}, pearled{};
        bool extinguish_feedback{};
    } events;
    bool returning{}, hold_health{}, pending_death{};
    std::uint8_t dead_ticks{}, worn_slots{};
    std::int32_t charge{};
    std::int32_t shield_wait{}, fruit_wait{}; // Legacy player rules.
    ItemCooldowns cooldowns;
    std::optional<ItemCooldown> fruit_cooldown;
    [[nodiscard]] bool cooling(const contracts::ItemStack& stack) const {
        return cooldowns.blocks(stack) || (fruit_cooldown && fruit_cooldown->ticks > 0 &&
                                            fruit_cooldown->group == ItemCooldown::key(stack));
    }
    bool instrument_dirty{};
    void cancel_instrument() {
        released = use->slot == contracts::offhand_slot ? 2 : 0;
        instrument_dirty = true;
        use.reset();
    }
    bool flying{};
    struct Flight {
        // Applied client moves between simulation publications.
        std::optional<contracts::Vec3> last;
        std::optional<contracts::Tick> grounded_teleport;
        std::uint64_t ignore_before{};
        bool hovering{};
        std::uint8_t ticks{};
    } flight;
    bool played_use{}, respawning{};
    std::optional<contracts::Tick> waiting_for_spawn;
    std::optional<std::pair<contracts::Vec3, contracts::Vec3>> fruit;
    std::optional<contracts::Vec3> fruit_origin;
    std::vector<gameplay::attributes::Instance> changed, next_attributes;
    // Respawn metadata follows the position and command tree. Environmental
    // impacts publish their velocity with the following metadata update.
    std::vector<protocol::Bytes> respawn_data;
    bool repeat_particles{}, hurt_velocity{}, next_velocity{}, pearl_velocity{}, fresh{}, new_body{};
    // Combat uses player turns even while the world is frozen. The first
    // wound starts the duration and subsequent damage renews only the timeout.
    struct Combat {
        std::optional<std::int32_t> elapsed;
        std::uint16_t quiet{};
        std::uint8_t phase{};
        bool hurt(bool living_source) {
            quiet = 0;
            if (elapsed || !living_source) return false;
            elapsed = 0;
            return true;
        }
        std::optional<std::int32_t> finish() {
            const auto result = elapsed;
            elapsed.reset();
            return result;
        }
        std::optional<std::int32_t> advance() {
            const bool check = phase == 0;
            if (++phase == 20) phase = 0;
            if (!elapsed) return {};
            if (*elapsed < INT32_MAX) ++*elapsed;
            if (++quiet > 300 && check) return finish();
            return {};
        }
    } combat;
    bool arrow_hit{}, other_hit{};
    [[nodiscard]] bool pending_hit() const noexcept { return arrow_hit || other_hit; }
    std::uint16_t arrow_delay{};
    // Choose the interval once when a countdown starts. The next one
    // uses the number still embedded after removal. Saturate before the
    // multiplication to keep even the largest count within one turn.
    static constexpr std::uint16_t arrow_lifetime(std::int32_t count) noexcept {
        if (count <= 1) return 580;
        return count >= 30 ? 1 : static_cast<std::uint16_t>(600 - 20 * count);
    }
    contracts::Vec3 told_velocity{};
    std::optional<contracts::Vec3> impulse;
    std::set<net::ConnId> observed;
    std::set<gameplay::attributes::Attribute> known;
    std::optional<gameplay::PlayerAvatar> previous;
    gameplay::player::Attributes attributes{};
    std::array<contracts::ItemStack, gameplay::equipment::slot_count> equipment{};
    server::Wire::PlayerData data{};
};

} // namespace circuit::view
