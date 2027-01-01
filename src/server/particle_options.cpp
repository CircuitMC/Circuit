// SPDX-License-Identifier: AGPL-3.0-only
#include "particle_options.hpp"
#include "item_argument.hpp"
#include "predicate_snbt.hpp"
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <vector>

namespace circuit::server::particle_options {
namespace {
using protocol::Writer;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
template <class T>
using Result = std::expected<T, std::string>;
using std::unexpected;

struct Entry {
    std::string_view name;
    std::int32_t older, newer;
};
// Numbers of both registries (reports/registries.json).
constexpr Entry types[]{
    {"block", 1, 1}, {"block_marker", 2, 2}, {"dust", 13, 13}, {"dust_color_transition", 14, 14}, {"entity_effect", 20, 20},
    {"falling_dust", 28, 28}, {"tinted_leaves", -1, 35}, {"sculk_charge", 36, 37}, {"item", 45, 46}, {"vibration", 46, 47},
    {"trail", 47, 48}, {"shriek", 101, 102}, {"dust_pillar", 107, 108}, {"block_crumble", 111, 112},
};

bool number(const Tag& tag) { return tag.type() >= TagType::byte_ && tag.type() <= TagType::double_; }
double value_of(const Tag& tag) { return tag.type() == TagType::float_ || tag.type() == TagType::double_ ? tag.real() : static_cast<double>(tag.integer()); }
std::int32_t whole(const Tag& tag) {
    if (tag.type() != TagType::float_ && tag.type() != TagType::double_) return static_cast<std::int32_t>(tag.integer());
    return static_cast<std::int32_t>(std::clamp(std::floor(tag.real()), -2147483648.0, 2147483647.0));
}
std::string shown(const Tag& tag, bool modern) { return macro_snbt(tag, modern).value_or("?"); }
std::string shown(float value) {
    auto text = shown(Tag::float_(value), true);
    if (text.ends_with('f')) text.pop_back();
    return text;
}

// The numbers of a list or an array with exactly `size` of them.
Result<std::vector<double>> numbers(const Tag& tag, std::size_t size, bool modern) {
    std::vector<double> out;
    if (tag.type() == TagType::int_array || tag.type() == TagType::byte_array || tag.type() == TagType::long_array) {
        for (const auto value : tag.array()) out.push_back(static_cast<double>(value));
    } else if (tag.type() == TagType::list) {
        for (const auto& item : tag.items()) {
            const auto& element = modern ? storage_element(item) : item;
            if (!number(element)) return unexpected("Not a number");
            out.push_back(value_of(element));
        }
    } else return unexpected("Not a list: " + shown(tag, modern));
    if (out.size() != size) return unexpected(std::format("Input is not a list of {} elements", size));
    return out;
}

// A number, or a list of parts between zero and one. Parts beyond that run
// into the next higher part.
Result<std::int32_t> color(const Tag& tag, bool alpha, bool modern) {
    if (number(tag)) return whole(tag);
    const auto parts = numbers(tag, alpha ? 4 : 3, modern);
    if (!parts) return unexpected("Failed to parse either. First: Not a number; Second: " + parts.error());
    const auto byte = [&](std::size_t at) {
        const auto scaled = std::floor(static_cast<float>((*parts)[at]) * 255.f);
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::clamp(scaled, -2147483648.f, 2147483520.f)));
    };
    return static_cast<std::int32_t>((alpha ? byte(3) : 255u) << 24 | byte(0) << 16 | byte(1) << 8 | byte(2));
}

Result<float> decimal(const Tag& tag) {
    if (!number(tag)) return unexpected("Not a number");
    return static_cast<float>(value_of(tag));
}
Result<float> scale(const Tag& tag) {
    const auto value = decimal(tag);
    if (value && !(*value >= .01f && *value <= 4.f))
        return unexpected("Value must be within range [0.01;4.0]: " + shown(*value));
    return value;
}
Result<std::int32_t> integer(const Tag& tag) {
    if (!number(tag)) return unexpected("Not a number");
    return whole(tag);
}

// A name in a registry. The error is the one of its text form.
Result<std::string> resource(const Tag& tag) {
    if (tag.type() != TagType::string) return unexpected("Not a string");
    const auto& text = tag.text();
    const auto colon = text.find(':');
    const auto space = colon == text.npos || !colon ? std::string("minecraft") : text.substr(0, colon);
    const auto path = colon == text.npos ? text : text.substr(colon + 1);
    const auto full = space + ":" + path;
    constexpr std::string_view allowed = "abcdefghijklmnopqrstuvwxyz0123456789_.-";
    if (space.find_first_not_of(allowed) != space.npos)
        return unexpected(std::format("Not a valid resource location: {} Non [a-z0-9_.-] character in namespace of location: {}", text, full));
    if (path.find_first_not_of(std::string(allowed) + "/") != path.npos)
        return unexpected(std::format("Not a valid resource location: {} Non [a-z0-9/._-] character in path of location: {}", text, full));
    return full;
}
std::string missing_entry(std::string_view registry, std::string_view name) {
    return std::format("Unknown registry key in ResourceKey[minecraft:root / minecraft:{}]: {}", registry, name);
}
std::string either(std::string_view first, std::string_view second) {
    return std::format("Failed to parse either. First: {}; Second: {}", first, second);
}

