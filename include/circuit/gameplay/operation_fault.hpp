// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>

namespace circuit::gameplay {
// Why a world operation refused, as reported in OperationReply::fault. The
// numbers that go with a code follow it. These values never reach a log or
// a checkpoint, so they may change between builds.
enum class OperationFault : std::uint8_t {
    none,
    missing,            // a target disappeared before the command ran
    unsupported,        // the target exists, but Circuit has no rule for it
    full,               // a documented Circuit limit
    unchanged,          // no target changed
    already_riding,
    ride_loop,
    ride_player,
    ride_dimension,
    not_riding,
    invulnerable,
    enchant_entity,     // no hands
    enchant_empty,      // nothing held
    enchant_item,       // the held item cannot take it
    unloaded,
    outside,
    overlap,
    too_big,            // limit, requested volume
    spread_height,      // requested, lowest
    spread_failed,      // groups, x, z, attempted distance
    same_tick,
    uuid,               // the summoned one belongs to another entity
    attribute_entity,   // no attributes at all
    attribute_none,     // not this attribute
    modifier_present,
    modifier_none,
};
} // namespace circuit::gameplay
