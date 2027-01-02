// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <circuit/gameplay/vibration.hpp>

namespace circuit::gameplay::vibration {
std::uint8_t output(BlockState state, contracts::Direction toward);
std::uint8_t analog(RuleContext&, BlockPos, BlockState);
void create(RuleContext&, BlockPos, BlockState);
void tick(RuleContext&, BlockPos, BlockState);
void expire(RuleContext&, BlockPos, BlockState);
bool dampens(BlockState);
bool occluded(RuleContext&, BlockPos from, BlockPos to);
void tendrils(RuleContext&, BlockPos sensor, const Signal& signal);
// An entity's move ended standing on the sensor: it hears the step whatever
// else it was about to hear, also from things that are otherwise silent.
void stepped(RuleContext&, BlockPos sensor, const Entity& source, contracts::Vec3 feet);
inline void block(RuleContext& ctx, Event event, BlockPos pos, contracts::PlayerKey source = {}) {
    offer(ctx, {event, {pos.x + .5, pos.y + .5, pos.z + .5}, {source.hi, source.lo}});
}
inline void player_event(RuleContext& ctx, Event event, contracts::Vec3 pos, contracts::PlayerKey source) {
    offer(ctx, {event, pos, {source.hi, source.lo}});
}
// A sneaking player was quiet where a sensor could have heard them. Both
// servers told them for a throw and a landing, not for a step or a block.
void avoided(RuleContext&, contracts::Vec3, contracts::PlayerKey);
// A creature, a stand or a vehicle took harm at `feet`; whether it lived is read from what is left of it.
void harmed(RuleContext&, contracts::EntityId id, contracts::Vec3 feet, contracts::PlayerKey source = {});
// Stands around a wound that comes from no hand: if it took health away, it is heard.
class HarmWatch {
public:
    HarmWatch(RuleContext& ctx, contracts::EntityId id);
    ~HarmWatch();
    HarmWatch(const HarmWatch&) = delete;
    HarmWatch& operator=(const HarmWatch&) = delete;

private:
    RuleContext& ctx_;
    contracts::EntityId id_;
    contracts::Vec3 feet_{};
    std::optional<float> before_;
};
} // namespace circuit::gameplay::vibration
