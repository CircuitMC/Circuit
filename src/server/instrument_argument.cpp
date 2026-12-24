// SPDX-License-Identifier: AGPL-3.0-only
#include "instrument_argument.hpp"
#include <circuit/contracts/instrument.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <cmath>
#include <limits>

namespace circuit::server::instrument_argument {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace items = gameplay::items;

bool accepts(std::string_view key) {
    return key == "instrument" || key == "use_cooldown" || key == "jukebox_playable";
}

namespace {
float cooldown_seconds(std::uint16_t item) {
    if (item == items::ender_pearl || item == items::chorus_fruit) return 1.f;
    return item == items::wind_charge ? 0.5f : 0.f;
}

} // namespace

bool matches_cooldown(std::uint16_t item, std::span<const std::byte> bytes) {
    const auto parsed = contracts::use_cooldown_value(bytes);
    return parsed && parsed->group.empty() && parsed->seconds == cooldown_seconds(item);
}

bool has_default(std::uint16_t item, std::string_view key, std::int32_t protocol) {
    if (key == "jukebox_playable")
        return item >= items::music_disc_11 && item <= items::music_disc_ward &&
               (protocol == 772 || (item != items::music_disc_lava_chicken && item != items::music_disc_tears));
    return (key == "instrument" && item == items::goat_horn && protocol == 772) ||
           (key == "use_cooldown" && cooldown_seconds(item) > 0);
}

// SNBT commands accept ordinary numbers where the save form has a Float.
// Keep the save decoder strict so importing a misshapen field cannot
// silently change its tag type on the next write.
std::optional<Tag> normalize(std::string_view key, const Tag& raw) {
    if (key == "jukebox_playable") return raw;
    if (key == "instrument" && raw.type() == TagType::string) return raw;
    if (raw.type() != TagType::compound) return {};
    auto value = raw;
    const auto number = [&](const char* name) {
        const auto* tag = raw.find(name);
        if (!tag || tag->type() < TagType::byte_ || tag->type() > TagType::double_) return false;
        const auto numeric = tag->type() <= TagType::long_ ? static_cast<double>(tag->integer()) : tag->real();
        if (!std::isfinite(numeric) || numeric <= 0 || numeric > std::numeric_limits<float>::max()) return false;
        value.set(name, Tag::float_(static_cast<float>(numeric)));
        return true;
    };
    if (key == "use_cooldown") {
        if (!number("seconds")) return {};
    } else {
        if (!number("use_duration") || !number("range")) return {};
        if (const auto* desc = raw.find("description"); desc && desc->type() == TagType::compound &&
            desc->keys().size() == 1 && desc->find("text")) value.set("description", *desc->find("text"));
    }
    return value;
}

} // namespace circuit::server::instrument_argument
