// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_fight.hpp"
#include <bit>

namespace circuit::server::anvil {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

std::expected<std::optional<gameplay::EndFight>, std::string>
read_end_fight(const Tag& tag, std::uint64_t seed) {
    if (tag.type() != TagType::compound) return std::unexpected("level.dat: invalid DragonFight");
    auto state = gameplay::EndFight::initial(std::bit_cast<std::int64_t>(seed));
    const auto& keys = tag.keys();
    for (auto it = keys.begin(); it != keys.end(); ++it) {
        const auto& key = *it;
        if (std::find(keys.begin(), it, key) != it)
            return std::unexpected("level.dat: duplicate DragonFight." + key);
        const auto& item = *tag.find(key);
        if (key == "Gateways") {
            // 1.21.4 saves an array and 1.21.8 a list.
            std::vector<std::int64_t> slots;
            if (item.type() == TagType::int_array) slots.assign(item.array().begin(), item.array().end());
            else if (item.type() == TagType::list && (item.element() == TagType::int_ || item.items().empty()))
                for (const auto& entry : item.items()) slots.push_back(entry.integer());
            else return std::unexpected("level.dat: invalid DragonFight.Gateways");
            if (slots.size() > 20) return std::unexpected("level.dat: invalid DragonFight.Gateways");
            state.gateways.clear();
            for (auto slot : slots) {
                if (slot < 0 || slot >= 20) return std::unexpected("level.dat: invalid DragonFight gateway index");
                state.gateways.push_back(static_cast<std::uint8_t>(slot));
            }
        } else if (key == "Dragon") {
            if (item.type() != TagType::int_array || item.array().size() != 4)
                return std::unexpected("level.dat: invalid DragonFight.Dragon");
            const auto half = [&](int n) {
                return (std::uint64_t(std::uint32_t(item.array()[n])) << 32) | std::uint32_t(item.array()[n + 1]);
            };
            state.dragon = entity::Uuid{half(0), half(2)};
        } else if (key == "ExitPortalLocation") {
            if (item.type() != TagType::int_array || item.array().size() != 3)
                return std::unexpected("level.dat: invalid DragonFight.ExitPortalLocation");
            const auto& p = item.array();
            state.portal = contracts::BlockPos{std::int32_t(p[0]), std::int32_t(p[1]), std::int32_t(p[2])};
        } else {
            auto* flag = key == "NeedsStateScanning" ? &state.needs_scan :
                         key == "DragonKilled" ? &state.killed :
                         key == "PreviouslyKilled" ? &state.previously_killed :
                         key == "IsRespawning" ? &state.find_crystals : nullptr;
            if (!flag || item.type() != TagType::byte_ || item.integer() < 0 || item.integer() > 1)
                return std::unexpected("level.dat: unsupported DragonFight." + key);
            *flag = item.integer() != 0;
        }
    }
    if (!state.valid()) return std::unexpected("level.dat: inconsistent DragonFight");
    if (!tag.find("Gateways") && state.needs_scan && !state.killed && !state.previously_killed &&
        !state.dragon && !state.portal) return std::nullopt;
    return state;
}

Tag save_end_fight(const std::optional<gameplay::EndFight>& state, bool modern) {
    auto tag = Tag::compound();
    tag.set("NeedsStateScanning", Tag::boolean(!state || state->needs_scan));
    tag.set("DragonKilled", Tag::boolean(state && state->killed));
    tag.set("PreviouslyKilled", Tag::boolean(state && state->previously_killed));
    if (!state) return tag;
    if (state->dragon) {
        const auto word = [](std::uint64_t half) {
            return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(half));
        };
        const auto [hi, lo] = *state->dragon;
        tag.set("Dragon", Tag::int_array({word(hi >> 32), word(hi), word(lo >> 32), word(lo)}));
    }
    if (state->portal) {
        const auto p = *state->portal;
        tag.set("ExitPortalLocation", Tag::int_array({p.x, p.y, p.z}));
    }
    if (modern) {
        auto slots = Tag::list(TagType::end);
        for (const auto slot : state->gateways) slots.push(Tag::int_(slot));
        tag.set("Gateways", std::move(slots));
    } else tag.set("Gateways", Tag::int_array({state->gateways.begin(), state->gateways.end()}));
    // Vanilla has no slot for the native tick cursor or per-crystal identity.
    if (state->summoning()) tag.set("IsRespawning", Tag::boolean(true));
    return tag;
}
} // namespace circuit::server::anvil
