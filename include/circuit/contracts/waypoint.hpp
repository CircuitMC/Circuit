// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/command_storage.hpp>
#include <circuit/contracts/ids.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

namespace circuit::contracts {

// Store the signed color from the save. Named colors have a zero high
// byte, while the hex command supplies opaque ARGB. Both send just RGB.
struct LocatorIcon {
    std::string style{};
    std::optional<std::int32_t> color{};
    [[nodiscard]] bool active() const noexcept { return !style.empty() || color.has_value(); }
    [[nodiscard]] bool valid() const noexcept {
        return style.empty() || (style != "minecraft:default" && valid_storage_id(style));
    }
    [[nodiscard]] std::string_view resource() const noexcept {
        return style.empty() ? std::string_view{"minecraft:default"} : std::string_view{style};
    }
    bool operator==(const LocatorIcon&) const = default;
};

struct LocatorSettings {
    static constexpr double limit = 60000000.;
    LocatorIcon icon{};
    std::optional<double> transmit{}, receive{};
    [[nodiscard]] bool active() const noexcept { return icon.active() || transmit || receive; }
    [[nodiscard]] bool valid(bool player) const noexcept {
        return icon.valid() && (!transmit || (std::isfinite(*transmit) && *transmit != (player ? limit : 0.))) &&
               (!receive || (player && std::isfinite(*receive) && *receive != limit));
    }
    [[nodiscard]] double sending(bool player) const noexcept {
        return std::clamp(transmit.value_or(player ? limit : 0.), 0., limit);
    }
    [[nodiscard]] double receiving() const noexcept { return std::clamp(receive.value_or(limit), 0., limit); }
    bool operator==(const LocatorSettings&) const = default;
};

struct WaypointChange {
    enum class Action : std::uint8_t { color, clear_color, style, clear_style, transmit, receive };
    PlayerKey player{};
    EntityId entity{};
    Action action{};
    LocatorIcon icon{};
    double range{};
    [[nodiscard]] bool valid() const noexcept {
        if ((player != PlayerKey{}) == (entity.value != 0) || !std::isfinite(range) || !icon.valid()) return false;
        switch (action) {
        case Action::color: return !range && icon.color && icon.style.empty();
        case Action::style: return !range && !icon.color && !icon.style.empty();
        case Action::clear_color: case Action::clear_style: return !range && !icon.active();
        case Action::transmit: return !icon.active();
        case Action::receive: return !entity.value && !icon.active();
        }
        return false;
    }
    void apply(LocatorSettings& value) const {
        switch (action) {
        case Action::color: case Action::clear_color: value.icon.color = icon.color; break;
        case Action::style: case Action::clear_style: value.icon.style = icon.style; break;
        case Action::transmit:
            if (range == (entity.value ? 0. : LocatorSettings::limit)) value.transmit.reset();
            else value.transmit = range;
            break;
        case Action::receive:
            if (range == LocatorSettings::limit) value.receive.reset();
            else value.receive = range;
            break;
        }
    }
    bool operator==(const WaypointChange&) const = default;
};
} // namespace circuit::contracts
