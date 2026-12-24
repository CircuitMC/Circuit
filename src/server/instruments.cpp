// SPDX-License-Identifier: AGPL-3.0-only
#include "instruments.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <cmath>
#include <limits>
#include <map>

namespace circuit::server {
namespace {
using auth::Json;
using contracts::ComponentPatch;
using contracts::Instrument;
using protocol::nbt::Tag;

std::optional<float> number(const Json* field) {
    if (!field || field->kind() != Json::Kind::number) return {};
    const double value = field->as_number();
    if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) return {};
    return static_cast<float>(value);
}

std::optional<Tag> definition(std::string_view body) {
    const auto json = Json::parse(body);
    if (!json) return {};
    const auto* sound = json->find("sound_event");
    const auto* text = json->find("description");
    const auto duration = number(json->find("use_duration")), range = number(json->find("range"));
    if (!sound || !text || !duration || !range) return {};
    auto out = Tag::compound();
    if (sound->kind() == Json::Kind::string) {
        out.set("sound_event", Tag::string(sound->as_string()));
    } else if (const auto* name = sound->string("sound_id")) {
        auto event = Tag::compound();
        event.set("sound_id", Tag::string(*name));
        if (const auto* fixed = sound->find("range")) {
            const auto r = number(fixed);
            if (!r) return {};
            event.set("range", Tag::float_(*r));
        }
        out.set("sound_event", std::move(event));
    } else return {};
    out.set("use_duration", Tag::float_(*duration));
    out.set("range", Tag::float_(*range));
    if (text->kind() == Json::Kind::string) out.set("description", Tag::string(text->as_string()));
    else if (const auto* key = text->string("translate")) {
        auto desc = Tag::compound();
        desc.set("translate", Tag::string(*key));
        out.set("description", std::move(desc));
    } else if (const auto* literal = text->string("text")) out.set("description", Tag::string(*literal));
    else return {};
    return out;
}

struct Instruments {
    const protocol::ComponentCodec* codec{};
    std::uint16_t type{};
    std::map<std::string, Instrument, std::less<>> names;
    std::map<std::int32_t, Instrument> ids;

    std::optional<Instrument> named(std::string_view name) const {
        const auto it = names.find(name);
        if (it == names.end()) return {};
        return it->second;
    }

    std::optional<Instrument> resolve(const ComponentPatch& source, std::span<const std::byte> bytes) const {
        protocol::Reader reader(bytes);
        if (codec->protocol() == 772) {
            const auto holder = reader.boolean();
            if (!holder) return {};
            if (!*holder) {
                const auto name = reader.identifier();
                if (!name || reader.remaining()) return {};
                return named(*name);
            }
        }
        const auto id = reader.varint();
        if (!id || *id < 0) return {};
        if (*id) {
            const auto it = ids.find(*id - 1);
            if (it == ids.end() || reader.remaining()) return {};
            return it->second;
        }
        // Both registered definitions and inline overrides use the same
        // checked holder. Keep its owner so the views survive slot changes.
        const auto saved = codec->to_save(type, bytes, {});
        if (!saved || !saved->find("use_duration") || !saved->find("range")) return {};
        auto rest = reader.rest();
        const auto sound = contracts::item_sound(codec->protocol(), rest);
        if (!sound) return {};
        // A positive finite duration can exceed the signed tick count.
        // Both observed cooldown packets saturate before the timer starts.
        constexpr auto maximum = std::numeric_limits<std::int32_t>::max();
        const auto seconds = static_cast<float>(saved->find("use_duration")->real());
        const auto ticks = static_cast<double>(seconds) * 20.0 >= maximum
            ? maximum : static_cast<std::int32_t>(seconds * 20.f);
        return Instrument{*sound, ticks, static_cast<float>(saved->find("range")->real()), source};
    }

    std::optional<Instrument> operator()(const contracts::ItemStack& stack) const {
        if (stack.empty() || stack.item != gameplay::items::goat_horn) return {};
        const auto& patch = stack.components;
        if (!patch.empty() && patch.protocol() != codec->protocol()) return {};
        // Only the later stack prototype contains a removable instrument.
        if (codec->protocol() == 772 && contracts::removes_instrument(patch)) return {};
        for (const auto& part : patch.added())
            if (part.type == type) return resolve(patch, part.value);
        return named("minecraft:ponder_goat_horn");
    }
};
} // namespace

void bind_instruments(gameplay::GameData& game, const data::DataPacks& packs, const protocol::ComponentCodec& codec,
                      const protocol::ComponentContext& context) {
    const auto* definitions = packs.resources("instrument");
    const auto type = codec.type_id("instrument");
    if (!definitions || !type || !context.id_of) return;
    Instruments instruments{&codec, *type, {}, {}};
    for (const auto& [name, body] : *definitions) {
        const auto id = context.id_of("instrument", name);
        if (!id || *id >= std::numeric_limits<std::int32_t>::max()) continue;
        const auto tag = definition(body);
        if (!tag) continue;
        auto bytes = codec.from_save(*type, *tag, context);
        if (!bytes) continue;
        const auto source = ComponentPatch::make(codec.protocol(), {{*type, std::move(*bytes)}}, {}, {});
        auto entry = instruments.resolve(source, source.added().front().value);
        if (!entry) continue;
        instruments.ids.emplace(static_cast<std::int32_t>(*id), *entry);
        instruments.names.emplace(name, std::move(*entry));
    }
    for (unsigned loud : {0u,1u}) {
        const auto tag = loud ? "minecraft:screaming_goat_horns" : "minecraft:regular_goat_horns";
        const auto* names = packs.tag("instrument",tag);
        if (!names) continue;
        for (const auto& name : *names) {
            if (!instruments.names.contains(name)) continue;
            if (codec.protocol() == 772 && name == "minecraft:ponder_goat_horn") {
                game.goat_horns[loud].emplace_back();
                continue;
            }
            auto bytes = codec.from_save(*type,Tag::string(name),context);
            if (!bytes) continue;
            game.goat_horns[loud].push_back(ComponentPatch::make(codec.protocol(),{{*type,std::move(*bytes)}},{},{}));
        }
    }
    game.instrument_of = std::move(instruments);
}

} // namespace circuit::server
