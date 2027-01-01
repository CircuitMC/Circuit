// SPDX-License-Identifier: AGPL-3.0-only
#include "trial_data.hpp"
#include <circuit/gameplay/spawner.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::server {
namespace {
using namespace contracts::trial;
using namespace protocol::nbt;
using contracts::ItemStack;
using gameplay::BlockEntity;
using gameplay::BlockState;
namespace cells = gameplay::trial_cell;

bool shape(const Tag& t, std::initializer_list<std::string_view> keys) {
    return t.type() == TagType::compound &&
        std::ranges::all_of(t.keys(), [&](const auto& k) { return std::ranges::find(keys, k) != keys.end(); });
}

bool resource(const Tag* t, std::string& value) {
    if (!t) return true;
    if (t->type() != TagType::string || t->text().empty()) return false;
    value = t->text();
    if (!value.contains(':')) value.insert(0, "minecraft:");
    return true;
}

template <class T>
bool number(const Tag* t, T& out) {
    if (!t) return true;
    if (t->type() >= TagType::byte_ && t->type() <= TagType::long_) {
        const auto v = t->integer();
        if constexpr (std::integral<T>) {
            if constexpr (std::same_as<T, bool>) {
                if (v != 0 && v != 1) return false;
            } else if (!std::in_range<T>(v)) return false;
        }
        out = static_cast<T>(v);
        return true;
    }
    if (t->type() != TagType::float_ && t->type() != TagType::double_) return false;
    if constexpr (std::integral<T>) return false;
    if (!std::isfinite(t->real()) || std::abs(t->real()) > std::numeric_limits<T>::max()) return false;
    out = static_cast<T>(t->real());
    return true;
}

template <class T>
bool list(const Tag* t, std::vector<T>& dest, TagType type, std::size_t limit, auto read) {
    if (!t) return true;
    if (t->type() != TagType::list || (t->element() != type && !(t->items().empty() && t->element() == TagType::end)) ||
        t->items().size() > limit) return false;
    dest.clear();
    dest.reserve(t->items().size());
    for (const auto& row : t->items())
        if (!read(row, dest.emplace_back())) return false;
    return true;
}

bool identities(const Tag* t, auto& dest) {
    return list(t, dest, TagType::int_array, max_players, [](const Tag& id, auto& uuid) {
        if (id.array().size() != 4) return false;
        const auto part = [&](unsigned n) { return static_cast<std::uint32_t>(id.array()[n]); };
        uuid = {std::uint64_t(part(0)) << 32 | part(1), std::uint64_t(part(2)) << 32 | part(3)};
        return true;
    });
}

bool potential(const Tag& t, Spawn& mob, bool ruled = false) {
    if (!shape(t, {"entity", "equipment", ruled ? "custom_spawn_rules" : "entity"})) return false;
    const auto* body = t.find("entity");
    if (!body || !shape(*body, {"id","Pos","IsBaby","Size","NoAI","NoGravity","PersistenceRequired","Silent"}) ||
        !resource(body->find("id"), mob.id) || !number(body->find("IsBaby"), mob.baby) ||
        !number(body->find("NoAI"), mob.no_ai) || !number(body->find("NoGravity"), mob.no_gravity) ||
        !number(body->find("PersistenceRequired"), mob.persistent) || !number(body->find("Silent"), mob.silent)) return false;
    if (const auto* n = body->find("Size"); n && !number(n, mob.size.emplace())) return false;
    if (const auto* p = body->find("Pos")) {
        auto& pos = mob.position.emplace();
        if (p->type() != TagType::list || p->items().size() != 3 || !number(&p->items()[0], pos.x) ||
            !number(&p->items()[1], pos.y) || !number(&p->items()[2], pos.z)) return false;
    }
    if (const auto* g = t.find("equipment"))
        return shape(*g, {"loot_table", "slot_drop_chances"}) && g->find("loot_table") &&
               resource(g->find("loot_table"), mob.equipment) && number(g->find("slot_drop_chances"), mob.drop_chance);
    return true;
}

bool weights(const Tag* t, auto& dest, auto read) {
    return list(t, dest, TagType::compound, max_choices, [&](const Tag& entry, auto& row) {
        const auto* data = entry.find("data");
        return data && shape(entry, {"weight","data"}) && number(entry.find("weight"), row.weight) && read(*data, row.data);
    });
}

// A level, a pair of them or a compound with both.
bool levels(const Tag* t, std::uint8_t& low, std::uint8_t& high) {
    if (!t) return true;
    if (t->type() == TagType::list)
        return t->items().size() == 2 && number(&t->items()[0], low) && number(&t->items()[1], high);
    if (t->type() == TagType::int_array) {
        if (t->array().size() != 2 || !std::in_range<std::uint8_t>(t->array()[0]) || !std::in_range<std::uint8_t>(t->array()[1])) return false;
        low = static_cast<std::uint8_t>(t->array()[0]);
        high = static_cast<std::uint8_t>(t->array()[1]);
        return true;
    }
    if (t->type() == TagType::compound)
        return shape(*t, {"min_inclusive", "max_inclusive"}) && t->find("min_inclusive") && t->find("max_inclusive") &&
               number(t->find("min_inclusive"), low) && number(t->find("max_inclusive"), high);
    if (!number(t, low)) return false;
    high = low;
    return true;
}

bool candidate(const Tag& t, contracts::cage_plan::Candidate& c) {
    if (!potential(t, c.creature, true)) return false;
    const auto* rules = t.find("custom_spawn_rules");
    if (!rules) return true;
    auto& light = c.light.emplace();
    return shape(*rules, {"block_light_limit", "sky_light_limit"}) &&
           levels(rules->find("block_light_limit"), light.block_min, light.block_max) &&
           levels(rules->find("sky_light_limit"), light.sky_min, light.sky_max);
}

bool config(const Tag& t, Config& c) {
    return shape(t, {"spawn_range","ticks_between_spawn","total_mobs","simultaneous_mobs","total_mobs_added_per_player",
                     "simultaneous_mobs_added_per_player","spawn_potentials","loot_tables_to_eject","items_to_drop_when_ominous"}) &&
           number(t.find("spawn_range"), c.range) && number(t.find("ticks_between_spawn"), c.interval) &&
           number(t.find("total_mobs"), c.total) && number(t.find("simultaneous_mobs"), c.simultaneous) &&
           number(t.find("total_mobs_added_per_player"), c.total_per_player) &&
           number(t.find("simultaneous_mobs_added_per_player"), c.simultaneous_per_player) &&
           weights(t.find("spawn_potentials"), c.potentials, [](const Tag& v, Spawn& mob) { return potential(v, mob); }) &&
           weights(t.find("loot_tables_to_eject"), c.rewards, [](const Tag& v, std::string& id) { return resource(&v, id); }) &&
           resource(t.find("items_to_drop_when_ominous"), c.hazards);
}

bool profile(const Tag* t, Profile& value) {
    if (!t) return true;
    if (t->type() == TagType::string) return resource(t, value.emplace<std::string>());
    return config(*t, value.emplace<Config>());
}

bool read_spawner(const Tag& t, Spawner& s) {
    if (!shape(t, {"x","y","z","id","keepPacked","components","normal_config","ominous_config","spawn_data",
                   "required_player_range","target_cooldown_length","registered_players","current_mobs",
                   "total_mobs_spawned","next_mob_spawns_at","cooldown_ends_at","ejecting_loot_table"})) return false;
    if (const auto* data = t.find("spawn_data"); data && !potential(*data, s.selected.emplace())) return false;
    return profile(t.find("normal_config"), s.normal) && profile(t.find("ominous_config"), s.ominous) &&
           number(t.find("required_player_range"), s.radius) && number(t.find("target_cooldown_length"), s.cooldown) &&
           identities(t.find("registered_players"), s.players) && identities(t.find("current_mobs"), s.mobs) &&
           number(t.find("total_mobs_spawned"), s.spawned) && number(t.find("next_mob_spawns_at"), s.next) &&
           number(t.find("cooldown_ends_at"), s.ends) && resource(t.find("ejecting_loot_table"), s.reward);
}

bool read_vault(const Tag& t, Vault& v, const TrialReadItem& load) {
    if (!shape(t, {"x","y","z","id","keepPacked","components","config","server_data","shared_data"})) return false;
    const auto stack = [&](const Tag& item, ItemStack& result) {
        if (!shape(item, {"id","count","components"})) return false;
        if (load) {
            const auto value = load(item);
            if (!value || value->empty()) return false;
            result = *value;
            return true;
        }
        if (const auto* c = item.find("components"); c && !shape(*c, {})) return false;
        std::string name;
        if (!resource(item.find("id"), name)) return false;
        const auto kind = gameplay::items::by_name(name);
        if (!kind) return false;
        result = {*kind, 1};
        return number(item.find("count"), result.count) && result.count;
    };
    if (const auto* c = t.find("config")) {
        if (!shape(*c, {"loot_table","activation_range","deactivation_range","key_item","override_loot_table_to_display"}) ||
            !resource(c->find("loot_table"), v.loot) || !number(c->find("activation_range"), v.activation) ||
            !number(c->find("deactivation_range"), v.deactivation) ||
            !resource(c->find("override_loot_table_to_display"), v.preview)) return false;
        if (const auto* item = c->find("key_item"); item && !stack(*item, v.key)) return false;
    } else v.key = {gameplay::items::trial_key, 1};
    if (const auto* c = t.find("server_data")) {
        if (!shape(*c, {"state_updating_resumes_at","items_to_eject","total_ejections_needed","rewarded_players"}) ||
            !number(c->find("state_updating_resumes_at"), v.resumes) || !number(c->find("total_ejections_needed"), v.total) ||
            !list(c->find("items_to_eject"), v.pending, TagType::compound, max_choices, stack) ||
            !identities(c->find("rewarded_players"), v.rewarded)) return false;
    }
    if (const auto* c = t.find("shared_data")) {
        if (!shape(*c, {"connected_particles_range","connected_players","display_item"}) ||
            !number(c->find("connected_particles_range"), v.particle_range) ||
            !identities(c->find("connected_players"), v.connected)) return false;
        if (const auto* item = c->find("display_item"); item && !stack(*item, v.display)) return false;
    }
    return true;
}
} // namespace

