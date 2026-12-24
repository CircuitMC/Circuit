// SPDX-License-Identifier: AGPL-3.0-only
#include "potion_components.hpp"
#include "consumption_actions.hpp"
#include <circuit/gameplay/items.hpp>
#include "storage_order.hpp"
#include <circuit/contracts/text.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/potions.hpp>
#include <algorithm>
#include <bit>
#include <utility>

namespace circuit::server {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;
using contracts::ComponentPatch;

std::string qualified(std::string_view name) {
    return (name.contains(':') ? "" : "minecraft:") + std::string(name);
}

bool fields(const Tag& value, std::initializer_list<std::string_view> accepted) {
    if (value.type() != TagType::compound) return false;
    for (const auto& key : value.keys())
        if (std::find(accepted.begin(), accepted.end(), key) == accepted.end()) return false;
    return true;
}

std::optional<bool> flag(const Tag& effect, std::string_view key, bool fallback) {
    const auto* part = effect.find(key);
    if (!part) return fallback;
    if (part->type() != TagType::byte_ || (part->integer() != 0 && part->integer() != 1)) return {};
    return part->integer() != 0;
}

} // namespace

PotionForm potion_form(std::uint16_t item, bool saved) noexcept {
    using namespace gameplay::items;
    if (item == splash_potion || item == lingering_potion || item == tipped_arrow || item == arrow || item == spectral_arrow)
        return saved ? PotionForm::saved : PotionForm::command;
    return saved ? PotionForm::drink_saved : PotionForm::drink_command;
}

std::optional<Bytes> potion_from_tag(const Tag& input, PotionForm form) {
    const bool saved = form == PotionForm::saved || form == PotionForm::drink_saved;
    const bool drink = form == PotionForm::drink_command || form == PotionForm::drink_saved;
    const bool shorthand = !saved && input.type() == TagType::string;
    if (!shorthand && !fields(input, {"potion", "custom_color", "custom_effects", "custom_name"})) return {};
    Writer w;
    const auto* base = shorthand ? &input : input.find("potion");
    w.boolean(base != nullptr);
    if (base) {
        if (base->type() != TagType::string) return {};
        const auto id = gameplay::potions::id(qualified(base->text()));
        if (!id) return {};
        w.varint(static_cast<std::int32_t>(*id));
    }
    const auto* color = input.find("custom_color");
    w.boolean(color != nullptr);
    if (color) {
        if (color->type() != TagType::int_) return {};
        w.i32(static_cast<std::int32_t>(color->integer()));
    }
    if (const auto* list = input.find("custom_effects")) {
        if (list->type() != TagType::list || list->items().size() > 1024 ||
            (list->element() != TagType::compound && list->element() != TagType::end)) return {};
        w.varint(static_cast<std::int32_t>(list->items().size()));
        for (const auto& raw : list->items()) {
            std::optional<Tag> normalized;
            if (form == PotionForm::drink_command) {
                normalized = item_consumption::potion_level(raw);
                if (!normalized) return {};
            }
            const auto& item = normalized ? *normalized : raw;
            if (!fields(item, {"id", "amplifier", "duration", "ambient", "show_particles", "show_icon"})) return {};
            const auto* name = item.find("id");
            const auto* ticks = item.find("duration");
            const auto* level = item.find("amplifier");
            if (!name || name->type() != TagType::string || (ticks && ticks->type() != TagType::int_) ||
                (!drink && (!ticks || ticks->integer() <= 0))) return {};
            int amplifier{};
            if (level) {
                if ((saved || drink) && level->type() == TagType::byte_) amplifier = static_cast<std::uint8_t>(level->integer());
                else if (form == PotionForm::command && level->type() == TagType::int_ && std::in_range<std::uint8_t>(level->integer()))
                    amplifier = static_cast<int>(level->integer());
                else return {};
            }
            const auto id = gameplay::effects::id(name->text());
            const auto ambient = flag(item, "ambient", false);
            const auto particles = flag(item, "show_particles", true);
            const auto icon = flag(item, "show_icon", particles.value_or(true));
            if (!id || !ambient || !particles || !icon) return {};
            w.varint(*id).varint(amplifier)
                .varint(ticks ? static_cast<std::int32_t>(ticks->integer()) : 0).boolean(*ambient)
                .boolean(*particles).boolean(*icon).boolean(false);
        }
    } else w.varint(0);
    const auto* suffix = input.find("custom_name");
    w.boolean(suffix != nullptr);
    if (suffix) {
        if (suffix->type() != TagType::string || !contracts::utf16_length(suffix->text(), max_string_units) ||
            (saved && nbt::to_modified_utf8(suffix->text()).size() > 65535)) return {};
        w.string(suffix->text());
    }
    return w.take();
}

std::optional<Tag> potion_to_tag(const ComponentCodec& codec, const ComponentPatch& patch,
                                 const ComponentPatch::Added& part, PotionForm form) {
    if (part.type != codec.type_id("potion_contents")) return {};
    const bool saved = form == PotionForm::saved || form == PotionForm::drink_saved;
    const bool drink = form == PotionForm::drink_command || form == PotionForm::drink_saved;
    const auto contents = codec.potion_contents_of(patch, drink ? ComponentCodec::PotionUse::drink
                                                              : ComponentCodec::PotionUse::projectile);
    if (!contents) return {};
    auto result = Tag::compound();
    if (contents->potion) {
        if (*contents->potion >= gameplay::potions::names().size()) return {};
        result.set("potion", Tag::string(std::string(gameplay::potions::names()[*contents->potion])));
    }
    if (contents->color) result.set("custom_color", Tag::int_(*contents->color));
    if (!contents->effects.empty()) {
        auto list = Tag::list(TagType::compound);
        for (const auto& e : contents->effects) {
            if (e.effect < 0 || static_cast<std::size_t>(e.effect) >= gameplay::effects::names().size()) return {};
            auto entry = Tag::compound();
            if (saved) entry.set("show_icon", Tag::boolean(e.icon));
            entry.set("id", Tag::string(qualified(gameplay::effects::names()[e.effect])));
            if (e.amplifier) {
                const auto byte = std::bit_cast<std::int8_t>(static_cast<std::uint8_t>(e.amplifier));
                entry.set("amplifier", saved ? Tag::byte(byte) : Tag::int_(e.amplifier));
            }
            if (e.duration) entry.set("duration", Tag::int_(e.duration));
            if (e.ambient) entry.set("ambient", Tag::boolean(true));
            if (!e.particles) entry.set("show_particles", Tag::boolean(false));
            if (!saved && (e.icon != e.particles || !e.icon)) entry.set("show_icon", Tag::boolean(e.icon));
            list.push(std::move(entry));
        }
        result.set("custom_effects", std::move(list));
    }
    if (contents->custom_name) result.set("custom_name", Tag::string(*contents->custom_name));
    if (potion_from_tag(result, form) != part.value) return {};
    if (saved) return storage_order(result, codec.protocol() == 769);
    return result;
}

} // namespace circuit::server
