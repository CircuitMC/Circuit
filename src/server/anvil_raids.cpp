// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_raids.hpp"
#include <array>
#include <set>
#include <utility>

namespace circuit::server::anvil::raid_data {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace {
constexpr std::array<std::string_view,4> names{"ongoing","victory","loss","stopped"};

template<class T>
bool field(const Tag& root, std::string_view name, T& out) {
    const auto* tag = root.find(name);
    constexpr auto type = sizeof(T) == 8 ? TagType::long_ : TagType::int_;
    if (!tag || tag->type() != type || !std::in_range<T>(tag->integer())) return false;
    out = static_cast<T>(tag->integer());
    return true;
}

bool flag(const Tag& root, std::string_view name, bool& out) {
    const auto* tag = root.find(name);
    if (!tag || tag->type() != TagType::byte_ || tag->integer() < 0 || tag->integer() > 1) return false;
    out = tag->integer() == 1;
    return true;
}

bool list(const Tag* tag, TagType type) {
    return tag && tag->type() == TagType::list && tag->items().size() <= 65535 &&
           (tag->element() == type || (tag->items().empty() && tag->element() == TagType::end));
}

std::uint64_t half(const std::int64_t* p) {
    return std::uint64_t(std::uint32_t(p[0])) << 32 | std::uint32_t(p[1]);
}
} // namespace

std::optional<gameplay::RaidLevel> read(const Tag& root, bool modern) {
    gameplay::RaidLevel result;
    auto* events = root.find(modern ? "raids" : "Raids");
    // 1.21.8 leaves an empty list out.
    const bool omitted = modern && !events;
    if ((!omitted && !list(events, TagType::compound)) || !field(root, modern ? "next_id" : "NextAvailableID", result.last_id) ||
        result.last_id < 0 || !field(root, modern ? "tick" : "Tick", result.clock)) return {};
    if (omitted) return result;
    std::set<int> ids;
    for (const auto& tag : events->items()) {
        auto& r = result.events.emplace_back();
        const auto* hp = tag.find(modern ? "total_health" : "TotalHealth");
        const auto* status = tag.find(modern ? "status" : "Status");
        const auto* heroes = tag.find(modern ? "heroes_of_the_village" : "HeroesOfTheVillage");
        if (!hp || hp->type() != TagType::float_ || !status || status->type() != TagType::string ||
            !list(heroes, TagType::int_array) || !field(tag, modern ? "id" : "Id", r.id) ||
            !ids.insert(r.id).second || r.id > result.last_id ||
            !flag(tag, modern ? "started" : "Started", r.started) ||
            !flag(tag, modern ? "active" : "Active", r.active) ||
            !field(tag, modern ? "ticks_active" : "TicksActive", r.ticks) ||
            !field(tag, modern ? "groups_spawned" : "GroupsSpawned", r.groups) ||
            !field(tag, modern ? "raid_omen_level" : "BadOmenLevel", r.omen) ||
            !field(tag, modern ? "cooldown_ticks" : "PreRaidTicks", r.cooldown) ||
            !field(tag, modern ? "post_raid_ticks" : "PostRaidTicks", r.post) ||
            !field(tag, modern ? "group_count" : "NumGroups", r.waves)) return {};
        r.total = static_cast<float>(hp->real());
        const auto found = std::ranges::find(names, status->text());
        if (found == names.end()) return {};
        r.status = static_cast<gameplay::RaidStatus>(found - names.begin());
        if (modern) {
            const auto* pos = tag.find("center");
            if (!pos || pos->type() != TagType::int_array || pos->array().size() != 3) return {};
            const auto& a = pos->array();
            r.center = {std::int32_t(a[0]), std::int32_t(a[1]), std::int32_t(a[2])};
        } else if (!field(tag, "CX", r.center.x) || !field(tag, "CY", r.center.y) ||
                   !field(tag, "CZ", r.center.z)) return {};
        for (const auto& key : heroes->items()) {
            if (key.array().size() != 4) return {};
            r.heroes.push_back({half(key.array().data()), half(key.array().data()+2)});
        }
        if (!r.valid()) return {};
    }
    return result;
}

Tag write(const gameplay::RaidLevel& level, bool modern) {
    auto root = Tag::compound();
    root.set(modern ? "next_id" : "NextAvailableID", Tag::int_(level.last_id));
    root.set(modern ? "tick" : "Tick", Tag::int_(level.clock));
    auto events = Tag::list(TagType::end);
    for (const auto& r : level.events) {
        auto tag = Tag::compound();
        tag.set(modern ? "id" : "Id", Tag::int_(r.id));
        tag.set(modern ? "started" : "Started", Tag::boolean(r.started));
        tag.set(modern ? "active" : "Active", Tag::boolean(r.active));
        tag.set(modern ? "ticks_active" : "TicksActive", Tag::long_(r.ticks));
        tag.set(modern ? "raid_omen_level" : "BadOmenLevel", Tag::int_(r.omen));
        tag.set(modern ? "groups_spawned" : "GroupsSpawned", Tag::int_(r.groups));
        tag.set(modern ? "cooldown_ticks" : "PreRaidTicks", Tag::int_(r.cooldown));
        tag.set(modern ? "post_raid_ticks" : "PostRaidTicks", Tag::int_(r.post));
        tag.set(modern ? "total_health" : "TotalHealth", Tag::float_(r.total));
        tag.set(modern ? "group_count" : "NumGroups", Tag::int_(r.waves));
        tag.set(modern ? "status" : "Status", Tag::string(std::string(names.at(std::to_underlying(r.status)))));
        if (modern) tag.set("center", Tag::int_array({r.center.x,r.center.y,r.center.z}));
        else {
            tag.set("CX", Tag::int_(r.center.x));
            tag.set("CY", Tag::int_(r.center.y));
            tag.set("CZ", Tag::int_(r.center.z));
        }
        auto heroes = Tag::list(TagType::end);
        for (auto id : r.heroes)
            heroes.push(Tag::int_array({std::int32_t(id.hi >> 32), std::int32_t(id.hi),
                                        std::int32_t(id.lo >> 32), std::int32_t(id.lo)}));
        tag.set(modern ? "heroes_of_the_village" : "HeroesOfTheVillage", std::move(heroes));
        events.push(std::move(tag));
    }
    if (!modern || !level.events.empty()) root.set(modern ? "raids" : "Raids", std::move(events));
    return root;
}
} // namespace circuit::server::anvil::raid_data