std::optional<contracts::trial::Config> read_trial_config(const Tag& body) {
    Config out;
    if (!config(body, out) || !contracts::trial::valid(out)) return {};
    return out;
}

// A spawn plan has a loot table for equipment, but no individual
// inventory slots. Leave the table, custom light and weights in place.
// The caller validates the complete device again before accepting it.
std::optional<Tag> without_spawn_gear(const Tag& source, std::vector<std::string>& lost) {
    const auto clean = [&](const Tag& row, const std::string& path) {
        const auto* body = row.find("entity");
        const auto* id = body ? body->find("id") : nullptr;
        if (!id || id->type() != TagType::string) return row;
        auto mob = Tag::compound();
        for (std::size_t i = 0; i < body->keys().size(); ++i) {
            const auto& key = body->keys()[i];
            if (key == "HandItems" || key == "ArmorItems" || key == "SaddleItem" ||
                key == "equipment" || key == "drop_chances" || key == "saddle")
                lost.push_back(path + ".entity." + key + " of " + id->text());
            else mob.set(key, body->items()[i]);
        }
        auto result = row;
        result.set("entity", std::move(mob));
        // The official worlds use a scalar and a pair for the two
        // light ranges. Compare the same limits in the writer's form.
        contracts::cage_plan::Candidate parsed;
        if (result.find("custom_spawn_rules") && candidate(result, parsed) && parsed.light) {
            const auto saved = spawner_candidate(parsed);
            result.set("custom_spawn_rules", *saved.find("custom_spawn_rules"));
        }
        return result;
    };
    const auto choices = [&](Tag& target, const std::string& key, const std::string& prefix = "") {
        const auto* list = target.find(key);
        if (!list || list->type() != TagType::list || list->element() != TagType::compound ||
            list->items().size() > max_choices) return;
        auto kept = Tag::list(TagType::compound);
        for (auto row : list->items()) {
            if (const auto* data = row.find("data"))
                row.set("data", clean(*data, prefix + key + "[" + std::to_string(kept.items().size()) + "].data"));
            kept.push(std::move(row));
        }
        target.set(key, std::move(kept));
    };
    auto result = source;
    for (const auto* key : {"SpawnData", "spawn_data"})
        if (const auto* row = source.find(key)) result.set(key, clean(*row, key));
    choices(result, "SpawnPotentials");
    for (const auto* key : {"normal_config", "ominous_config"}) {
        const auto* profile = source.find(key);
        if (!profile || profile->type() != TagType::compound) continue;
        auto config = *profile;
        // Keep the existing loss paths for the normal profile.
        choices(config, "spawn_potentials", std::string_view(key) == "ominous_config" ? "ominous_config." : "");
        result.set(key, std::move(config));
    }
    if (lost.empty()) return {};
    return result;
}

