// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_locator.hpp"
#include "anvil_effects.hpp"

namespace circuit::server::anvil::locator {
namespace {
using Type = protocol::nbt::TagType;
constexpr std::string_view transmit = "minecraft:waypoint_transmit_range";
constexpr std::string_view receive = "minecraft:waypoint_receive_range";

std::string_view attribute(const Tag& entry) {
    const auto* id = entry.find("id");
    if (id && id->type() == Type::string) return id->text();
    return {};
}
} // namespace

std::expected<Decoded, std::string> read(const Tag& root, int protocol, bool player) {
    Decoded out;
    const auto* icon = root.find("locator_bar_icon");
    const auto* fields = root.find("attributes");
    if (!icon && !fields) return out;
    if (icon) {
        if (protocol != 772 || icon->type() != Type::compound) return std::unexpected("invalid locator_bar_icon");
        const auto* style = icon->find("style");
        const auto* color = icon->find("color");
        if (!style || style->type() != Type::string || !contracts::valid_storage_id(style->text()) ||
            (color && color->type() != Type::int_) || icon->keys().size() != (color ? 2u : 1u))
            return std::unexpected("invalid locator style or color");
        if (style->text() != "minecraft:default") out.settings.icon.style = style->text();
        if (color) out.settings.icon.color = static_cast<std::int32_t>(color->integer());
    }
    auto rest = Tag::list(Type::compound);
    bool sent = false, received = false;
    if (fields) {
        if (fields->type() != Type::list || (!fields->items().empty() && fields->element() != Type::compound))
            return std::unexpected("invalid attribute list");
        for (const auto& entry : fields->items()) {
            const auto key = attribute(entry);
            if (key != transmit && key != receive) {
                rest.push(entry);
                continue;
            }
            auto& seen = key == transmit ? sent : received;
            const auto* base = entry.find("base");
            const auto* modifiers = entry.find("modifiers");
            if (protocol != 772 || seen || !base || base->type() != Type::double_ || !std::isfinite(base->real()) ||
                entry.keys().size() != (modifiers ? 3u : 2u) || (key == receive && (!player || modifiers)))
                return std::unexpected("invalid locator range");
            seen = true;
            const double standard = player ? contracts::LocatorSettings::limit : 0.;
            if (base->real() != standard)
                (key == transmit ? out.settings.transmit : out.settings.receive) = base->real();
            if (modifiers) {
                auto effect = entry;
                effect.set("base", Tag::double_(standard));
                rest.push(std::move(effect));
            }
        }
    }
    if (!icon && !sent && !received) return out;
    auto& result = out.normalized.emplace(Tag::compound());
    for (std::size_t i = 0; i < root.keys().size(); ++i) {
        const auto& key = root.keys()[i];
        if (key == "locator_bar_icon") continue;
        if (key != "attributes" || (!sent && !received)) result.set(key, root.items()[i]);
        // A creature without attributes of its own saves an untyped empty list.
        else result.set(key, rest.items().empty() ? Tag::list(Type::end) : std::move(rest));
    }
    return out;
}

void write(Tag& root, const contracts::LocatorSettings& value) {
    if (value.icon.active()) {
        auto icon = Tag::compound();
        if (value.icon.color) icon.set("color", Tag::int_(*value.icon.color));
        icon.set("style", Tag::string(std::string(value.icon.resource())));
        root.set("locator_bar_icon", std::move(icon));
    }
    if (!value.transmit && !value.receive) return;
    auto attributes = Tag::list(Type::compound);
    bool sent = false, received = false;
    if (const auto* current = root.find("attributes")) {
        for (auto entry : current->items()) {
            const auto name = attribute(entry);
            if (name == transmit && value.transmit) {
                entry.set("base", Tag::double_(*value.transmit));
                sent = true;
            } else if (name == receive && value.receive) {
                entry.set("base", Tag::double_(*value.receive));
                received = true;
            }
            attributes.push(std::move(entry));
        }
    }
    if (value.transmit && !sent)
        attributes.push(saved_effects::attribute("waypoint_transmit_range", *value.transmit, {}));
    if (value.receive && !received)
        attributes.push(saved_effects::attribute("waypoint_receive_range", *value.receive, {}));
    root.set("attributes", std::move(attributes));
}
} // namespace circuit::server::anvil::locator
