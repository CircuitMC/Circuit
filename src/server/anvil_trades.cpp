// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_village.hpp"
#include "enderman_data.hpp"

namespace circuit::server::anvil::village {
using namespace contracts;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using gameplay::Entity;
using gameplay::VillageSite;

namespace {
std::string key(std::string_view name) { return "minecraft:" + std::string(name); }

Tag uuid(PlayerKey p) {
    return Tag::int_array({static_cast<std::int32_t>(p.hi >> 32), static_cast<std::int32_t>(p.hi),
                           static_cast<std::int32_t>(p.lo >> 32), static_cast<std::int32_t>(p.lo)});
}

std::int64_t number(const Tag& parent, std::string_view name, std::int64_t fallback = 0) {
    const auto* value = parent.find(name);
    return value ? value->integer() : fallback;
}

std::optional<Tag> offers(const VillageProfile& profile, const ItemWriter& item) {
    auto recipes = Tag::list(TagType::end);
    for (const auto& offer : profile.offers) {
        auto row = Tag::compound();
        auto buy = item(offer.buy), sell = item(offer.sell);
        if (!buy || !sell) return {};
        row.set("buy", std::move(*buy));
        if (!offer.second.empty()) {
            auto other = item(offer.second);
            if (!other) return {};
            row.set("buyB", std::move(*other));
        }
        row.set("sell", std::move(*sell));
        if (offer.uses) row.set("uses", Tag::int_(offer.uses));
        if (offer.max_uses != 4) row.set("maxUses", Tag::int_(offer.max_uses));
        if (offer.xp != 1) row.set("xp", Tag::int_(offer.xp));
        if (offer.demand) row.set("demand", Tag::int_(offer.demand));
        if (offer.special_price) row.set("specialPrice", Tag::int_(offer.special_price));
        if (offer.price_multiplier) row.set("priceMultiplier", Tag::float_(offer.price_multiplier));
        if (!offer.reward) row.set("rewardExp", Tag::boolean(false));
        recipes.push(std::move(row));
    }
    auto out = Tag::compound();
    out.set("Recipes", std::move(recipes));
    return out;
}

bool read_offers(const Tag& source, VillageProfile& out, const Stacks& stacks) {
    const auto* rows = source.find("Recipes");
    if (!rows || rows->type() != TagType::list || rows->items().size() > max_merchant_offers) return false;
    for (const auto& row : rows->items()) {
        const auto cost = row.find("buy"), result = row.find("sell");
        if (!cost || !result) return false;
        auto buy = stacks.load(*cost), sell = stacks.load(*result);
        if (!buy || !sell) return false;
        auto& offer = out.offers.emplace_back();
        offer.buy = std::move(*buy);
        offer.sell = std::move(*sell);
        if (const auto extra = row.find("buyB")) {
            auto second = stacks.load(*extra);
            if (!second || second->empty()) return false;
            offer.second = std::move(*second);
        }
        offer.uses = static_cast<std::int32_t>(number(row, "uses"));
        offer.max_uses = static_cast<std::int32_t>(number(row, "maxUses", 4));
        offer.xp = static_cast<std::int32_t>(number(row, "xp", 1));
        offer.demand = static_cast<std::int32_t>(number(row, "demand"));
        offer.special_price = static_cast<std::int32_t>(number(row, "specialPrice"));
        offer.reward = number(row, "rewardExp", 1) != 0;
        if (const auto multiplier = row.find("priceMultiplier"))
            offer.price_multiplier = static_cast<float>(multiplier->real());
        if (!offer.valid()) return false;
    }
    return true;
}

Tag brain(const gameplay::VillageState& v) {
    auto memories = Tag::compound();
    const auto add = [&](std::string name, Tag value) {
        memories.set(key(name), Tag::compound()).set("value", std::move(value));
    };
    const auto site = [&](std::string name, const std::optional<VillageSite>& s) {
        if (!s) return;
        const auto [x, y, z] = s->position;
        auto where = Tag::compound();
        where.set("dimension", Tag::string(std::string(dimension_name(s->dimension))));
        where.set("pos", Tag::int_array({x, y, z}));
        add(std::move(name), std::move(where));
    };
    site("home", v.home);
    site("job_site", v.work);
    site("meeting_point", v.meeting);
    site("potential_job_site", v.potential_job);
    if (v.last_work) add("last_worked_at_poi", Tag::long_(*v.last_work));
    if (v.last_slept) add("last_slept", Tag::long_(*v.last_slept));
    if (v.last_woken) add("last_woken", Tag::long_(*v.last_woken));
    if (v.golem_delay) {
        auto& seen = memories.set("minecraft:golem_detected_recently", Tag::compound());
        seen.set("value", Tag::boolean(true));
        seen.set("ttl", Tag::long_(v.golem_delay));
    }
    auto out = Tag::compound();
    out.set("memories", std::move(memories));
    return out;
}

bool read_brain(const Tag& source, gameplay::VillageState& state) {
    const auto memories = source.find("memories");
    if (!memories || memories->type() != TagType::compound || memories->keys().size() > 8) return false;
    const auto site = [&](const Tag& x, std::optional<VillageSite>& s) {
        const auto dim = x.find("dimension"), p = x.find("pos");
        if (!dim || !p || p->type() != TagType::int_array || p->array().size() != 3) return false;
        const auto level = dimension_by_name(dim->text());
        if (!level) return false;
        const auto cell = [&](unsigned i) { return static_cast<std::int32_t>(p->array()[i]); };
        s = VillageSite{*level, {cell(0), cell(1), cell(2)}};
        return s->valid();
    };
    for (const auto& name : memories->keys()) {
        const auto v = memories->find(name)->find("value");
        if (!v) return false;
        if (name == "minecraft:last_worked_at_poi") state.last_work = v->integer();
        else if (name == "minecraft:last_slept") state.last_slept = v->integer();
        else if (name == "minecraft:last_woken") state.last_woken = v->integer();
        else if (name == "minecraft:golem_detected_recently") {
            const auto* ttl = memories->find(name)->find("ttl");
            if (*v != Tag::boolean(true) || !ttl || ttl->type() != TagType::long_ ||
                ttl->integer() <= 0 || !std::in_range<std::uint16_t>(ttl->integer())) return false;
            state.golem_delay = static_cast<std::uint16_t>(ttl->integer());
        } else if (name == "minecraft:home") { if (!site(*v, state.home)) return false; }
        else if (name == "minecraft:job_site") { if (!site(*v, state.work)) return false; }
        else if (name == "minecraft:meeting_point") { if (!site(*v, state.meeting)) return false; }
        else if (name == "minecraft:potential_job_site") { if (!site(*v, state.potential_job)) return false; }
        else return false;
    }
    return true;
}
} // namespace

bool write_profile(Tag& out, const Entity& e, const ItemWriter& item) {
    const auto& v = e.resident();
    const auto& d = v.profile.data;
    const bool infected = e.kind == gameplay::EntityKind::zombie_villager;
    if (!v.valid(infected)) return false;
    if (e.kind == gameplay::EntityKind::wandering_trader) {
        if (v.profile.offers.empty() && !v.empty_offers) return true;
        auto trades = offers(v.profile,item);
        if (!trades) return false;
        out.set("Offers",std::move(*trades));
        return true;
    }
    auto& data = out.set("VillagerData", Tag::compound());
    data.set("type", Tag::string(key(villager_types[std::to_underlying(d.type)])));
    data.set("profession", Tag::string(key(professions[std::to_underlying(d.job)])));
    data.set("level", Tag::int_(d.level));
    out.set("Xp", Tag::int_(d.xp));
    out.set("Brain", brain(v));
    if (!v.profile.offers.empty() || v.empty_offers) {
        auto trades = offers(v.profile, item);
        if (!trades) return false;
        out.set("Offers", std::move(*trades));
    }
    if (!infected || !v.gossips.empty() || v.empty_gossips) {
        auto list = Tag::list(TagType::end);
        for (const auto& gossip : v.gossips) {
            auto& entry = list.push(Tag::compound());
            entry.set("Target", uuid(gossip.target));
            entry.set("Type", Tag::string(std::string(gameplay::gossip_types[std::to_underlying(gossip.type)])));
            entry.set("Value", Tag::int_(gossip.value));
        }
        out.set("Gossips", std::move(list));
    }
    if (infected) {
        const auto& z = e.zombie();
        out.set("IsBaby", Tag::boolean(z.baby));
        out.set("CanBreakDoors", Tag::boolean(z.can_break_doors));
        out.set("InWaterTime", Tag::int_(z.in_water_time));
        out.set("DrownedConversionTime", Tag::int_(z.conversion_time));
        out.set("ConversionTime", Tag::int_(v.curing));
        if (v.healer != PlayerKey{}) out.set("ConversionPlayer", uuid(v.healer));
        return true;
    }
    out.set("Age", Tag::int_(v.age));
    out.set("ForcedAge", Tag::int_(v.forced_age));
    out.set("FoodLevel", Tag::byte(static_cast<std::int8_t>(v.food)));
    out.set("LastRestock", Tag::long_(v.restock));
    out.set("RestocksToday", Tag::int_(v.restocks));
    out.set("LastGossipDecay", Tag::long_(v.decay));
    auto inventory = Tag::list(TagType::end);
    for (const auto& value : v.inventory) {
        auto stack = item(value);
        if (!stack) return false;
        inventory.push(std::move(*stack));
    }
    out.set("Inventory", std::move(inventory));
    return true;
}

bool read_profile(const Tag& source, Entity& e, const Stacks& stacks) {
    auto& v = e.edit_resident();
    const bool infected = e.kind == gameplay::EntityKind::zombie_villager;
    if (e.kind == gameplay::EntityKind::wandering_trader) {
        if (const auto* stock = source.find("Offers")) {
            if (stock->type() != TagType::compound || !read_offers(*stock,v.profile,stacks)) return false;
            v.empty_offers = v.profile.offers.empty();
        }
        return v.valid(false);
    }
    const auto data = source.find("VillagerData"), memories = source.find("Brain");
    if (!data || !memories || !read_brain(*memories, v) || !data->find("profession") || !data->find("type")) return false;
    const auto job = profession(data->find("profession")->text());
    const auto type = villager_type(data->find("type")->text());
    if (!job || !type) return false;
    v.profile.data = {*type, *job, static_cast<std::uint8_t>(number(*data, "level")),
                      static_cast<std::int32_t>(number(source, "Xp"))};
    if (const auto trades = source.find("Offers")) {
        if (!read_offers(*trades, v.profile, stacks)) return false;
        v.empty_offers = v.profile.offers.empty();
    }
    if (const auto list = source.find("Gossips")) {
        if (list->type() != TagType::list || list->items().size() > 256) return false;
        v.empty_gossips = infected && list->items().empty();
        for (const auto& row : list->items()) {
            if (!row.find("Target") || !row.find("Type")) return false;
            const auto target = enderman_data::angry_at(*row.find("Target"));
            const auto type = villager_key<gameplay::GossipType>(row.find("Type")->text(), gameplay::gossip_types);
            if (!target || !type) return false;
            v.gossips.push_back({*target, *type, static_cast<std::int32_t>(number(row, "Value"))});
        }
    }
    if (infected) {
        auto& z = e.zombie();
        z.baby = number(source, "IsBaby");
        z.can_break_doors = number(source, "CanBreakDoors");
        z.in_water_time = static_cast<std::int32_t>(number(source, "InWaterTime"));
        z.conversion_time = static_cast<std::int32_t>(number(source, "DrownedConversionTime"));
        v.curing = static_cast<std::int32_t>(number(source, "ConversionTime"));
        if (const auto healer = source.find("ConversionPlayer")) {
            const auto player = enderman_data::angry_at(*healer);
            if (!player) return false;
            v.healer = *player;
        }
    } else {
        v.age = static_cast<std::int32_t>(number(source, "Age"));
        v.forced_age = static_cast<std::int32_t>(number(source, "ForcedAge"));
        v.food = static_cast<std::uint8_t>(number(source, "FoodLevel"));
        v.restock = number(source, "LastRestock");
        v.restocks = static_cast<std::uint8_t>(number(source, "RestocksToday"));
        v.decay = number(source, "LastGossipDecay");
        v.sleeping = source.find("SleepingX") || source.find("sleeping_pos");
        const auto inventory = source.find("Inventory");
        if (!inventory || inventory->type() != TagType::list || inventory->items().size() > 8) return false;
        for (const auto& entry : inventory->items()) {
            auto value = stacks.load(entry);
            if (!value || value->empty()) return false;
            v.inventory.push_back(std::move(*value));
        }
    }
    return v.valid(infected);
}
} // namespace circuit::server::anvil::village
