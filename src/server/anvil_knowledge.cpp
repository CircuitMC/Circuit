// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_knowledge.hpp"
#include "anvil_upgrade.hpp"
#include "recipe_book.hpp"
#include "wire.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/contracts/text.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <format>

namespace circuit::server::anvil::players {
namespace {
using protocol::nbt::Tag;
using Type = protocol::nbt::TagType;
using Json = auth::Json;
using contracts::Knowledge;
using contracts::KnowledgeData;

constexpr std::array<std::string_view, 8> keys{
    "isGuiOpen", "isFilteringCraftable", "isFurnaceGuiOpen", "isFurnaceFilteringCraftable",
    "isBlastingFurnaceGuiOpen", "isBlastingFurnaceFilteringCraftable", "isSmokerGuiOpen", "isSmokerFilteringCraftable"
};

bool read_recipes(KnowledgeData& data, const Tag& book) {
    if (book.type() != Type::compound || book.keys().size() > keys.size() + 2) return false;
    for (const auto& k : book.keys())
        if (k != "recipes" && k != "toBeDisplayed" && std::ranges::find(keys, k) == keys.end()) return false;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto* flag = book.find(keys[i]);
        if (!flag) continue;
        if (flag->type() != Type::byte_ || (flag->integer() != 0 && flag->integer() != 1)) return false;
        data.settings[i] = flag->integer() != 0;
    }
    for (bool highlights : {false, true}) {
        const auto* list = book.find(highlights ? "toBeDisplayed" : "recipes");
        if (!list) continue;
        if (list->type() != Type::list || list->items().size() > Knowledge::max_entries ||
            (list->element() != Type::string && list->element() != Type::end)) return false;
        for (const auto& entry : list->items()) {
            if (highlights) {
                auto it = data.recipes.find(entry.text());
                if (it == data.recipes.end() || it->second) return false;
                it->second = true;
            } else if (!data.recipes.emplace(entry.text(), false).second) return false;
        }
    }
    return true;
}

// Java saves second resolution with a numeric UTC offset. Never consult
// the machine's locale or timezone during conversion.
std::optional<std::int64_t> date(std::string_view s) {
    using namespace std::chrono;
    if (s.size() != 25 || s[4] != '-' || s[7] != '-' || s[10] != ' ' || s[13] != ':' || s[16] != ':' ||
        s[19] != ' ' || (s[20] != '+' && s[20] != '-')) return {};
    const auto decimal = [&](std::size_t pos, std::size_t n) {
        unsigned value{};
        for (const char c : s.substr(pos, n)) {
            if (c < '0' || c > '9') return 10000u;
            value = value * 10 + static_cast<unsigned>(c - '0');
        }
        return value;
    };
    const auto y = decimal(0, 4), m = decimal(5, 2), d = decimal(8, 2);
    const auto hour = decimal(11, 2), minute = decimal(14, 2), second = decimal(17, 2);
    const auto zone_hour = decimal(21, 2), zone_minute = decimal(23, 2);
    if (!y || y > 9999 || m > 12 || d > 31 || hour > 23 || minute > 59 || second > 59 ||
        zone_hour > 23 || zone_minute > 59) return {};
    const year_month_day day{year{static_cast<int>(y)}, month{m}, std::chrono::day{d}};
    if (!day.ok()) return {};
    const auto zone = (hours{zone_hour} + minutes{zone_minute}) * (s[20] == '-' ? -1 : 1);
    const auto value = sys_days{day} + hours{hour} + minutes{minute} + seconds{second} - zone;
    // The journal stores UTC. The offset can push a four-digit local
    // date outside the range that can be written back.
    if (value < sys_days{year{1}/January/1} || value >= sys_days{year{10000}/January/1}) return {};
    return duration_cast<milliseconds>(value.time_since_epoch()).count();
}

std::string timestamp(std::int64_t ms) {
    using namespace std::chrono;
    const auto instant = floor<seconds>(sys_time<milliseconds>{milliseconds{ms}});
    const auto first = floor<days>(instant);
    const year_month_day day{first};
    const hh_mm_ss time{instant - first};
    return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02} +0000",
        static_cast<int>(day.year()), static_cast<unsigned>(day.month()), static_cast<unsigned>(day.day()),
        time.hours().count(), time.minutes().count(), time.seconds().count());
}

