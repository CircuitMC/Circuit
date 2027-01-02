// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_scores.hpp"
#include "score_criterion.hpp"
#include "styled_literal.hpp"
#include "../view/command_feedback.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/auth/json.hpp>
#include <format>
#include <utility>
#include <algorithm>
#include <set>

namespace circuit::server::anvil::score_data {
namespace {
using namespace contracts;
using namespace gameplay;
using protocol::nbt::TagType;
using Board = Scoreboard;

constexpr std::string_view slots[]{"list", "sidebar", "below_name", "sidebar.team.black", "sidebar.team.dark_blue",
    "sidebar.team.dark_green", "sidebar.team.dark_aqua", "sidebar.team.dark_red", "sidebar.team.dark_purple",
    "sidebar.team.gold", "sidebar.team.gray", "sidebar.team.dark_gray", "sidebar.team.blue", "sidebar.team.green",
    "sidebar.team.aqua", "sidebar.team.red", "sidebar.team.light_purple", "sidebar.team.yellow", "sidebar.team.white"};
static_assert(std::size(slots) == Board::slot_count);

bool fields(const Tag& entry, std::initializer_list<std::string_view> names) {
    return entry.type() == TagType::compound && entry.keys().size() <= names.size() &&
        std::ranges::all_of(entry.keys(), [&](const auto& key) { return std::ranges::contains(names, key); });
}

bool list(const Tag& values, TagType expected, std::size_t limit) {
    return values.type() == TagType::list && values.items().size() <= limit &&
           (values.element() == expected || (values.items().empty() && values.element() == TagType::end));
}

const std::string* string(const Tag& entry, std::string_view key) {
    const auto* value = entry.find(key);
    return value && value->type() == TagType::string ? &value->text() : nullptr;
}

template<std::size_t N>
bool option(const Tag& entry, std::string_view key, const std::string_view (&names)[N], std::uint8_t& out) {
    if (!entry.find(key)) return true;
    const auto* value = string(entry, key);
    if (!value) return false;
    const auto at = std::ranges::find(names, *value);
    if (at == std::end(names)) return false;
    out = static_cast<std::uint8_t>(at - names);
    return true;
}

bool flag(const Tag& entry, std::string_view key, bool& out) {
    const auto* raw = entry.find(key);
    if (!raw) return true;
    if (raw->type() != TagType::byte_ || (raw->integer() != 0 && raw->integer() != 1)) return false;
    out = raw->integer() != 0;
    return true;
}

bool read_teams(const Tag& data, Board::Teams& result, bool modern, Plain* plain) {
    if (!list(data, TagType::compound, Board::max_objectives)) return false;
    auto remaining = Board::max_scores;
    for (const auto& raw : data.items()) {
        if (!fields(raw, {"Name", "DisplayName", "MemberNamePrefix", "MemberNameSuffix", "TeamColor",
                          "AllowFriendlyFire", "SeeFriendlyInvisibles", "NameTagVisibility",
                          "DeathMessageVisibility", "CollisionRule", "Players"})) return false;
        const auto* name = string(raw, "Name");
        if (!name || !Board::valid_objective(*name) || result.contains(*name)) return false;
        auto& team = result[*name];
        team.display.text = *name;
        const auto label = [&](const char* key, BossTitle& target) {
            const auto* source = raw.find(key);
            if (!source) return true;
            auto parsed = title(*source, modern, plain);
            if (!parsed) return false;
            target = std::move(*parsed);
            return true;
        };
        if (!label("DisplayName", team.display) || !label("MemberNamePrefix", team.prefix) ||
            !label("MemberNameSuffix", team.suffix) || !option(raw, "TeamColor", team_colors, team.color) ||
            !option(raw, "NameTagVisibility", team_visibility, team.visibility) ||
            !option(raw, "DeathMessageVisibility", team_visibility, team.deaths) ||
            !option(raw, "CollisionRule", team_collision, team.collision) ||
            !flag(raw, "AllowFriendlyFire", team.friendly_fire) ||
            !flag(raw, "SeeFriendlyInvisibles", team.see_invisible)) return false;
        if (const auto* members = raw.find("Players")) {
            if (!list(*members, TagType::string, remaining)) return false;
            remaining -= members->items().size();
            for (const auto& item : members->items())
                if (!Board::valid_holder(item.text()) || !team.members.insert(item.text()).second) return false;
        }
    }
    return true;
}

Tag write_teams(const Board::Teams& teams, bool modern) {
    auto list = Tag::list(TagType::compound);
    for (const auto& [name, team] : teams) {
        auto data = Tag::compound();
        data.set("Name", Tag::string(name));
        data.set("DisplayName", component(team.display, modern));
        if (!modern || team.prefix != BossTitle{}) data.set("MemberNamePrefix", component(team.prefix, modern));
        if (!modern || team.suffix != BossTitle{}) data.set("MemberNameSuffix", component(team.suffix, modern));
        if (team.color != 16) data.set("TeamColor", Tag::string(std::string(team_colors[team.color])));
        if (!modern || !team.friendly_fire) data.set("AllowFriendlyFire", Tag::boolean(team.friendly_fire));
        if (!modern || !team.see_invisible) data.set("SeeFriendlyInvisibles", Tag::boolean(team.see_invisible));
        if (!modern || team.visibility)
            data.set("NameTagVisibility", Tag::string(std::string(team_visibility[team.visibility])));
        if (!modern || team.deaths)
            data.set("DeathMessageVisibility", Tag::string(std::string(team_visibility[team.deaths])));
        if (!modern || team.collision)
            data.set("CollisionRule", Tag::string(std::string(team_collision[team.collision])));
        if (!modern || !team.members.empty()) {
            auto players = Tag::list(TagType::string);
            for (const auto& member : team.members) players.push(Tag::string(member));
            data.set("Players", std::move(players));
        }
        list.push(std::move(data));
    }
    return list;
}

using Kind = ScoreFormat::Kind;
using Action = ScoreControl::Action;

// In both official scoreboards the plain fixed number is an NBT
// string. Keep reading the quoted or styled JSON of older Circuit
// exports, including a literal that starts with a JSON delimiter.
bool plain_number(std::string_view value) {
    const auto start = value.find_first_not_of(" \t\r\n");
    return start == value.npos || (value[start] != '"' && value[start] != '{' && value[start] != '[');
}

std::optional<ScoreFormat> read_format(const Tag& tag, bool modern, Plain* plain) {
    if (tag.type() != TagType::compound) return {};
    const auto* kind = string(tag, "type");
    if (!kind) return {};
    if (*kind == "minecraft:blank" && tag.keys().size() == 1) return ScoreFormat{Kind::blank};
    if (*kind == "minecraft:fixed" && tag.keys().size() == 2 && tag.find("value")) {
        const auto& value = *tag.find("value");
        auto text = title(value, modern || (value.type() == TagType::string && plain_number(value.text())), plain);
        if (text) return ScoreFormat{Kind::fixed, std::move(*text)};
    }
    if (*kind != "minecraft:styled" || tag.find("text")) return {};
    auto style = Tag::compound();
    style.set("text", Tag::string(""));
    for (std::size_t i = 0; i < tag.keys().size(); ++i)
        if (tag.keys()[i] != "type") style.set(tag.keys()[i], tag.items()[i]);
    auto parsed = title(style, true);
    if (!parsed) return {};
    return ScoreFormat{Kind::styled, std::move(*parsed)};
}

void write_format(Tag& target, const ScoreFormat& value, bool modern) {
    if (value.kind == Kind::inherited) return;
    auto tag = value.kind == Kind::styled ? styled_literal(value.value) : Tag::compound();
    auto result = Tag::compound();
    if (tag.type() == TagType::compound)
        for (std::size_t i = 0; i < tag.keys().size(); ++i)
            if (tag.keys()[i] != "text") result.set(tag.keys()[i], tag.items()[i]);
    const auto kind = value.kind == Kind::blank ? "minecraft:blank" :
                      value.kind == Kind::fixed ? "minecraft:fixed" : "minecraft:styled";
    result.set("type", Tag::string(kind));
    if (value.kind == Kind::fixed) {
        const auto& title = value.value;
        const bool literal = title.color.empty() && !title.present && plain_number(title.text);
        result.set("value", component(title, modern || literal));
    }
    target.set("format", std::move(result));
}

// An automatically updated player display is a structured identity. Accept
// only the standard hover and suggest-command pair for this exact holder.
Tag profile_label(const std::string& name, PlayerKey key, bool modern) {
    if (modern) return view::command_feedback::display_player({key.hi, key.lo}, name, true);
    const auto id = std::format("[{},{},{},{}]", static_cast<std::int32_t>(key.hi >> 32),
        static_cast<std::int32_t>(key.hi), static_cast<std::int32_t>(key.lo >> 32), static_cast<std::int32_t>(key.lo));
    return Tag::string("{\"text\":\"" + name +
        "\",\"hoverEvent\":{\"contents\":{\"type\":\"minecraft:player\",\"id\":" + id +
        ",\"name\":\"" + name + "\"},\"action\":\"show_entity\"},\"insertion\":\"" + name +
        "\",\"clickEvent\":{\"action\":\"suggest_command\",\"value\":\"/tell " + name + " \"}}");
}

PlayerKey read_profile(const Tag& tag, const std::string& name, bool modern) {
    if (!BindPlayerName::legal(name)) return {};
    std::uint32_t parts[4]{};
    if (modern) {
        const auto* hover = tag.find("hover_event");
        const auto* uuid = hover ? hover->find("uuid") : nullptr;
        if (!uuid || uuid->type() != TagType::int_array || uuid->array().size() != 4) return {};
        for (int i = 0; i < 4; ++i) parts[i] = static_cast<std::uint32_t>(uuid->array()[i]);
    } else {
        if (tag.type() != TagType::string || tag.text().size() > 4096) return {};
        const auto raw = auth::Json::parse(tag.text(), 6);
        if (!raw || raw->members().size() != 4) return {};
        const auto eq = [](const auth::Json& obj, std::string_view key, std::string_view expected) {
            const auto* got = obj.string(key);
            return got && *got == expected;
        };
        const auto* hover = raw->find("hoverEvent");
        const auto* click = raw->find("clickEvent");
        const auto* body = hover ? hover->find("contents") : nullptr;
        const auto* uuid = body ? body->find("id") : nullptr;
        if (!click || !uuid || uuid->items().size() != 4 || click->members().size() != 2 ||
            hover->members().size() != 2 || body->members().size() != 3 || !eq(*raw, "text", name) ||
            !eq(*raw, "insertion", name) || !eq(*hover, "action", "show_entity") ||
            !eq(*body, "type", "minecraft:player") || !eq(*body, "name", name) ||
            !eq(*click, "action", "suggest_command") || !eq(*click, "value", "/tell " + name + " ")) return {};
        for (int i = 0; i < 4; ++i) {
            const auto& field = uuid->items()[i];
            const auto n = field.as_number();
            if (field.kind() != auth::Json::Kind::number || !(n >= INT32_MIN && n <= INT32_MAX) ||
                n != static_cast<std::int32_t>(n)) return {};
            parts[i] = static_cast<std::uint32_t>(static_cast<std::int32_t>(n));
        }
    }
    const PlayerKey key{(std::uint64_t(parts[0]) << 32) | parts[1], (std::uint64_t(parts[2]) << 32) | parts[3]};
    if (modern && protocol::nbt::canonical(profile_label(name, key, true)) != protocol::nbt::canonical(tag)) return {};
    return key;
}

bool read_objectives(const Tag& list_tag, Board& board, bool modern, Plain* plain) {
    if (!list(list_tag, TagType::compound, Board::max_objectives)) return false;
    for (const auto& entry : list_tag.items()) {
        if (!fields(entry, {"Name", "DisplayName", "CriteriaName", "RenderType", "display_auto_update", "format"}))
            return false;
        const auto* name = string(entry, "Name");
        const auto* raw = entry.find("DisplayName");
        if (!name || !raw) return false;
        auto text = title(*raw, modern, plain);
        const auto* criterion = string(entry, "CriteriaName");
        if (!text || (!criterion && entry.find("CriteriaName"))) return false;
        std::string_view type = criterion ? std::string_view(*criterion) : "dummy";
        auto label = std::exchange(text->text, {});
        if (!valid_criterion(type, modern ? 772 : 769) || !board.create(*name, label, type, *text)) return false;
        const auto* kind = string(entry, "RenderType");
        if (entry.find("RenderType") && (!kind || (*kind != "integer" && *kind != "hearts"))) return false;
        const bool hearts = kind && *kind == "hearts";
        if (hearts != (type == "health") && !board.render(*name, hearts)) return false;
        bool update{};
        if (!flag(entry, "display_auto_update", update)) return false;
        if (update && !board.control({Action::automatic, *name, {}, 1})) return false;
        if (const auto* saved = entry.find("format")) {
            const auto format = read_format(*saved, modern, plain);
            if (!format || !board.control({Action::format, *name, {}, 0, *format})) return false;
        }
    }
    return true;
}

bool read_rows(const Tag& data, Board& board, bool modern, Plain* plain) {
    if (!list(data, TagType::compound, Board::max_scores)) return false;
    for (const auto& entry : data.items()) {
        if (!fields(entry, {"Name", "Objective", "Score", "Locked", "display", "format"})) return false;
        const auto* name = string(entry, "Name");
        const auto* objective = string(entry, "Objective");
        bool locked{};
        if (!name || !objective || !flag(entry, "Locked", locked)) return false;
        const auto* value = entry.find("Score");
        if (value && value->type() != TagType::int_) return false;
        const ScoreRef ref{*name, *objective};
        if (board.get(ref) || !board.set(ref, value ? static_cast<std::int32_t>(value->integer()) : 0)) return false;
        if (!locked && !board.control({Action::enable, *objective, *name})) return false;
        if (const auto* display = entry.find("display")) {
            // The name of an online player is a component as well, so it comes first.
            if (const auto profile = read_profile(*display, *name, modern); profile != PlayerKey{}) {
                if (!board.bind_display(ref, profile)) return false;
            } else if (const auto label = title(*display, modern)) {
                if (!board.control({Action::name, *objective, *name, 0, {}, *label})) return false;
            } else if (!plain) {
                return false;
            } else if (const auto words = title(*display, modern, plain);
                       !words || !board.control({Action::name, *objective, *name, 0, {}, *words})) return false;
        }
        if (const auto* saved = entry.find("format")) {
            const auto format = read_format(*saved, modern, plain);
            if (!format || !board.control({Action::row_format, *objective, *name, 0, *format})) return false;
        }
    }
    return true;
}
} // namespace

std::expected<ScoreSnapshot, std::string> read_board(const Tag& data, bool modern, Plain* plain) {
    if (!fields(data, {"Objectives", "PlayerScores", "DisplaySlots", "Teams"}))
        return std::unexpected("unsupported scoreboard fields");
    Board board;
    if (const auto* defs = data.find("Objectives"); defs && !read_objectives(*defs, board, modern, plain))
        return std::unexpected("invalid or unsupported objective");
    if (const auto* scores = data.find("PlayerScores"); scores && !read_rows(*scores, board, modern, plain))
        return std::unexpected("invalid or unsupported score");
    if (const auto* display = data.find("DisplaySlots")) {
        if (display->type() != TagType::compound || display->keys().size() > Board::slot_count)
            return std::unexpected("invalid display slots");
        for (const auto& key : display->keys()) {
            const auto found = std::ranges::find(slots, key);
            const auto* name = string(*display, key);
            if (found == std::end(slots) || !name || !board.display(found - slots, *name))
                return std::unexpected("invalid display slot");
        }
    }
    auto image = board.image();
    if (const auto* teams = data.find("Teams"); teams && !read_teams(*teams, image.teams, modern, plain))
        return std::unexpected("invalid or unsupported team");
    if (!Board::restore(image)) return std::unexpected("conflicting team memberships or invalid scores");
    return ScoreSnapshot{std::move(image)};
}

Tag write_board(const Board::Image& image, bool modern) {
    auto data = Tag::compound();
    auto defs = Tag::list(TagType::compound);
    for (const auto& item : image.objectives) {
        auto tag = Tag::compound();
        tag.set("Name", Tag::string(item.name));
        auto title = item.settings.style;
        title.text = item.display;
        tag.set("DisplayName", component(title, modern));
        if (!modern || item.settings.criterion != "dummy")
            tag.set("CriteriaName", Tag::string(item.settings.criterion));
        if (!modern || item.settings.automatic)
            tag.set("display_auto_update", Tag::boolean(item.settings.automatic));
        write_format(tag, item.settings.format, modern);
        if (item.hearts || !modern) tag.set("RenderType", Tag::string(item.hearts ? "hearts" : "integer"));
        defs.push(std::move(tag));
    }
    auto scores = Tag::list(TagType::compound);
    for (const auto& row : image.holders) {
        for (const auto& [column, value] : row.scores) {
            auto tag = Tag::compound();
            tag.set("Name", Tag::string(row.holder));
            tag.set("Objective", Tag::string(image.objectives.at(column).name));
            const auto& rows = image.objectives.at(column).settings.rows;
            const auto meta = rows.find(row.holder);
            const bool locked = meta == rows.end() || !meta->second.enabled;
            if (!modern || locked) tag.set("Locked", Tag::boolean(locked));
            if (meta != rows.end()) {
                const auto& entry = meta->second;
                if (entry.display) tag.set("display", component(*entry.display, modern));
                else if (entry.profile != PlayerKey{})
                    tag.set("display", profile_label(row.holder, entry.profile, modern));
                write_format(tag, entry.format, modern);
            }
            if (value || !modern) tag.set("Score", Tag::int_(value));
            scores.push(std::move(tag));
        }
    }
    auto display = Tag::compound();
    for (const auto& [key, column] : image.slots)
        display.set(std::string(slots[key]), Tag::string(image.objectives.at(column).name));
    data.set("Objectives", std::move(defs));
    data.set("PlayerScores", std::move(scores));
    data.set("DisplaySlots", std::move(display));
    data.set("Teams", write_teams(image.teams, modern));
    return data;
}
} // namespace circuit::server::anvil::score_data
