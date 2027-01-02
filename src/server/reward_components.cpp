// SPDX-License-Identifier: AGPL-3.0-only
#include "item_argument.hpp"
#include "reward_program.hpp"
#include "item_text.hpp"
#include "text_component.hpp"
#include <circuit/gameplay/effects.hpp>

namespace circuit::server::rewards {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using Patch = contracts::ComponentPatch;

} // namespace

std::optional<Tag> typed_value(const Json& v) {
    const auto* written = v.kind() == Json::Kind::object && v.members().size() == 1 ? v.string(text::typed_number) : nullptr;
    if (!written) return {};
    auto value = storage_literal(*written, true);
    require(value.has_value());
    return value;
}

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
        if (auto number = typed_value(v)) return std::move(*number);
        auto out = Tag::compound();
        for (const auto& [name, value] : v.members()) out.set(name, literal(value));
        return out;
    }
    case Json::Kind::array: {
        // Whole numbers among others are numbers of the same kind.
        std::vector<Tag> parts;
        for (const auto& value : v.items()) parts.push_back(literal(value));
        const auto number = [](const Tag& part) { return part.type() == TagType::int_ || part.type() == TagType::double_; };
        if (std::ranges::all_of(parts, number) && std::ranges::any_of(parts, [](const Tag& part) { return part.type() == TagType::double_; }))
            for (auto& part : parts)
                if (part.type() == TagType::int_) part = Tag::double_(static_cast<double>(part.integer()));
        return storage_list(std::move(parts));
    }
    default: throw Unavailable{};
    }
}

namespace {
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

} // namespace

Modifier Compiler::component(const Json& node, std::string_view kind, int depth) {
    if (kind == "exploration_map") {
        // All three bundled treasure pools select the same unclaimed
        // or previously referenced target. The next modifier names it.
        fields(node, {"function", "conditions", "destination", "decoration", "zoom", "search_radius", "skip_existing_chunks"});
        const auto is = [&](const char* name, const Json* value, auto test) {
            return !value ? std::string_view(name) != "zoom" && std::string_view(name) != "decoration" : test(*value);
        };
        const bool treasure = !flag(node, "skip_existing_chunks", true) &&
            is("decoration", node.find("decoration"), [](const Json& v) { return key(v) == "minecraft:red_x"; }) &&
            is("destination", node.find("destination"), [](const Json& v) { return key(v) == "minecraft:on_treasure_maps"; }) &&
            is("zoom", node.find("zoom"), [](const Json& v) { return v.as_number() == 1; }) &&
            is("search_radius", node.find("search_radius"), [](const Json& v) { return v.as_number() == 50; });
        return [treasure](Draw& d, Draft& s) {
            // Maps to other structures cannot be made yet. They stay plain
            // maps, as on the official servers when no structure is found.
            if (!treasure || s.item.item != gameplay::items::map || !d.context.treasure_map) return;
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
        const auto* effects = node.find("effects"); // without any, the stew stays as it is
        require(!effects || effects->kind() == Json::Kind::array);
        const auto target = part(codec, "suspicious_stew_effects");
        std::vector<std::pair<std::uint8_t, Number>> values;
        if (effects) for (const auto& entry : effects->items()) {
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
        fields(node, {"function", "conditions", "target", "name", "entity"});
        const auto* target = node.string("target");
        require(!node.find("target") || (target && (*target == "custom_name" || *target == "item_name")));
        const auto* name = node.find("name");
        if (!name) return [](Draw&, Draft&) {};
        const std::string field = target ? *target : "custom_name";
        const auto type = *codec.type_id(field);
        auto text = item_text(*name, node.find("entity"), tables);
        if (text.reader) return [parts = kit(), field, type, text = std::move(text)](Draw& d, Draft& s) {
            auto value = item_metadata::text_value(parts->codec, type, text.shown(d), parts->context, true);
            require(value.has_value());
            set_component(*parts, s.item, field, std::move(*value));
        };
        auto value = item_metadata::text_value(codec, type, text.form, context, true);
        require(value.has_value());
        return [parts = kit(), field, value = std::move(*value)](Draw&, Draft& s) {
            set_component(*parts, s.item, field, value);
        };
    }
    return edit(node, kind, depth);
}

} // namespace circuit::server::rewards