struct Encoder {
    std::int32_t protocol;
    const protocol::ComponentContext& context;
    const protocol::ContentTables& tables = *protocol::ContentTables::for_protocol(protocol);
    bool modern = protocol >= 770;

    Result<std::int32_t> block(const Tag& tag) const {
        if (tag.type() != TagType::compound) {
            const auto name = resource(tag);
            const auto state = name ? tables.default_state(*name) : std::nullopt;
            if (state) return *state;
            return unexpected(either("Not a map: " + shown(tag, modern), name ? missing_entry("block", *name) : name.error()));
        }
        const auto* id = tag.find("Name");
        if (!id) return unexpected(either("Input does not contain a key [Name]: MapLike[" + shown(tag, modern) + "]", "Not a string"));
        const auto name = resource(*id);
        auto state = name ? tables.default_state(*name) : std::nullopt;
        if (!state) return unexpected(either(name ? missing_entry("block", *name) : name.error(), "Not a string"));
        // An unknown property or value leaves the default in place.
        const auto* given = tag.find("Properties");
        if (!given || given->type() != TagType::compound) return *state;
        std::vector<protocol::Property> kept;
        for (std::size_t i = 0; i < given->keys().size(); ++i) {
            if (given->items()[i].type() != TagType::string) continue;
            kept.push_back({given->keys()[i], given->items()[i].text()});
            if (const auto next = tables.state_id(*name, kept)) state = next;
            else kept.pop_back();
        }
        return *state;
    }

    // The particle shows one item, whatever count was given.
    Result<protocol::Bytes> item(const Tag& tag) const {
        const bool map = tag.type() == TagType::compound;
        const auto fault = [&](std::string error) {
            return unexpected(map ? std::move(error) : either("Not a map: " + shown(tag, modern), error));
        };
        const auto* id = map ? tag.find("id") : &tag;
        if (!id) return fault("No key id in MapLike[" + shown(tag, modern) + "]");
        const auto name = resource(*id);
        if (!name) return fault(name.error());
        const auto number = tables.item_id(*name);
        if (!number) return fault(missing_entry("item", *name));
        if (*name == "minecraft:air") return fault("Item must not be minecraft:air");
        struct Part {
            std::uint16_t type;
            protocol::Bytes value;
        };
        std::vector<Part> added;
        std::vector<std::uint16_t> removed;
        const auto* codec = protocol::ComponentCodec::for_protocol(protocol);
        if (const auto* given = map ? tag.find("components") : nullptr; given && given->type() == TagType::compound) {
            for (std::size_t i = 0; i < given->keys().size(); ++i) {
                std::string_view key = given->keys()[i];
                const bool without = key.starts_with('!');
                if (without) key.remove_prefix(1);
                if (key.starts_with("minecraft:")) key.remove_prefix(10);
                const auto type = codec->type_id(key);
                if (!type) {
                    const auto unknown = std::format("No component with type: '{}'", given->keys()[i]);
                    return fault(std::format("{}; {} missed input: {}", unknown, unknown, shown(*given, modern)));
                }
                if (without) {
                    removed.push_back(*type);
                    continue;
                }
                // Circuit keeps wear outside the components, so the older
                // release has no form of it there.
                const auto& item = given->items()[i];
                if (key == "damage" && !modern && particle_options::number(item) && whole(item) >= 0) {
                    added.push_back({*type, Writer().varint(whole(item)).take()});
                    continue;
                }
                auto value = codec->from_save(*type, item, context);
                if (!value) return fault(std::move(value.error()));
                added.push_back({*type, std::move(*value)});
            }
        }
        Writer out;
        out.varint(1).varint(*number).varint(static_cast<std::int32_t>(added.size())).varint(static_cast<std::int32_t>(removed.size()));
        for (const auto& part : added) out.varint(part.type).raw(part.value);
        for (const auto type : removed) out.varint(type);
        return out.take();
    }

