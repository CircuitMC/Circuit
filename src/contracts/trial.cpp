// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/spawner_plan.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <algorithm>

namespace circuit::contracts::trial {
namespace {
bool chance(float x) { return !std::signbit(x) && x <= 1; }

bool spawn(const Spawn& mob) noexcept {
    if (mob.position && (!within_border(*mob.position) || !(mob.position->y >= -4096 && mob.position->y < 4096)))
        return false;
    if (mob.size && (*mob.size < 0 || *mob.size > 126)) return false;
    if (!chance(mob.drop_chance) || (mob.equipment.empty() ? mob.drop_chance != 0 : !valid_storage_id(mob.equipment)))
        return false;
    return mob.id.empty() ? mob == Spawn{} : valid_storage_id(mob.id);
}

template <class T, class F>
bool choices(const std::vector<Entry<T>>& list, F ok) {
    std::uint64_t total{};
    if (list.size() > max_choices) return false;
    for (const auto& row : list) {
        total += row.weight;
        if (!row.weight || total > INT32_MAX || !ok(row.data)) return false;
    }
    return true;
}

template <class T>
bool unique(const std::vector<T>& values) {
    if (values.size() > max_players) return false;
    for (auto i = values.begin(); i != values.end(); ++i)
        if (std::find(values.begin(), i, *i) != i) return false;
    return true;
}

bool profile(const Profile& value) {
    if (const auto* c = std::get_if<Config>(&value)) return valid(*c);
    const auto* id = std::get_if<std::string>(&value);
    return id && valid_storage_id(*id);
}
} // namespace

bool valid(const Spawn& mob) noexcept { return spawn(mob); }

bool valid(const Config& c) noexcept {
    const auto count = [](float value) { return !std::signbit(value) && value <= 65535; };
    return c.range >= 1 && c.range <= 128 && c.interval >= 0 &&
           count(c.total) && count(c.simultaneous) && count(c.total_per_player) && count(c.simultaneous_per_player) &&
           choices(c.potentials, spawn) && choices(c.rewards, valid_storage_id) && valid_storage_id(c.hazards);
}

bool Record::valid(std::int32_t protocol) const noexcept {
    std::size_t budget = 1u << 20;
    const auto stack = [&](const ItemStack& item) {
        if (item.empty() || item.count > max_stack_size) return false;
        const auto& patch = item.components;
        if (patch.empty()) return true;
        if (!protocol) protocol = patch.protocol();
        const auto entries = patch.added().size() + patch.removed().size();
        const auto size = patch.value_bytes() + 8 * entries;
        if (patch.protocol() != protocol || (protocol != 769 && protocol != 772) ||
            size > budget || entries > UINT16_MAX) return false;
        budget -= size;
        return true;
    };
    if (const auto* s = spawner())
        return profile(s->normal) && profile(s->ominous) && s->radius >= 1 && s->radius <= 128 &&
               s->cooldown >= 0 && s->spawned >= 0 && unique(s->players) && unique(s->mobs) &&
               (!s->selected || spawn(*s->selected)) && (s->reward.empty() || valid_storage_id(s->reward)) &&
               choices(s->items, stack);
    if (const auto* v = vault())
        return valid_storage_id(v->loot) && (v->preview.empty() || valid_storage_id(v->preview)) &&
               !std::signbit(v->activation) && v->activation <= v->deactivation && v->deactivation <= 128 &&
               !std::signbit(v->deactivation) && !std::signbit(v->particle_range) && v->particle_range <= 128 &&
               unique(v->rewarded) && unique(v->connected) && v->total >= 0 && v->pending.size() <= max_choices &&
               (v->key == ItemStack{} || stack(v->key)) && (v->display == ItemStack{} || stack(v->display)) &&
               std::ranges::all_of(v->pending, stack);
    return false;
}
} // namespace circuit::contracts::trial

namespace circuit::contracts::cage_plan {
bool Plan::valid() const noexcept {
    const auto candidate = [](const Candidate& c) {
        return !c.creature.id.empty() && trial::valid(c.creature) && (!c.light || c.light->valid());
    };
    return (drawn() ? candidate(current) : current == Candidate{} && !potentials.empty()) && trial::choices(potentials, candidate);
}
} // namespace circuit::contracts::cage_plan
