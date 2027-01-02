// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/village.hpp>
#include <circuit/gameplay/items.hpp>

namespace circuit::gameplay {
namespace {
bool valid_stack(const contracts::ItemStack& s) {
    return !s.empty() && items::valid(s.item) && s.count <= items::max_stack(s) && items::valid_damage(s);
}
// A price is no stack in a slot: librarians ask for two writable books.
bool valid_price(const contracts::ItemStack& s) {
    return !s.empty() && items::valid(s.item) && s.count <= contracts::max_stack_size && items::valid_damage(s);
}
} // namespace

bool VillageState::valid(bool zombie) const noexcept {
    if (!doors.valid() || (zombie && !doors.empty())) return false;
    if ((released_work && !work) || (returning_home && !home) ||
        (gift_delay && (zombie || gift_delay > longest_gift_delay)) ||
        (skipped_jobs && (zombie || work || potential_job || (skipped_jobs != 5 && skipped_jobs != 10)))) return false;
    if (!profile.valid() || inventory.size() > 8 || gossips.size() > 256 ||
        (empty_offers && !profile.offers.empty()) || (empty_gossips && !gossips.empty())) return false;
    for (const auto& offer : profile.offers)
        if (!valid_price(offer.buy) || !valid_stack(offer.sell) ||
            (!offer.second.empty() && !valid_price(offer.second))) return false;
    for (const auto& s : inventory) if (!valid_stack(s)) return false;
    for (std::size_t i = 0; i < gossips.size(); ++i) {
        const auto& g = gossips[i];
        if (g.target == contracts::PlayerKey{} || static_cast<unsigned>(g.type) >= std::size(gossip_types) ||
            g.value <= 0) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (g.target == gossips[j].target && g.type == gossips[j].type) return false;
    }
    unsigned seen = 0;
    bool ended = false;
    for (auto id : attributes) {
        if (!id) { ended = true; continue; }
        if (ended || id > 4 || (seen & (1u << id))) return false;
        seen |= 1u << id;
    }
    if (attack_attribute > 5 || (attack_attribute && !zombie)) return false;
    if (zombie) {
        return curing >= -1 && (curing >= 0 || healer == contracts::PlayerKey{}) && inventory.empty() &&
               !home && !work && !meeting && !potential_job && !last_work && !last_slept && !last_woken &&
               !stock_day && !mate.value && !restock && !decay && !age && !forced_age && !golem_delay && !panic && !breeding &&
               !assignment && !food && !restocks && !promotion && !refusal && !restored_hurt &&
               !can_pick_up && !sleeping;
    }
    if (curing != -1 || healer != contracts::PlayerKey{} || food > 127 || restored_hurt > 10 ||
        (mate.value && !breeding) || restocks > 2 || promotion > 40 || refusal > 40 || (sleeping && !home) || empty_gossips) return false;
    for (const auto* point : {&home, &work, &meeting, &potential_job})
        if (*point && !(**point).valid()) return false;
    return true;
}

bool VillageState::compatible(std::int32_t protocol) const noexcept {
    if (protocol != 769 && protocol != 772) return false;
    if (cooled && protocol == 772) return false;
    const auto compatible = [&](const contracts::ItemStack& s) {
        return s.components.empty() || s.components.protocol() == protocol;
    };
    for (const auto& s : inventory) if (!compatible(s)) return false;
    for (const auto& offer : profile.offers)
        if (!compatible(offer.buy) || !compatible(offer.second) || !compatible(offer.sell)) return false;
    return true;
}

} // namespace circuit::gameplay