    // Where a vibration flies to.
    Result<protocol::Bytes> destination(const Tag& tag) const {
        if (tag.type() != TagType::compound) return unexpected("Not a map: " + shown(tag, modern));
        const auto* kind = tag.find("type");
        if (!kind) return unexpected("Input does not contain a key [type]: MapLike[" + shown(tag, modern) + "]");
        const auto name = resource(*kind);
        if (!name) return unexpected(name.error());
        if (*name == "minecraft:entity") return unexpected("Entity position sources are not allowed");
        if (*name != "minecraft:block") return unexpected(missing_entry("position_source_type", *name));
        const auto* place = tag.find("pos");
        if (!place) return unexpected("No key pos in MapLike[" + shown(tag, modern) + "]");
        const auto at = numbers(*place, 3, modern);
        if (!at) return unexpected(at.error());
        const auto cell = [&](std::size_t i, double limit) {
            return static_cast<std::int32_t>(std::clamp(std::floor((*at)[i]), -limit, limit - 1));
        };
        return Writer().varint(0).position({cell(0, 33554432), cell(1, 2048), cell(2, 33554432)}).take();
    }
};

// Every option is read before an error is reported, the last one first.
class Fields {
public:
    Fields(const Tag& map, bool modern) : map_(map), modern_(modern) {}
    template <class Read, class Write>
    Fields& field(std::string_view key, Read read, Write write) {
        const auto* given = map_.type() == TagType::compound ? map_.find(key) : nullptr;
        if (!given) {
            errors_.push_back(std::format("No key {} in MapLike[{}]", key, map_.type() == TagType::compound ? shown(map_, modern_) : "{}"));
            return *this;
        }
        auto value = read(*given);
        if (!value) errors_.push_back(std::move(value.error()));
        else write(out_, *value);
        return *this;
    }
    Result<protocol::Bytes> take() {
        if (errors_.empty()) return out_.take();
        std::string all;
        for (auto i = errors_.size(); i-- > 0;) all += (all.empty() ? "" : "; ") + errors_[i];
        return unexpected(std::move(all));
    }

private:
    const Tag& map_;
    bool modern_;
    Writer out_;
    std::vector<std::string> errors_;
};
} // namespace

std::optional<std::int32_t> type(std::int32_t protocol, std::string_view name) {
    if (!name.starts_with("minecraft:")) return {};
    name.remove_prefix(10);
    const auto entry = std::ranges::find(types, name, &Entry::name);
    if (entry == std::end(types)) return {};
    const auto id = protocol >= 770 ? entry->newer : entry->older;
    return id < 0 ? std::nullopt : std::optional{id};
}

std::expected<protocol::Bytes, std::string> encode(std::int32_t protocol, std::string_view name, const Tag& options,
                                                   const protocol::ComponentContext& context) {
    const Encoder read{protocol, context};
    const bool modern = read.modern;
    name.remove_prefix(std::min<std::size_t>(name.size(), 10));
    Fields fields(options, modern);
    const auto i32 = [](Writer& out, std::int32_t value) { out.i32(value); };
    const auto f32 = [](Writer& out, float value) { out.f32(value); };
    const auto varint = [](Writer& out, std::int32_t value) { out.varint(value); };
    const auto raw = [](Writer& out, const protocol::Bytes& value) { out.raw(value); };
    const auto rgb = [&](const Tag& tag) { return color(tag, false, modern); };
    const auto argb = [&](const Tag& tag) { return color(tag, true, modern); };
    if (name == "block" || name == "block_marker" || name == "falling_dust" || name == "dust_pillar" || name == "block_crumble")
        fields.field("block_state", [&](const Tag& tag) { return read.block(tag); }, varint);
    else if (name == "item") fields.field("item", [&](const Tag& tag) { return read.item(tag); }, raw);
    else if (name == "dust") fields.field("color", rgb, i32).field("scale", scale, f32);
    else if (name == "dust_color_transition") fields.field("from_color", rgb, i32).field("to_color", rgb, i32).field("scale", scale, f32);
    else if (name == "entity_effect" || name == "tinted_leaves") fields.field("color", argb, i32);
    else if (name == "sculk_charge") fields.field("roll", decimal, f32);
    else if (name == "shriek") fields.field("delay", integer, varint);
    else if (name == "vibration")
        fields.field("destination", [&](const Tag& tag) { return read.destination(tag); }, raw).field("arrival_in_ticks", integer, varint);
    else if (name == "trail")
        fields.field("target", [&](const Tag& tag) { return numbers(tag, 3, modern); },
                     [](Writer& out, const std::vector<double>& at) { for (const auto part : at) out.f64(part); })
            .field("color", rgb, i32)
            .field("duration", [](const Tag& tag) -> Result<std::int32_t> {
                const auto value = integer(tag);
                if (value && *value <= 0) return unexpected(std::format("Value must be positive: {}", *value));
                return value;
            }, varint);
    else return unexpected("This particle has no options");
    return fields.take();
}
} // namespace circuit::server::particle_options