using Completion = std::map<std::string, bool>;
using Malformed = std::vector<KnowledgeData::Criteria::iterator>;

bool criterion_name(std::string_view key) {
    return !key.empty() && key.size() <= Knowledge::max_criterion_bytes && !key.contains('\0') && contracts::utf16_length(key);
}

bool read_advancement(KnowledgeData::Criteria& entries, const Json& record, Malformed& malformed) {
    if (record.kind() != Json::Kind::object || record.members().size() != 2) return false;
    const auto* criteria = record.find("criteria");
    const auto* flag = record.find("done");
    if (!criteria || criteria->kind() != Json::Kind::object || criteria->members().empty() ||
        !flag || flag->kind() != Json::Kind::boolean) return false;
    for (const auto& [key, value] : criteria->members()) {
        const auto [it, inserted] = entries.try_emplace(key);
        if (!inserted) return false;
        const auto ms = value.kind() == Json::Kind::string ? date(value.as_string()) : std::nullopt;
        if (!ms || !criterion_name(key)) malformed.push_back(it);
        else it->second = *ms;
    }
    return entries.size() != malformed.size();
}

bool read_advancements(KnowledgeData& data, Completion& done, std::string_view text, std::int32_t version, const Omitted& omitted) {
    const auto root = Json::parse(text, 4);
    if (!root || root->kind() != Json::Kind::object || root->members().size() > Knowledge::max_entries + 1) return false;
    bool seen_version = false;
    auto remaining = Knowledge::max_entries;
    for (const auto& [name, record] : root->members()) {
        if (name == "DataVersion") {
            // The upgrade of 1.21.4 changes nothing but the number (official 1.21.8).
            if (seen_version || record.kind() != Json::Kind::number || (record.as_number() != version &&
                !(record.as_number() == upgrade::from && upgrade::known(upgrade::from, version)))) return false;
            seen_version = true;
            continue;
        }
        KnowledgeData::Criteria entries;
        Malformed malformed;
        if (!read_advancement(entries, record, malformed)) {
            if (!omitted) return false;
            omitted(name, "malformed");
            continue;
        }
        if (entries.size() > remaining || !done.emplace(name, record.find("done")->as_bool()).second) return false;
        remaining -= entries.size();
        // Keep the other acquisition dates. Completion is recomputed from
        // the surviving criteria after binding to this world's definitions.
        for (const auto it : malformed) {
            if (!omitted) return false;
            omitted(name, criterion_name(it->first) ? "malformed criterion " + it->first : "malformed criterion name");
            entries.erase(it);
        }
        data.advancements.emplace(name, std::move(entries));
    }
    return seen_version;
}

std::expected<Completion, std::string> completion(const Knowledge& journal, const PlayerFiles& options) {
    Completion done;
    if (journal.data().advancements.empty()) return done;
    if (!options.book) return std::unexpected("advancement definitions are required for player progress");
    const auto state = restore_book(*options.book, journal);
    if (!state.unavailable.advancements.empty())
        return std::unexpected("unknown advancement or criterion in " + state.unavailable.advancements.begin()->first);
    for (const auto& [name, _] : journal.data().advancements)
        done.emplace(name, state.done.contains(options.book->advancement_ids.at(name)));
    return done;
}
} // namespace

