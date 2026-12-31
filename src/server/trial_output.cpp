// SPDX-License-Identifier: AGPL-3.0-only
#include "trial_data.hpp"
#include <circuit/gameplay/trial_cell.hpp>

namespace circuit::server {
namespace {
using namespace contracts::trial;
using namespace protocol::nbt;

Tag ids(const auto& keys) {
    auto out = Tag::list(TagType::int_array);
    for (const auto& [hi, lo] : keys)
        out.push(Tag::int_array({std::int32_t(hi >> 32), std::int32_t(hi),
                                 std::int32_t(lo >> 32), std::int32_t(lo)}));
    return out;
}

Tag mob_data(const Spawn& mob) {
    auto t = Tag::compound();
    auto entity = Tag::compound();
    if (!mob.id.empty()) entity.set("id", Tag::string(mob.id));
    if (mob.baby) entity.set("IsBaby", Tag::boolean(true));
    if (mob.no_ai) entity.set("NoAI", Tag::boolean(true));
    if (mob.no_gravity) entity.set("NoGravity", Tag::boolean(true));
    if (mob.persistent) entity.set("PersistenceRequired", Tag::boolean(true));
    if (mob.silent) entity.set("Silent", Tag::boolean(true));
    if (mob.size) entity.set("Size", Tag::int_(*mob.size));
    if (mob.position) {
        auto pos = Tag::list(TagType::double_);
        for (const auto v : {mob.position->x, mob.position->y, mob.position->z}) pos.push(Tag::double_(v));
        entity.set("Pos", std::move(pos));
    }
    t.set("entity", std::move(entity));
    if (!mob.equipment.empty()) {
        auto gear = Tag::compound();
        gear.set("loot_table", Tag::string(mob.equipment));
        gear.set("slot_drop_chances", Tag::float_(mob.drop_chance));
        t.set("equipment", std::move(gear));
    }
    return t;
}

Tag weighted(const auto& list, auto save) {
    auto out = Tag::list(TagType::compound);
    for (const auto& row : list) {
        auto item = Tag::compound();
        item.set("data", save(row.data));
        item.set("weight", Tag::int_(static_cast<std::int32_t>(row.weight)));
        out.push(std::move(item));
    }
    return out;
}

void profile(Tag& tag, const std::string& key, const Profile& v) {
    if (const auto* name = std::get_if<std::string>(&v)) {
        tag.set(key, Tag::string(*name));
        return;
    }
    static const Config defaults{};
    const auto& c = std::get<Config>(v);
    if (c == defaults) return;
    auto out = Tag::compound();
    if (c.range != defaults.range) out.set("spawn_range", Tag::int_(c.range));
    if (c.interval != defaults.interval) out.set("ticks_between_spawn", Tag::int_(c.interval));
    if (c.total != defaults.total) out.set("total_mobs", Tag::float_(c.total));
    if (c.simultaneous != defaults.simultaneous) out.set("simultaneous_mobs", Tag::float_(c.simultaneous));
    if (c.total_per_player != defaults.total_per_player) out.set("total_mobs_added_per_player", Tag::float_(c.total_per_player));
    if (c.simultaneous_per_player != defaults.simultaneous_per_player)
        out.set("simultaneous_mobs_added_per_player", Tag::float_(c.simultaneous_per_player));
    if (!c.potentials.empty()) out.set("spawn_potentials", weighted(c.potentials, mob_data));
    if (c.rewards != defaults.rewards) out.set("loot_tables_to_eject", weighted(c.rewards, Tag::string));
    if (c.hazards != defaults.hazards) out.set("items_to_drop_when_ominous", Tag::string(c.hazards));
    tag.set(key, std::move(out));
}

bool cage(Tag& out, const Spawner& s, bool client, bool active) {
    if (s.next > INT64_MAX || s.ends > INT64_MAX) return false;
    if (client ? active : s.next != 0)
        out.set("next_mob_spawns_at", Tag::long_(static_cast<std::int64_t>(s.next)));
    if (s.selected) out.set("spawn_data", mob_data(*s.selected));
    if (client) return true;
    profile(out, "normal_config", s.normal);
    profile(out, "ominous_config", s.ominous);
    if (s.radius != 14) out.set("required_player_range", Tag::int_(s.radius));
    if (s.cooldown != 36000) out.set("target_cooldown_length", Tag::int_(s.cooldown));
    if (!s.players.empty()) out.set("registered_players", ids(s.players));
    if (!s.mobs.empty()) out.set("current_mobs", ids(s.mobs));
    if (s.spawned) out.set("total_mobs_spawned", Tag::int_(s.spawned));
    if (!s.reward.empty()) out.set("ejecting_loot_table", Tag::string(s.reward));
    if (s.ends) out.set("cooldown_ends_at", Tag::long_(static_cast<std::int64_t>(s.ends)));
    return true;
}

bool vault_data(Tag& out, const Vault& v, bool client, const TrialWriteItem& save) {
    const auto stack = [&](const contracts::ItemStack& s) -> std::optional<Tag> {
        if (save) return save(s);
        if (s.damage || !s.components.empty() || !gameplay::items::valid(s.item)) return {};
        auto item = Tag::compound();
        item.set("count", Tag::int_(s.count));
        item.set("id", Tag::string(std::string(gameplay::items::info(s.item)->name)));
        return item;
    };
    auto shared = Tag::compound();
    if (!v.display.empty()) {
        auto item = stack(v.display);
        if (!item) return false;
        shared.set("display_item", std::move(*item));
    }
    if (!v.connected.empty()) shared.set("connected_players", ids(v.connected));
    if (v.particle_range != 4.5) shared.set("connected_particles_range", Tag::double_(v.particle_range));
    out.set("shared_data", std::move(shared));
    if (client) return true;
    auto data = Tag::compound();
    if (v.resumes > INT64_MAX) return false;
    if (v.resumes) data.set("state_updating_resumes_at", Tag::long_(static_cast<std::int64_t>(v.resumes)));
    if (!v.pending.empty()) {
        auto next = Tag::list(TagType::compound);
        for (const auto& piece : v.pending) {
            auto item = stack(piece);
            if (!item) return false;
            next.push(std::move(*item));
        }
        data.set("items_to_eject", std::move(next));
    }
    if (v.total) data.set("total_ejections_needed", Tag::int_(v.total));
    if (!v.rewarded.empty()) data.set("rewarded_players", ids(v.rewarded));
    out.set("server_data", std::move(data));
    auto cfg = Tag::compound();
    static const Vault defaults{};
    if (v.loot != defaults.loot) cfg.set("loot_table", Tag::string(v.loot));
    if (v.activation != defaults.activation) cfg.set("activation_range", Tag::double_(v.activation));
    if (v.deactivation != defaults.deactivation) cfg.set("deactivation_range", Tag::double_(v.deactivation));
    if (!v.key.empty()) {
        auto item = stack(v.key);
        if (!item) return false;
        cfg.set("key_item", std::move(*item));
    }
    if (!v.preview.empty()) cfg.set("override_loot_table_to_display", Tag::string(v.preview));
    out.set("config", std::move(cfg));
    return true;
}
} // namespace

Tag spawner_candidate(const contracts::cage_plan::Candidate& c, int save_protocol) {
    auto t = mob_data(c.creature);
    if (!c.light) return t;
    // Both official servers leave out a limit that admits every level.
    auto& rules = t.set("custom_spawn_rules", Tag::compound());
    const auto limit = [&](const char* key, int low, int high) {
        if (!low && high == 15) return;
        // The cage at (5, -60, 13) in the official worlds has one
        // constant and one pair. The pair changed type in 1.21.8.
        if (save_protocol) {
            if (low == high) rules.set(key, Tag::int_(low));
            else if (save_protocol == 769) rules.set(key, Tag::int_array({low, high}));
            else {
                auto& range = rules.set(key, Tag::list(TagType::int_));
                range.push(Tag::int_(low));
                range.push(Tag::int_(high));
            }
            return;
        }
        auto range = Tag::compound();
        range.set("min_inclusive", Tag::int_(low));
        range.set("max_inclusive", Tag::int_(high));
        rules.set(key, std::move(range));
    };
    limit("block_light_limit", c.light->block_min, c.light->block_max);
    limit("sky_light_limit", c.light->sky_min, c.light->sky_max);
    return t;
}

std::optional<Tag> save_trial_cell(const Record& value, const TrialWriteItem& save) {
    if (!value || !value.valid()) return {};
    auto out = Tag::compound();
    if (const auto* spawner = value.spawner()) {
        if (!cage(out, *spawner, false, false)) return {};
    } else if (!vault_data(out, *value.vault(), false, save)) return {};
    return out;
}

std::optional<Tag> write_trial_cell(const Record& value, gameplay::BlockState state, bool client,
                                    const TrialWriteItem& save) {
    namespace cells = gameplay::trial_cell;
    if (!value || !cells::matches(state, value)) return {};
    if (!client) return save_trial_cell(value, save);
    if (!value.valid()) return {};
    auto out = Tag::compound();
    if (const auto* spawner = value.spawner()) {
        if (!cage(out, *spawner, client, cells::read(state).phase == cells::Phase::active)) return {};
    } else if (!vault_data(out, *value.vault(), client, save)) return {};
    return out;
}
} // namespace circuit::server
