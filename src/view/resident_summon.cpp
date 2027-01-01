// SPDX-License-Identifier: AGPL-3.0-only
#include "resident_summon.hpp"
#include "mob_summon.hpp"
#include "../server/nested_argument.hpp"
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <cmath>
#include <utility>

namespace circuit::view {
namespace {
using namespace contracts;
using mob_summon::Tag;
using mob_summon::TagType;
using Reader = server::nested_argument::Components;

bool number(const Tag& t, auto& out) {
    if (t.type() < TagType::byte_ || t.type() > TagType::long_) return false;
    using T = std::remove_reference_t<decltype(out)>;
    if (!std::in_range<T>(t.integer())) return false;
    out = static_cast<T>(t.integer());
    return true;
}

bool key(const Tag& t, PlayerKey& id) {
    if (t.type() != TagType::int_array || t.array().size() != 4) return false;
    const auto word = [&](unsigned i) {
        return std::uint64_t(static_cast<std::uint32_t>(t.array()[i])) << 32 |
               static_cast<std::uint32_t>(t.array()[i+1]);
    };
    id = {word(0), word(2)};
    return id != PlayerKey{};
}

bool each(const Tag& tag, auto&& field) {
    if (tag.type() != TagType::compound) return false;
    for (std::size_t i = 0; i < tag.keys().size(); ++i)
        if (!field(std::string_view(tag.keys()[i]), tag.items()[i])) return false;
    return true;
}

bool profile(const Tag& t, VillagerData& data) {
    return each(t, [&](std::string_view k, const Tag& v) {
        if (k == "level") return number(v, data.level);
        if (v.type() != TagType::string) return false;
        if (k == "profession") {
            const auto job = profession(v.text());
            if (job) data.job = *job;
            return job.has_value();
        }
        if (k != "type") return false;
        const auto type = villager_type(v.text());
        if (type) data.type = *type;
        return type.has_value();
    }) && data.valid();
}

bool offers(const Tag& t, SpawnResident& request, Reader& reader) {
    const auto* list = t.find("Recipes");
    if (!list || t.keys().size() != 1 || list->type() != TagType::list ||
        list->items().size() > max_merchant_offers) return false;
    request.empty_offers = list->items().empty();
    for (const auto& entry : list->items()) {
        auto& o = request.profile.offers.emplace_back();
        if (!each(entry, [&](std::string_view k, const Tag& v) {
            if (k == "uses") return number(v, o.uses);
            if (k == "maxUses") return number(v, o.max_uses);
            if (k == "xp") return number(v, o.xp);
            if (k == "demand") return number(v, o.demand);
            if (k == "specialPrice") return number(v, o.special_price);
            if (k == "rewardExp") return mob_summon::flag(v, o.reward);
            if (k == "priceMultiplier") return mob_summon::number(v, o.price_multiplier, 0x1.fffffep127f);
            if (k != "buy" && k != "sell" && k != "buyB") return false;
            const auto stack = reader.stack(v);
            if (!stack) return false;
            (k == "buy" ? o.buy : k == "sell" ? o.sell : o.second) = *stack;
            return true;
        }) || !o.valid()) return false;
    }
    return true;
}

bool gossip(const Tag& t, ResidentHistory& h) {
    if (t.type() != TagType::list || t.items().size() > 256) return false;
    for (const auto& entry : t.items()) {
        auto& g = h.gossips.emplace_back();
        if (!each(entry, [&](std::string_view k, const Tag& v) {
            if (k == "Value") return number(v, g.value);
            if (k == "Target") return key(v, g.target);
            if (k != "Type" || v.type() != TagType::string) return false;
            const auto kind = villager_key<GossipType>(v.text(), gossip_types);
            if (kind) g.type = *kind;
            return kind.has_value();
        }) || entry.keys().size() != 3) return false;
    }
    return true;
}

bool memories(const Tag& t, ResidentHistory& h) {
    const auto* data = t.find("memories");
    if (!data || t.keys().size() != 1) return false;
    return each(*data, [&](std::string_view k, const Tag& wrapper) {
        if (k.starts_with("minecraft:")) k.remove_prefix(10);
        const auto* v = wrapper.find("value");
        if (!v || wrapper.keys().size() != 1) return false;
        if (k == "last_slept") return number(*v, h.last_slept.emplace());
        if (k == "last_woken") return number(*v, h.last_woken.emplace());
        if (k == "last_worked_at_poi") return number(*v, h.last_work.emplace());
        auto* field = k == "home" ? &h.home : k == "job_site" ? &h.work :
            k == "meeting_point" ? &h.meeting : k == "potential_job_site" ? &h.potential_job : nullptr;
        const auto* at = v->find("pos");
        const auto* name = v->find("dimension");
        if (!field || !at || !name || v->keys().size() != 2 || name->type() != TagType::string ||
            at->type() != TagType::int_array || at->array().size() != 3) return false;
        const auto dim = dimension_by_name(name->text());
        if (!dim) return false;
        const auto cell = [&](unsigned i) { return static_cast<std::int32_t>(at->array()[i]); };
        return field->emplace(*dim, BlockPos{cell(0), cell(1), cell(2)}).valid();
    });
}

bool fields(SpawnResident& c, const server::Wire& wire, const Tag& t) {
    const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
    if (!tables) return false;
    Reader reader{*tables, wire.components(), wire.component_context()};
    c.random_job = c.infected && wire.protocol() == 769 && !t.find("VillagerData");
    auto& h = c.history;
    return mob_summon::named_attributes(c, wire, t, [&](std::string_view k, const Tag& v) {
        if (k == "VillagerData") return profile(v, c.profile.data);
        if (k == "Offers") return v.type() == TagType::compound && offers(v, c, reader);
        if (k == "Xp") return number(v, c.profile.data.xp);
        if (k == "Gossips") return gossip(v, h);
        // A tagged villager defaults to false. A natural summon enables
        // pickup during spawn preparation (d_villager and n_villager).
        if (k == "CanPickUpLoot") return mob_summon::flag(v, c.can_pick_up);
        if (c.infected) {
            if (k == "IsBaby") return mob_summon::flag(v, c.baby);
            if (k == "CanBreakDoors") return mob_summon::flag(v, c.can_break_doors);
            if (k == "ConversionTime") return number(v, c.curing);
            if (k == "ConversionPlayer") return key(v, c.healer);
            return false;
        }
        if (k == "Age") return number(v, c.age);
        if (k == "ForcedAge") return number(v, c.forced_age);
        if (k == "FoodLevel") return number(v, c.food);
        if (k == "LastRestock") return number(v, h.restock);
        if (k == "LastGossipDecay") return number(v, h.decay);
        if (k == "RestocksToday") return number(v, h.restocks);
        if (k == "Brain") return v.type() == TagType::compound && memories(v, h);
        if (k != "Inventory" || v.type() != TagType::list || v.items().size() > 8) return false;
        for (const auto& item : v.items()) {
            auto stack = reader.stack(item);
            if (!stack) return false;
            h.inventory.push_back(std::move(*stack));
        }
        return true;
    }) && c.valid();
}
} // namespace

std::expected<contracts::SpawnResident, std::string_view> resident_summon(
        const contracts::VersionBundle& bundle, const server::Wire& wire, std::string_view name,
        contracts::DimensionId level, contracts::Vec3 source, std::span<const std::string_view> point,
        std::string_view literal) {
    if (!resident_type(name)) return std::unexpected("commands.summon.failed");
    contracts::SpawnResident request;
    request.infected = name.ends_with("zombie_villager");
    return mob_summon::parse(bundle, wire, request, level, source, point, literal, fields);
}

} // namespace circuit::view
