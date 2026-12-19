// SPDX-License-Identifier: AGPL-3.0-only
#include "stew_components.hpp"
#include "storage_order.hpp"
#include <circuit/gameplay/effects.hpp>
#include <utility>

namespace circuit::server {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

// Official result recipes and both releases' saved stew effects omit 160.
constexpr std::int32_t default_ticks = 160;
} // namespace

std::optional<Bytes> stew_from_tag(const Tag& value, StewForm form) {
    if (value.type() != TagType::list || value.items().size() > 1024 ||
        (value.element() != TagType::compound && value.element() != TagType::end)) return {};
    Writer out;
    out.varint(static_cast<std::int32_t>(value.items().size()));
    for (const auto& entry : value.items()) {
        for (const auto& key : entry.keys())
            if (key != "id" && key != "duration" && !(key == "amplifier" && form == StewForm::command)) return {};
        const auto* id = entry.find("id");
        if (!id || id->type() != TagType::string) return {};
        const auto effect = gameplay::effects::id(id->text());
        if (!effect) return {};
        auto ticks = default_ticks;
        if (const auto* duration = entry.find("duration")) {
            if (duration->type() != TagType::int_ &&
                (form == StewForm::saved || (duration->type() != TagType::byte_ && duration->type() != TagType::short_ &&
                                             duration->type() != TagType::long_))) return {};
            if (!std::in_range<std::int32_t>(duration->integer())) return {};
            ticks = static_cast<std::int32_t>(duration->integer());
        }
        out.varint(*effect).varint(ticks);
    }
    return out.take();
}

std::optional<Tag> stew_to_tag(const ComponentCodec& codec, const contracts::ComponentPatch& patch,
                               const contracts::ComponentPatch::Added& part) {
    if (patch.protocol() != codec.protocol() || part.type != codec.type_id("suspicious_stew_effects")) return {};
    auto out = Tag::list(TagType::end);
    const auto names = gameplay::effects::names();
    for (const auto& e : codec.stew_effects_of(patch)) {
        if (e.effect < 0 || static_cast<std::size_t>(e.effect) >= names.size()) return {};
        auto entry = Tag::compound();
        entry.set("id", Tag::string("minecraft:" + std::string(names[e.effect])));
        if (e.duration != default_ticks) entry.set("duration", Tag::int_(e.duration));
        out.push(std::move(entry));
    }
    if (stew_from_tag(out, StewForm::saved) != part.value) return {};
    return storage_order(out, codec.protocol() == 769);
}

} // namespace circuit::server
