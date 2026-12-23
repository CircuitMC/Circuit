// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/copper_bulb.hpp>
#include "internal.hpp"
#include <array>
#include <stdexcept>

namespace circuit::gameplay::bulb {
namespace {
struct State {
    bool lit{}, powered{};
    unsigned key() const { return unsigned(lit) * 2 + unsigned(powered); }
};

struct Bulbs {
    std::uint32_t first{};
    std::array<State, 32> bits{};
    std::array<std::array<BlockState, 4>, 8> values{};

    Bulbs() {
        const auto release = registry::releases().front();
        first = registry::block(registry::find_block(release, "copper_bulb").value()).first_state;
        // The two protocols share internal state ids. Read the two booleans
        // from the registry instead of assuming a wire order for either one.
        for (unsigned i = 0; i < bits.size(); ++i) {
            const auto id = registry::block_of(first + i).value();
            const auto info = registry::block(id);
            if (!info.name.ends_with("copper_bulb") || info.first_state != first + 4 * (i / 4) ||
                info.state_count != 4)
                throw std::logic_error("unexpected copper bulb layout");
            for (const auto& [key, value] : registry::properties(first + i)) {
                if (key == "lit") bits[i].lit = value == "true";
                else if (key == "powered") bits[i].powered = value == "true";
            }
            auto& entry = values[i / 4][bits[i].key()];
            if (!entry.is_air()) throw std::logic_error("duplicate copper bulb state");
            entry = BlockState::registered(first + i);
        }
    }
    unsigned index(BlockState s) const { return s.registry_state() - first; }
    State read(BlockState s) const { return bits[index(s)]; }
};

const Bulbs& bulbs() {
    static const Bulbs result;
    return result;
}
} // namespace

bool present(BlockState s) {
    return s.is(BlockType::other) && bulbs().index(s) < bulbs().bits.size();
}

std::optional<std::uint8_t> signal(BlockState s) {
    if (!present(s)) return {};
    return bulbs().read(s).lit ? 15 : 0;
}

bool rising(BlockState from, BlockState to, bool lit) {
    if (!present(from) || !present(to) || !same_block(from, to)) return false;
    const auto a = bulbs().read(from), b = bulbs().read(to);
    return !a.powered && b.powered && a.lit != b.lit && b.lit == lit;
}

void update(RuleContext& ctx, contracts::BlockPos pos, BlockState s) {
    if (!present(s)) return;
    auto next = bulbs().read(s);
    const bool powered = detail::has_neighbor_signal(ctx, pos);
    if (powered == next.powered) return;
    next.powered = powered;
    if (powered) {
        next.lit = !next.lit;
        ctx.record(contracts::TraceKind::copper_bulb_sound, pos, next.lit);
    }
    // Losing power also pulses an observer. Only a toggle changes the
    // analog output. The lamp does not energize adjacent dust.
    detail::set_block_quiet(ctx, pos, bulbs().values[bulbs().index(s) / 4][next.key()]);
    if (powered) detail::container_changed(ctx, pos);
}
} // namespace circuit::gameplay::bulb
