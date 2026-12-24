// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_program.hpp"
#include "item_text.hpp"
#include <circuit/gameplay/effects.hpp>

namespace circuit::server::rewards {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using Patch = contracts::ComponentPatch;

Tag literal(const Json& v) {
    switch (v.kind()) {
    case Json::Kind::string: return Tag::string(v.as_string());
    case Json::Kind::boolean: return Tag::boolean(v.as_bool());
    case Json::Kind::number: {
        const auto f = v.as_number();
        if (std::trunc(f) == f && f >= -2147483648. && f <= 2147483647.) return Tag::int_(static_cast<int>(f));
        require(std::isfinite(f));
        return Tag::double_(f);
    }
    case Json::Kind::object: {
        auto out = Tag::compound();
        for (const auto& [name, value] : v.members()) out.set(name, literal(value));
        return out;
    }
    case Json::Kind::array: {
        auto out = Tag::list(TagType::end);
        for (const auto& value : v.items()) {
            auto part = literal(value);
            require(out.element() == TagType::end || out.element() == part.type());
            out.push(std::move(part));
        }
        return out;
    }
    default: throw Unavailable{};
    }
}

struct Part {
    const protocol::ComponentCodec* codec;
    std::uint16_t type;
    void set(Draft& draft, protocol::Bytes bytes) const {
        auto value = Patch::make(codec->protocol(), {{type, std::move(bytes)}}, {}, {});
        auto patch = codec->with_component_from(draft.item.components, value, codec->type_name(type));
        require(patch.has_value());
        draft.item.components = std::move(*patch);
    }
};
Part part(const protocol::ComponentCodec& codec, std::string_view name) {
    const auto id = codec.type_id(name);
    require(id.has_value());
    return {&codec, *id};
}

// `structured` marks a name written as a text component. In a component
// table 1.21.4 writes the same text as a string of JSON.
Modifier fixed(const protocol::ComponentCodec& codec, const protocol::ComponentContext& ctx,
               std::string_view name, const Json& value, bool structured = false) {
    const auto target = part(codec, name);
    const auto field = codec.type_name(target.type);
    require(field != "max_damage" && field != "max_stack_size" && field != "damage");
    protocol::Bytes bytes;
    if (field == "item_name" || field == "custom_name") {
        const auto text = item_metadata::display_text(value, codec.protocol());
        auto data = item_metadata::text_value(codec, target.type, text, ctx, structured);
        require(data.has_value());
        bytes = std::move(*data);
    } else {
        auto raw = literal(value);
        auto encoded = codec.from_save(target.type, raw, ctx);
        require(encoded.has_value());
        bytes = std::move(*encoded);
    }
    return [target, bytes = std::move(bytes)](Draw&, Draft& s) { target.set(s, bytes); };
}
} // namespace

Modifier Compiler::component(const Json& node, std::string_view kind, int depth) {
    if (kind == "exploration_map") {
        // All three bundled treasure pools select the same unclaimed
        // or previously referenced target. The next modifier names it.
        fields(node, {"function", "conditions", "destination", "decoration", "zoom", "search_radius", "skip_existing_chunks"});
        require(key(field(node, "decoration")) == "minecraft:red_x" && integer(field(node, "zoom"), 1, 1) == 1 &&
                !flag(node, "skip_existing_chunks", true));
        if (node.find("destination")) require(key(field(node, "destination")) == "minecraft:on_treasure_maps");
        if (node.find("search_radius")) require(integer(field(node, "search_radius"), 50, 50) == 50);
        return [](Draw& d, Draft& s) {
            if (s.item.item != gameplay::items::map || !d.context.treasure_map) return;
            if (auto components = d.context.treasure_map())
                s.item = {gameplay::items::filled_map, 1, 0, std::move(*components)};
        };
    }
    if (kind == "set_ominous_bottle_amplifier") {
        fields(node, {"function", "conditions", "amplifier"});
        return [target = part(codec, "ominous_bottle_amplifier"),
                n = number(field(node, "amplifier"), depth + 1)](Draw& d, Draft& s) {
            protocol::Writer writer;
            writer.varint(std::clamp(static_cast<int>(n(d, true)), 0, 4));
            target.set(s, writer.take());
        };
    }
    if (kind == "set_instrument") {
        fields(node, {"function", "conditions", "options"});
        const auto target = part(codec, "instrument");
        std::vector<protocol::Bytes> values;
        for (const auto& id : ids("instrument", field(node, "options"))) {
            auto data = codec.from_save(target.type, Tag::string(id), context);
            require(data.has_value());
            values.push_back(std::move(*data));
        }
        require(!values.empty());
        return [values = std::move(values), target](Draw& d, Draft& s) {
            target.set(s, values[d.random.next_int(static_cast<int>(values.size()))]);
        };
    }
    if (kind == "set_stew_effect") {
        fields(node, {"function", "conditions", "effects"});
        const auto& effects = field(node, "effects");
        require(effects.kind() == Json::Kind::array);
        const auto target = part(codec, "suspicious_stew_effects");
        std::vector<std::pair<std::uint8_t, Number>> values;
        for (const auto& entry : effects.items()) {
            fields(entry, {"type", "duration"});
            const auto id = gameplay::effects::id(key(field(entry, "type")));
            require(id.has_value());
            values.emplace_back(*id, number(field(entry, "duration"), depth + 1));
        }
        return [values = std::move(values), target](Draw& d, Draft& s) {
            if (s.item.item != gameplay::items::suspicious_stew || values.empty()) return;
            const auto& [id, n] = values[d.random.next_int(static_cast<int>(values.size()))];
            const auto ticks = static_cast<int>(n(d, true)) * (gameplay::effects::instant(id) ? 1 : 20);
            const auto existing = target.codec->stew_effects_of(s.item.components);
            require(existing.size() < 1024);
            protocol::Writer writer;
            writer.varint(static_cast<int>(existing.size() + 1));
            for (const auto& e : existing) writer.varint(e.effect).varint(e.duration);
            writer.varint(id).varint(ticks);
            target.set(s, writer.take());
        };
    }
    if (kind == "set_name") {
        fields(node, {"function", "conditions", "target", "name"});
        const auto* name = node.string("target");
        require(!node.find("target") || (name && (*name == "custom_name" || *name == "item_name")));
        return fixed(codec, context, name ? *name : "custom_name", field(node, "name"), true);
    }
    if (kind == "set_components") {
        fields(node, {"function", "conditions", "components"});
        const auto& components = field(node, "components");
        require(components.kind() == Json::Kind::object);
        Modifiers edits;
        for (const auto& [name, value] : components.members())
            edits.push_back(fixed(codec, context, key(name), value));
        return [edits = std::move(edits)](Draw& d, Draft& s) { apply(d, s, edits); };
    }
    throw Unavailable{};
}

} // namespace circuit::server::rewards