bool read_spawner_plan(const Tag& t, contracts::PassiveSpawner& cage, contracts::cage_plan::Record& out) {
    contracts::cage_plan::Plan plan;
    if (t.type() != TagType::compound) return false;
    if (const auto* data = t.find("SpawnData"); data && !candidate(*data, plan.current)) return false;
    if (!weights(t.find("SpawnPotentials"), plan.potentials, candidate) || !plan.valid()) return false;
    const auto& target = plan.drawn() ? plan.current : plan.potentials.front().data;
    const auto kind = gameplay::spawner_kind(target.creature.id);
    if (!kind || !gameplay::set_spawner_target(cage, *kind)) return false;
    contracts::cage_plan::Candidate plain;
    plain.creature.id = target.creature.id;
    const bool alone = target == plain && plan.drawn() && (!t.find("SpawnPotentials") ||
        (plan.potentials.size() == 1 && plan.potentials.front().weight == 1 && plan.potentials.front().data == plain));
    out = alone ? contracts::cage_plan::Record{} : contracts::cage_plan::Record(std::move(plan));
    return true;
}

std::optional<BlockEntity> read_trial_cell(const contracts::VersionBundle& bundle, const Tag& body, BlockState state) {
    return read_trial_cell(bundle, body, state, {});
}

std::optional<BlockEntity> read_trial_cell(const contracts::VersionBundle& bundle, const Tag& body, BlockState state,
                                           const TrialReadItem& load) {
    const auto kind = cells::kind(state);
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules || kind == cells::Kind::none ||
        body.type() != TagType::compound) return {};
    const auto* components = body.find("components");
    bool packed{};
    std::string id;
    const bool vault = kind == cells::Kind::vault;
    if (!number(body.find("keepPacked"), packed) || packed || (components && !shape(*components, {})) ||
        !resource(body.find("id"), id) || (!id.empty() && id != (vault ? "minecraft:vault" : "minecraft:trial_spawner"))) return {};
    for (const auto key : {"x","y","z"})
        if (const auto* coord = body.find(key); coord && coord->type() != TagType::int_) return {};
    BlockEntity out{};
    out.kind = state.type();
    if (vault) {
        Vault v;
        if (!read_vault(body, v, load)) return {};
        out.trial = Record(std::move(v));
    } else {
        Spawner s;
        if (!read_spawner(body, s)) return {};
        out.trial = Record(std::move(s));
    }
    if (!out.valid_trial() || !out.bound_protocol(bundle.protocol)) return {};
    return out;
}
} // namespace circuit::server
