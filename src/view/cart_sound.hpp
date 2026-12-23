// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include <circuit/contracts/cart_event.hpp>

namespace circuit::view {
inline auto cart_sound(const server::Wire& wire, contracts::Vec3 feet, std::uint64_t seed) {
    // entity.tnt.primed uses the block sound category.
    protocol::Writer holder;
    holder.varint(wire.protocol() == 769 ? 1423 : 1464);
    return wire.consume_sound(holder.bytes(), feet, 1.f, 1.f, static_cast<std::int64_t>(seed),
                              static_cast<server::Wire::SoundCategory>(4));
}
} // namespace circuit::view
