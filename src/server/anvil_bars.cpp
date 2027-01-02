// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_scores.hpp"
#include "anvil_losses.hpp"
#include "styled_literal.hpp"
#include "text_component.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <array>
#include <format>

namespace circuit::server::anvil::score_data {
namespace {
using namespace contracts;
using namespace gameplay;
using protocol::nbt::TagType;
using auth::Json;

constexpr struct Style { const char* name; BossTitle::Style mask; } styles[]{
    {"bold", BossTitle::bold}, {"italic", BossTitle::italic}, {"underlined", BossTitle::underlined},
    {"strikethrough", BossTitle::strikethrough}, {"obfuscated", BossTitle::obfuscated}
};
constexpr std::string_view colors[]{"pink", "blue", "red", "green", "yellow", "purple", "white"};
constexpr std::string_view overlays[]{"progress", "notched_6", "notched_10", "notched_12", "notched_20"};

std::string quote(std::string_view text) {
    std::string result{"\""};
    for (const unsigned char c : text) {
        if (c < 32) result += std::format("\\u{:04x}", c);
        else {
            if (c == '"' || c == '\\') result += '\\';
            result += static_cast<char>(c);
        }
    }
    result += '"';
    return result;
}

// Both formats use the same literal and style fields. Convert only
// string and boolean values so an unsupported component cannot silently
// turn into a plain title.
std::optional<Tag> legacy(const Tag& raw) {
    if (raw.type() != TagType::string || raw.text().size() > 8192) return {};
    const auto json = Json::parse(raw.text(), 4);
    if (!json) return {};
    if (json->kind() == Json::Kind::string) return Tag::string(json->as_string());
    if (json->kind() != Json::Kind::object || json->members().size() > 8) return {};
    auto object = Tag::compound();
    for (const auto& [name, value] : json->members()) {
        if (object.find(name)) return {};
        if (value.kind() == Json::Kind::string) object.set(name, Tag::string(value.as_string()));
        else if (value.kind() == Json::Kind::boolean) object.set(name, Tag::boolean(value.as_bool()));
        else return {};
    }
    return object;
}

bool read_player(const Tag& raw, PlayerKey& out) {
    if (raw.type() != TagType::int_array || raw.array().size() != 4) return false;
    const auto part = [&](unsigned i) { return static_cast<std::uint32_t>(raw.array()[i]); };
    out = {(std::uint64_t(part(0)) << 32) | part(1), (std::uint64_t(part(2)) << 32) | part(3)};
    return out != PlayerKey{};
}

bool read_bar(const Tag& data, bool modern, BossBar& out, Plain* plain) {
    if (data.type() != TagType::compound || !data.find("Name")) return false;
    const auto text = title(*data.find("Name"), modern, plain);
    if (!text) return false;
    out.name = *text;
    out.visible = false;
    for (const auto& key : data.keys()) {
        if (key == "Name") continue;
        const auto& value = *data.find(key);
        if (key == "Value" || key == "Max") {
            if (value.type() != TagType::int_) return false;
            (key == "Value" ? out.value : out.maximum) = static_cast<std::int32_t>(value.integer());
        } else if (key == "Color") {
            if (value.type() != TagType::string) return false;
            const auto color = std::ranges::find(colors, value.text());
            if (color == std::end(colors)) return false;
            out.color = static_cast<BossColor>(color - colors);
        } else if (key == "Overlay") {
            if (value.type() != TagType::string) return false;
            const auto style = std::ranges::find(overlays, value.text());
            if (style == std::end(overlays)) return false;
            out.overlay = static_cast<BossOverlay>(style - overlays);
        } else if (key == "Players") {
            if (value.type() != TagType::list || (value.element() != TagType::int_array &&
                !(value.items().empty() && value.element() == TagType::end)) ||
                value.items().size() > max_boss_players) return false;
            for (const auto& id : value.items())
                if (!read_player(id, out.players.emplace_back())) return false;
            std::ranges::sort(out.players);
        } else {
            if (value.type() != TagType::byte_ || (value.integer() != 0 && value.integer() != 1)) return false;
            const bool flag = value.integer() != 0;
            if (key == "Visible") out.visible = flag;
            else if (key == "DarkenScreen") out.darken_screen = flag;
            else if (key == "PlayBossMusic") out.play_music = flag;
            else if (key == "CreateWorldFog") out.create_fog = flag;
            else return false;
        }
    }
    return out.valid();
}
} // namespace

static std::optional<BossTitle> literal(const Tag& raw, bool modern) {
    auto old = modern ? std::optional<Tag>{} : legacy(raw);
    if (!modern && !old) return {};
    const auto& value = modern ? raw : *old;
    BossTitle result{};
    if (value.type() == TagType::string) result.text = value.text();
    else {
        if (value.type() != TagType::compound || !value.find("text")) return {};
        for (const auto& key : value.keys()) {
            const auto& field = *value.find(key);
            if (key == "color" || key == "text") {
                if (field.type() != TagType::string) return {};
                (key == "text" ? result.text : result.color) = field.text();
                if (key == "color" && result.color.empty()) return {};
            } else if (key == "type") {
                if (field.type() != TagType::string || field.text() != "text") return {};
            } else {
                const auto style = std::ranges::find(styles, key, &Style::name);
                if (style == std::end(styles) || field.type() != TagType::byte_ ||
                    (field.integer() != 0 && field.integer() != 1)) return {};
                result.present |= style->mask;
                if (field.integer()) result.enabled |= style->mask;
            }
        }
    }
    if (result.color.starts_with('#'))
        for (auto& c : result.color) if (c >= 'a' && c <= 'f') c -= 'a' - 'A';
    if (!result.valid()) return {};
    return result;
}

std::optional<BossTitle> title(const Tag& raw, bool modern, Plain* plain) {
    if (auto exact = literal(raw, modern)) return exact;
    if (modern) {
        if (auto whole = rich::title(raw)) return whole;
    } else if (raw.type() == TagType::string && raw.text().size() <= 8192) {
        const auto json = Json::parse(raw.text(), 16);
        const auto* tables = protocol::ContentTables::for_protocol(769);
        const auto read = json && tables ? text::read(*json, *tables) : std::nullopt;
        if (auto whole = read ? rich::title(*read) : std::nullopt) return whole;
    }
    if (!plain) return {};
    BossTitle words{};
    words.text = plain_text(raw);
    if (!words.valid()) return {};
    plain->push_back(words.text);
    return words;
}

Tag component(const BossTitle& text, bool modern) {
    if (text.color.empty() && !text.present) return Tag::string(modern ? text.text : quote(text.text));
    if (text.color == BossTitle::whole) {
        auto whole = rich::component(text);
        return modern ? std::move(whole) : Tag::string(rich::json(whole));
    }
    if (!modern) {
        auto json = "{\"text\":" + quote(text.text);
        if (!text.color.empty()) json += ",\"color\":" + quote(text.color);
        for (const auto& [key, bit] : styles)
            if (text.present & bit) json += std::format(",\"{}\":{}", key, bool(text.enabled & bit));
        return Tag::string(json + "}");
    }
    return styled_literal(text);
}

std::expected<BossSnapshot, std::string> read_bars(const Tag& data, bool modern, Plain* plain) {
    if (data.type() != TagType::compound || data.keys().size() > BossBars::max_bars)
        return std::unexpected("invalid list of boss bars");
    BossBars::Image image;
    std::size_t memberships{};
    for (const auto& id : data.keys()) {
        if (!valid_boss_id(id)) return std::unexpected("unsupported boss bar id");
        auto& bar = image.entries.emplace_back(id, BossBar{}).second;
        if (!read_bar(*data.find(id), modern, bar, plain)) return std::unexpected("invalid or unsupported boss bar " + id);
        if ((memberships += bar.players.size()) > BossBars::max_memberships)
            return std::unexpected("too many boss bar memberships");
    }
    std::ranges::sort(image.entries, {}, [](const auto& item) -> const auto& { return item.first; });
    if (!BossBars{}.restore(image)) return std::unexpected("invalid boss bar image");
    return BossSnapshot{std::move(image)};
}

Tag write_bars(const BossBars::Image& image, bool modern) {
    auto data = Tag::compound();
    for (const auto& [id, bar] : image.entries) {
        auto tag = Tag::compound();
        tag.set("Name", component(bar.name, modern));
        if (!modern || bar.value) tag.set("Value", Tag::int_(bar.value));
        if (!modern || bar.maximum != 100) tag.set("Max", Tag::int_(bar.maximum));
        if (!modern || bar.color != BossColor::white)
            tag.set("Color", Tag::string(std::string(colors[static_cast<unsigned>(bar.color)])));
        if (!modern || bar.overlay != BossOverlay::progress)
            tag.set("Overlay", Tag::string(std::string(overlays[static_cast<unsigned>(bar.overlay)])));
        const auto flag = [&](const char* key, bool value) {
            if (!modern || value) tag.set(key, Tag::boolean(value));
        };
        flag("Visible", bar.visible);
        flag("DarkenScreen", bar.darken_screen);
        flag("PlayBossMusic", bar.play_music);
        flag("CreateWorldFog", bar.create_fog);
        if (!modern || !bar.players.empty()) {
            auto players = Tag::list(TagType::int_array);
            for (const auto key : bar.players)
                players.push(Tag::int_array({static_cast<std::int32_t>(key.hi >> 32), static_cast<std::int32_t>(key.hi),
                                             static_cast<std::int32_t>(key.lo >> 32), static_cast<std::int32_t>(key.lo)}));
            tag.set("Players", std::move(players));
        }
        data.set(id, std::move(tag));
    }
    return data;
}
} // namespace circuit::server::anvil::score_data