std::expected<void, std::string>
read_progress(gameplay::PlayerInventory& inventory, const Tag* recipes, std::optional<std::string_view> advancements,
              const contracts::VersionBundle& bundle, const PlayerFiles& options, const Omitted& omitted) {
    KnowledgeData data;
    Completion saved;
    if (recipes && !read_recipes(data, *recipes)) return std::unexpected("malformed player recipeBook");
    if (advancements && (advancements->size() > options.max_file_bytes ||
                         !read_advancements(data, saved, *advancements, bundle.data_version, omitted))) {
        constexpr auto why = "malformed, oversized or incompatible player advancements";
        if (!omitted) return std::unexpected(why);
        omitted({}, why);
        data.advancements.clear();
        saved.clear();
    }
    if (omitted && !data.advancements.empty() && !options.book) {
        omitted({}, "advancement definitions are required for player progress");
        data.advancements.clear();
        saved.clear();
    }
    if (omitted && !data.advancements.empty()) {
        // What the game no longer has goes alone, as on the official servers.
        // The mark of a finished advancement follows from its criteria.
        std::erase_if(data.advancements, [&](const auto& entry) {
            KnowledgeData alone;
            alone.advancements.insert(entry);
            if (Knowledge::make(std::move(alone))) return false;
            omitted(entry.first, "malformed");
            saved.erase(entry.first);
            return true;
        });
        if (auto known = Knowledge::make(data)) {
            const auto state = restore_book(*options.book, *known);
            for (const auto& [name, criteria] : state.unavailable.advancements) {
                auto& kept = data.advancements.at(name);
                for (const auto& [criterion, _] : criteria) kept.erase(criterion);
                if (kept.empty()) {
                    omitted(name, "unknown");
                    data.advancements.erase(name);
                    saved.erase(name);
                } else for (const auto& [criterion, _] : criteria) omitted(name, "unknown criterion " + criterion);
            }
            for (auto& [name, done] : saved) {
                const bool complete = state.done.contains(options.book->advancement_ids.at(name));
                if (done != complete) omitted(name, complete ? "all criteria met; read as done" : "criteria missing; read as not done");
                done = complete;
            }
        }
    }
    auto journal = Knowledge::make(std::move(data));
    if (!journal) return std::unexpected("invalid or oversized player progress");
    const auto flags = completion(*journal, options);
    if (!flags) return std::unexpected(flags.error());
    if (*flags != saved) return std::unexpected("player advancement criteria disagree with completion flags");
    if (options.game) inventory.known_crafting = crafting_indices(*options.game, *journal);
    inventory.knowledge = std::move(*journal);
    return {};
}

std::expected<Progress, std::string>
write_progress(const gameplay::PlayerInventory& inventory, const contracts::VersionBundle& bundle,
               const PlayerFiles& options) {
    auto saved = inventory.knowledge;
    if (!inventory.known_crafting.empty()) {
        if (!options.game) return std::unexpected("player crafting indices require the original game data");
        auto data = saved.data();
        for (const auto index : inventory.known_crafting) {
            if (index >= options.game->crafting.size()) return std::unexpected("unknown player crafting index");
            data.recipes.try_emplace(options.game->crafting[index].id, false);
        }
        auto merged = Knowledge::make(std::move(data));
        if (!merged) return std::unexpected("invalid or oversized crafting progress");
        saved = std::move(*merged);
    }
    const auto flags = completion(saved, options);
    if (!flags) return std::unexpected(flags.error());
    const auto& data = saved.data();
    auto known = Tag::list(Type::string);
    auto highlight = Tag::list(Type::string);
    for (const auto& [id, show] : data.recipes) {
        known.push(Tag::string(id));
        if (show) highlight.push(Tag::string(id));
    }
    auto book = Tag::compound();
    book.set("recipes", std::move(known));
    book.set("toBeDisplayed", std::move(highlight));
    for (std::size_t i = 0; i < keys.size(); ++i)
        if (data.settings[i] || bundle.protocol == 769) book.set(std::string(keys[i]), Tag::boolean(data.settings[i]));

    std::string text = "{\"DataVersion\":" + std::to_string(bundle.data_version);
    for (const auto& [id, entries] : data.advancements) {
        text += ",\"" + json_escape(id) + "\":{\"criteria\":{";
        bool comma = false;
        for (const auto& [criterion, ms] : entries) {
            if (comma) text += ',';
            text += "\"" + json_escape(criterion) + "\":\"" + timestamp(ms) + "\"";
            comma = true;
        }
        text += flags->at(id) ? "},\"done\":true}" : "},\"done\":false}";
    }
    text += '}';
    if (text.size() > options.max_file_bytes) return std::unexpected("advancement file exceeds limit");
    return Progress{std::move(book), std::move(text)};
}
} // namespace circuit::server::anvil::players
