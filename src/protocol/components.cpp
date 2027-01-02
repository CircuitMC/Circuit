// SPDX-License-Identifier: AGPL-3.0-only
#include "component_records.hpp"
#include "component_extras.hpp"
#include "component_tools.hpp"
#include "component_schema.hpp"
#include "block_item_data.hpp"
#include "equippable.hpp"
#include "food_components.hpp"
#include "fireworks.hpp"
#include "instrument.hpp"
#include <circuit/contracts/instrument.hpp>
#include <circuit/contracts/equippable.hpp>
#include <circuit/auth/json.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/protocol/nbt_list.hpp>
#include <circuit/protocol/text_numbers.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace circuit::protocol {
using detail::ComponentSchema;
using detail::SchemaNode;
using detail::SchemaOp;
using detail::schema_string;

namespace {
// Nesting of stacks inside components (bundles, containers, matchers).
constexpr int max_depth = 16;
// Schema nodes entered within one another, over every way they nest: fields,
// lists, stacks and component matchers. Sixteen stacks with ordinary contents
// use fewer than half. One node takes a few hundred bytes of call stack.
constexpr int max_nodes = 256;
constexpr std::int32_t max_entries = 1 << 16;

using nbt::canonical;

bool entity_component(std::string_view key) {
    return key == "entity_data" || key == "block_entity_data" || key == "bucket_entity_data";
}

// Entity and block entity tags retain the original id string, including
// unqualified or unknown names. Resolving the id belongs to the consumer.
bool entity_fields(std::string_view key, const nbt::Tag& tag) {
    if (tag.type() != nbt::TagType::compound) return false;
    if (key == "bucket_entity_data") return true;
    const auto* id = tag.find("id");
    return id && id->type() == nbt::TagType::string;
}

const ComponentSchema& schema_of(const void* p) { return *static_cast<const ComponentSchema*>(p); }

// 1.21.8 names twelve patterns. Their wire ids use the low two
// bytes of a tropical fish variant, not the enum's ordinal.
struct FishPattern {
    std::int32_t id;
    std::string_view key;
};
constexpr FishPattern fish_patterns[]{
    {0, "kob"}, {256, "sunstreak"}, {512, "snooper"}, {768, "dasher"}, {1024, "brinely"}, {1280, "spotty"},
    {1, "flopper"}, {257, "stripey"}, {513, "glitter"}, {769, "blockfish"}, {1025, "betty"}, {1281, "clayfish"}
};
constexpr std::string_view salmon_sizes[]{"small", "medium", "large"};
constexpr std::string_view axolotl_variants[]{"lucy", "wild", "gold", "cyan", "blue"};

// The entries of an enchantment list, each enchantment once: with the last of
// its levels, in the place of its first.
std::optional<std::vector<std::pair<std::uint32_t, std::int32_t>>> merged_levels(Reader& r, std::int32_t count) {
    std::vector<std::pair<std::uint32_t, std::int32_t>> out;
    for (std::int32_t i = 0; i < count; ++i) {
        const auto id = r.varint();
        const auto level = r.varint();
        if (!id || !level) return {};
        const auto known = std::ranges::find(out, static_cast<std::uint32_t>(*id), &std::pair<std::uint32_t, std::int32_t>::first);
        if (known == out.end()) out.emplace_back(static_cast<std::uint32_t>(*id), *level);
        else known->second = *level;
    }
    return out;
}

// Reads one value of a schema node and writes its canonical form, checking
// registry ids, enumerations and mapped values on the way.
class Transcoder {
public:
    Transcoder(const ComponentSchema& s, const ComponentContext& ctx, std::size_t* work = nullptr)
        : s_(s), ctx_(ctx), work_(work) {}

    bool node(Reader& r, Writer& w, std::uint32_t index, std::string_view component = {}) {
        // Every recursive path passes here, and `value` starts each component
        // with fresh fields, so this count is what bounds the call stack.
        if (nodes_ == max_nodes) return fail("component nested too deeply");
        if (work_ && !(*work_ && (*work_)--)) return fail("components too complex");
        const struct Level {
            int& nodes;
            explicit Level(int& n) : nodes(n) { ++nodes; }
            ~Level() { --nodes; }
        } level(nodes_);
        const auto& n = s_.nodes[index];
        switch (n.op) {
        case SchemaOp::void_: return true;
        case SchemaOp::boolean_: {
            const auto v = r.u8();
            if (!v || *v > 1) return fail("invalid boolean");
            w.u8(*v);
            return note(*v ? "true" : "false");
        }
        case SchemaOp::i8_: return copy(r, w, 1);
        case SchemaOp::u8_: return copy(r, w, 1);
        case SchemaOp::i16_: case SchemaOp::u16_: return copy(r, w, 2);
        case SchemaOp::i32_: {
            const auto v = r.i32();
            if (!v) return fail("truncated");
            w.i32(*v);
            return note(std::to_string(*v));
        }
        case SchemaOp::f32_: return copy(r, w, 4);
        case SchemaOp::i64_: case SchemaOp::f64_: case SchemaOp::position_: return copy(r, w, 8);
        case SchemaOp::uuid_: return copy(r, w, 16);
        case SchemaOp::varint_: {
            const auto v = r.varint();
            if (!v) return fail("truncated varint");
            if (n.registry && !in_registry(n.registry, *v)) return false;
            w.varint(*v);
            return note(std::to_string(*v));
        }
        case SchemaOp::varlong_: {
            const auto v = r.varlong();
            if (!v) return fail("truncated varlong");
            w.varlong(*v);
            return note(std::to_string(*v));
        }
        case SchemaOp::string_: {
            const auto v = r.string();
            if (!v) return fail("invalid string");
            w.string(*v);
            return note(*v);
        }
        case SchemaOp::nbt_: {
            const auto t = tag(r);
            if (!t || t->type() == nbt::TagType::end) return fail("invalid NBT");
            if (entity_component(component) && !entity_fields(component, *t)) return fail("invalid entity data");
            if (component == "bees" && t->type() != nbt::TagType::compound) return fail("invalid bee data");
            return admitted(w, *t, component);
        }
        case SchemaOp::optional_nbt_: {
            const auto rest = r.rest();
            if (rest.empty()) return fail("truncated NBT");
            if (std::to_integer<std::uint8_t>(rest[0]) == 0) {
                (void)r.u8();
                w.u8(0);
                return true;
            }
            const auto t = tag(r);
            if (!t) return fail("invalid NBT");
            return admitted(w, *t, component);
        }
        case SchemaOp::option_: {
            const auto present = r.u8();
            if (!present || *present > 1) return fail("invalid option");
            w.u8(*present);
            return *present ? node(r, w, n.a) : true;
        }
        case SchemaOp::array_: {
            std::int32_t count = 0;
            if (n.b) {
                const auto v = lookup(schema_string(n.b));
                if (!v || std::from_chars(v->data(), v->data() + v->size(), count).ec != std::errc{}) return fail("array count");
            } else {
                const auto c = r.varint();
                if (!c) return fail("truncated array length");
                count = *c;
                w.varint(count);
            }
            if (count < 0 || count > max_entries || static_cast<std::size_t>(count) > r.remaining()) return fail("array length");
            if (n.c == 0) {
                for (std::int32_t i = 0; i < count; ++i)
                    if (!node(r, w, n.a, component)) return false;
                return true;
            }
            // A map or set: elements in byte order.
            std::vector<Bytes> elements(static_cast<std::size_t>(count));
            for (auto& e : elements) {
                Writer one;
                if (!node(r, one, n.a)) return false;
                e = one.take();
            }
            std::ranges::sort(elements, [](const Bytes& a, const Bytes& b) {
                const auto [left, right] = std::ranges::mismatch(a, b);
                if (left == a.end() || right == b.end()) return a.size() < b.size();
                return *left < *right;
            });
            for (const auto& e : elements) w.raw(e);
            return true;
        }
        case SchemaOp::container_: {
            // Recursive effect details can be nested without introducing
            // an item stack. Bound the structure before descending.
            if (frames_.size() >= 32) return fail("component fields nested too deeply");
            frames_.emplace_back();
            bool ok = true;
            for (std::uint32_t i = 0; i < n.b && ok; ++i) {
                const auto& f = s_.fields[n.a + i];
                field_ = f.anon ? "" : schema_string(f.name);
                ok = node(r, w, f.node, component);
            }
            frames_.pop_back();
            return ok;
        }
        case SchemaOp::switch_: {
            const auto value = lookup(schema_string(n.a));
            if (!value) return fail("switch field");
            for (std::uint32_t i = 0; i < n.c; ++i) {
                const auto& c = s_.cases[n.b + i];
                if (*value == schema_string(c.value)) return node(r, w, c.node);
            }
            if (n.d) return node(r, w, n.d - 1);
            return true; // no case: no data
        }
        case SchemaOp::mapper_: {
            const auto v = r.varint();
            if (!v) return fail("truncated varint");
            for (std::uint32_t i = 0; i < n.b; ++i) {
                const auto& m = s_.mappings[n.a + i];
                if (m.key == *v) {
                    w.varint(*v);
                    return note(schema_string(m.value));
                }
            }
            return fail(std::format("value {} outside its enumeration", *v));
        }
        case SchemaOp::bitfield_: {
            std::uint32_t total = 0;
            for (std::uint32_t i = 0; i < n.b; ++i) total += s_.bits[n.a + i].size;
            if (total % 8) return fail("bit field size");
            return copy(r, w, total / 8);
        }
        case SchemaOp::holder_: {
            const auto v = r.varint();
            if (!v) return fail("truncated holder");
            w.varint(*v);
            if (*v == 0) return node(r, w, n.a); // a value given inline
            return in_registry(n.registry, *v - 1);
        }
        case SchemaOp::holder_set_: {
            const auto v = r.varint();
            if (!v || *v < 0 || *v > max_entries) return fail("holder set length");
            w.varint(*v);
            if (*v == 0) {
                const auto tag = r.identifier();
                if (!tag) return fail("invalid tag name");
                w.string(*tag);
                return true;
            }
            for (std::int32_t i = 0; i < *v - 1; ++i) {
                const auto id = r.varint();
                if (!id || !in_registry(n.registry, *id)) return id ? false : fail("truncated holder set");
                w.varint(*id);
            }
            return true;
        }
        case SchemaOp::slot_: return stack(r, w);
        case SchemaOp::component_: {
            const auto type = r.varint();
            if (!type || *type < 0 || static_cast<std::size_t>(*type) >= s_.component_count) return fail("unknown component type");
            w.varint(*type);
            return value(r, w, static_cast<std::uint16_t>(*type));
        }
        case SchemaOp::buffer_: {
            const auto b = r.prefixed_bytes(r.remaining());
            if (!b) return fail("truncated bytes");
            w.prefixed_bytes(*b);
            return true;
        }
        case SchemaOp::ref_: return node(r, w, n.a, component);
        }
        return fail("unknown schema node");
    }

    // Text has its own fields in the schema or is the whole component.
    bool admitted(Writer& w, const nbt::Tag& tag, std::string_view component) {
        const bool text = field_.empty() ? component == "custom_name" || component == "item_name" || component == "lore"
            : std::ranges::contains(std::array<std::string_view, 6>{"description", "title", "author", "content", "filteredContent", "component"}, field_);
        if (ctx_.admit && (text || !component.empty())) {
            const auto kept = ctx_.admit(text ? std::string_view{} : component, tag);
            if (!kept) return fail(text ? "invalid text" : "invalid data");
            nbt::write_network(w, canonical(*kept));
        } else nbt::write_network(w, canonical(tag));
        return true;
    }

    // Enchantments from a client. As recorded on both official releases, the
    // last level given for an enchantment counts, and each level that remains
    // must be from 1 to 255 (tests/fixtures/component_admission). This comes
    // before the entries are sorted.
    bool admit_enchantments(Reader& r, Writer& w, std::uint32_t schema, std::string_view component) {
        const auto count = r.varint();
        if (!count || *count < 0 || *count > max_entries) return fail("array length");
        const auto levels = merged_levels(r, *count);
        if (!levels) return fail("truncated varint");
        Writer merged;
        merged.varint(static_cast<std::int32_t>(levels->size()));
        for (const auto& [id, level] : *levels) {
            if (level < 1 || level > 255) return fail("enchantment level");
            merged.varint(static_cast<std::int32_t>(id)).varint(level);
        }
        if (s_.protocol == 769 && !copy(r, merged, 1)) return false; // whether the tooltip shows them
        Reader in(merged.bytes());
        return node(in, w, schema, component);
    }

    // One component value of `type`.
    bool value(Reader& r, Writer& w, std::uint16_t type) {
        const auto saved = std::exchange(frames_, {});
        frames_.emplace_back();
        field_ = "";
        const auto start = w.bytes().size();
        const std::string_view name = schema_string(s_.components[type].name);
        const bool enchantments = name == "enchantments" || name == "stored_enchantments";
        bool ok = ctx_.admit && enchantments ? admit_enchantments(r, w, s_.components[type].node, name)
                                             : node(r, w, s_.components[type].node, name);
        // Validate the same view that simulation and presentation will use.
        const auto bytes = std::span(w.bytes()).subspan(start);
        if (ok && name == "equippable" && !contracts::equippable_value(s_.protocol, bytes))
            ok = fail("invalid equippable component");
        if (ok && name == "instrument" && !detail::instrument_fields(s_.protocol, bytes))
            ok = fail("invalid instrument component");
        if (ok && name == "use_cooldown" && !contracts::use_cooldown_value(bytes))
            ok = fail("invalid cooldown component");
        frames_ = saved;
        if (!ok && component_.empty()) component_ = schema_string(s_.components[type].name);
        return ok;
    }

    // A stack inside a component: count, item and its own components.
    bool stack(Reader& r, Writer& w) {
        if (++depth_ > max_depth) return fail("stacks nested too deeply");
        const auto count = r.varint();
        if (!count || *count < 0 || *count > 99) return fail("stack count");
        w.varint(*count);
        bool ok = true;
        if (*count > 0) {
            const auto item = r.varint();
            if (!item || *item <= 0 || static_cast<std::uint32_t>(*item) >= ctx_.items) return fail("unknown item");
            w.varint(*item);
            ok = patch(r, w, false).has_value();
        }
        --depth_;
        return ok;
    }

    struct Parsed {
        std::vector<contracts::ComponentPatch::Added> added;
        std::vector<std::uint16_t> removed;
    };
    // A patch: counts, added components (sorted on output), removed types.
    std::optional<Parsed> patch(Reader& r, Writer& w, bool length_prefixed) {
        auto parsed = read_patch(r, length_prefixed);
        if (!parsed) return std::nullopt;
        w.varint(static_cast<std::int32_t>(parsed->added.size())).varint(static_cast<std::int32_t>(parsed->removed.size()));
        for (const auto& a : parsed->added) w.varint(a.type).raw(a.value);
        for (const auto t : parsed->removed) w.varint(t);
        return parsed;
    }
    std::optional<Parsed> read_patch(Reader& r, bool length_prefixed) {
        const auto added = r.varint();
        const auto removed = r.varint();
        if (!added || !removed || *added < 0 || *removed < 0 || static_cast<std::size_t>(*added) + static_cast<std::size_t>(*removed) > s_.component_count)
            return fail("component counts"), std::nullopt;
        Parsed p;
        for (std::int32_t i = 0; i < *added; ++i) {
            const auto type = r.varint();
            if (!type || *type < 0 || static_cast<std::size_t>(*type) >= s_.component_count) return fail("unknown component type"), std::nullopt;
            Writer value_out;
            if (length_prefixed) {
                const auto bytes = r.prefixed_bytes(r.remaining());
                if (!bytes) return fail("truncated component"), std::nullopt;
                Reader inner(*bytes);
                if (!value(inner, value_out, static_cast<std::uint16_t>(*type))) return std::nullopt;
                if (inner.remaining() != 0) {
                    component_ = schema_string(s_.components[*type].name);
                    return fail("trailing bytes"), std::nullopt;
                }
            } else if (!value(r, value_out, static_cast<std::uint16_t>(*type))) {
                return std::nullopt;
            }
            p.added.push_back({static_cast<std::uint16_t>(*type), value_out.take()});
        }
        for (std::int32_t i = 0; i < *removed; ++i) {
            const auto type = r.varint();
            if (!type || *type < 0 || static_cast<std::size_t>(*type) >= s_.component_count) return fail("unknown component type"), std::nullopt;
            p.removed.push_back(static_cast<std::uint16_t>(*type));
        }
        std::ranges::sort(p.added, {}, &contracts::ComponentPatch::Added::type);
        std::ranges::sort(p.removed);
        for (std::size_t i = 1; i < p.added.size(); ++i)
            if (p.added[i].type == p.added[i - 1].type) return fail("component given twice"), std::nullopt;
        for (std::size_t i = 1; i < p.removed.size(); ++i)
            if (p.removed[i] == p.removed[i - 1]) return fail("component removed twice"), std::nullopt;
        for (const auto t : p.removed)
            if (std::ranges::binary_search(p.added, t, {}, &contracts::ComponentPatch::Added::type))
                return fail("component added and removed"), std::nullopt;
        return p;
    }

    [[nodiscard]] std::string error() const {
        return component_.empty() ? error_ : std::format("component minecraft:{}: {}", component_, error_);
    }

private:
    protocol::Decoded<nbt::Tag> tag(Reader& r) {
        if (!work_) return nbt::read_network(r);
        auto t = nbt::read_network(r, {.max_tags = *work_});
        const auto count = [](const auto& self, const nbt::Tag& v) -> std::size_t {
            // A name is allocated, indexed and sorted.
            std::size_t n = 1 + 2 * v.keys().size();
            for (const auto& item : v.items()) n += self(self, item);
            return n;
        };
        // A failed read may have cost up to the whole allowance.
        const auto used = t ? count(count, *t) : *work_;
        if (used > *work_) t = std::unexpected(protocol::CodecError::too_large);
        *work_ -= std::min(*work_, used);
        return t;
    }
    bool fail(std::string message) {
        if (error_.empty()) error_ = std::move(message);
        return false;
    }
    bool copy(Reader& r, Writer& w, std::size_t n) {
        const auto b = r.raw(n);
        if (!b) return fail("truncated");
        w.raw(*b);
        return true;
    }
    bool note(std::string value) {
        if (!frames_.empty() && !field_.empty()) frames_.back().emplace_back(field_, std::move(value));
        return true;
    }
    std::optional<std::string> lookup(std::string_view path) const {
        std::size_t up = 0;
        while (path.starts_with("../")) {
            path.remove_prefix(3);
            ++up;
        }
        if (up >= frames_.size()) return std::nullopt;
        const auto& frame = frames_[frames_.size() - 1 - up];
        for (auto it = frame.rbegin(); it != frame.rend(); ++it)
            if (it->first == path) return it->second;
        return std::nullopt;
    }
    std::optional<std::uint32_t> registry_size(std::string_view registry) const {
        if (registry == "item") return ctx_.items;
        if (registry == "block") return ctx_.blocks;
        for (std::size_t i = 0; i < s_.size_count; ++i)
            if (schema_string(s_.sizes[i].name) == registry) return s_.sizes[i].size;
        return ctx_.synced ? ctx_.synced(registry) : std::nullopt;
    }
    bool in_registry(std::uint32_t registry, std::int64_t id) {
        const std::string_view name = schema_string(registry);
        const auto size = registry_size(name);
        // The static 1.21.8 predicate registry is absent from the synchronized
        // tables. Accept the observed damage and custom_data ids only.
        if (!size && s_.protocol == 772 && name == "data_component_predicate_type" && (id == 0 || id == 4))
            return true;
        if (!size || *size == 0) return fail(std::format("refers to the {} registry, which this server does not synchronize", name));
        if (s_.protocol == 772 && name == "enum:tropical_fish_pattern") {
            if (*size == std::size(fish_patterns) &&
                std::ranges::find(fish_patterns, id, &FishPattern::id) != std::end(fish_patterns)) return true;
            return fail(std::format("invalid tropical fish pattern {}", id));
        }
        if (id < 0 || id >= *size) return fail(std::format("{} id {} outside the registry", name, id));
        return true;
    }

    const ComponentSchema& s_;
    const ComponentContext& ctx_;
    std::size_t* work_;
    std::vector<std::vector<std::pair<std::string, std::string>>> frames_;
    std::string field_;
    std::string error_, component_;
    int depth_{}, nodes_{};
};

std::optional<std::int64_t> varint_value(std::span<const std::byte> value) {
    Reader r(value);
    const auto v = r.varint();
    if (!v || r.remaining() != 0) return std::nullopt;
    return *v;
}
} // namespace

const ComponentCodec* ComponentCodec::for_protocol(std::int32_t protocol) noexcept {
    static const ComponentCodec c772(detail::component_schema(772));
    static const ComponentCodec c769(detail::component_schema(769));
    if (protocol == 772) return &c772;
    if (protocol == 769) return &c769;
    return nullptr;
}

std::int32_t ComponentCodec::protocol() const noexcept { return schema_of(schema_).protocol; }
std::size_t ComponentCodec::type_count() const noexcept { return schema_of(schema_).component_count; }

std::string_view ComponentCodec::type_name(std::uint16_t type) const noexcept {
    const auto& s = schema_of(schema_);
    return type < s.component_count ? schema_string(s.components[type].name) : std::string_view{};
}

std::optional<std::uint16_t> ComponentCodec::type_id(std::string_view name) const noexcept {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    const auto& s = schema_of(schema_);
    for (std::size_t i = 0; i < s.component_count; ++i)
        if (schema_string(s.components[i].name) == name) return static_cast<std::uint16_t>(i);
    return std::nullopt;
}

namespace {
// Splits the damage off and reads the typed fields; checks their ranges.
std::expected<WirePatch, std::string> finish(const ComponentCodec& codec, std::int32_t protocol,
                                             std::vector<contracts::ComponentPatch::Added> added, std::vector<std::uint16_t> removed) {
    WirePatch out;
    contracts::ComponentPatch::Typed typed;
    const auto damage = codec.type_id("damage"), max_stack = codec.type_id("max_stack_size"), max_damage = codec.type_id("max_damage");
    std::vector<contracts::ComponentPatch::Added> rest;
    for (auto& a : added) {
        if (a.type == damage) {
            const auto v = varint_value(a.value);
            if (!v || *v < 0) return std::unexpected("component minecraft:damage: negative damage");
            out.damage = static_cast<std::int32_t>(*v);
            continue;
        }
        if (a.type == max_stack) {
            const auto v = varint_value(a.value);
            if (!v || *v < 1 || *v > 99) return std::unexpected("component minecraft:max_stack_size: outside 1-99");
            typed.max_stack_size = static_cast<std::uint8_t>(*v);
        }
        if (a.type == max_damage) {
            const auto v = varint_value(a.value);
            if (!v || *v < 1) return std::unexpected("component minecraft:max_damage: below 1");
            typed.max_damage = static_cast<std::int32_t>(*v);
        }
        rest.push_back(std::move(a));
    }
    out.rest = contracts::ComponentPatch::make(protocol, std::move(rest), std::move(removed), typed);
    return out;
}
} // namespace

std::expected<WirePatch, std::string> ComponentCodec::read(Reader& r, const ComponentContext& ctx, bool length_prefixed,
                                                            std::size_t* work) const {
    Transcoder t(schema_of(schema_), ctx, work);
    auto parsed = t.read_patch(r, length_prefixed);
    if (!parsed) return std::unexpected(t.error());
    return finish(*this, protocol(), std::move(parsed->added), std::move(parsed->removed));
}

void ComponentCodec::write(Writer& w, std::optional<std::int32_t> damage, const contracts::ComponentPatch& patch) const {
    const auto damage_type = *type_id("damage");
    const auto added = patch.added();
    w.varint(static_cast<std::int32_t>(added.size() + (damage ? 1 : 0))).varint(static_cast<std::int32_t>(patch.removed().size()));
    bool damage_written = !damage;
    for (const auto& a : added) {
        if (!damage_written && damage_type < a.type) {
            w.varint(damage_type).varint(*damage);
            damage_written = true;
        }
        w.varint(a.type).raw(a.value);
    }
    if (!damage_written) w.varint(damage_type).varint(*damage);
    for (const auto t : patch.removed()) w.varint(t);
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::check(const contracts::ComponentPatch& patch,
                                                                             const ComponentContext& ctx) const {
    if (patch.empty()) return patch;
    if (patch.protocol() != protocol()) return std::unexpected(std::format("components of protocol {}, not {}", patch.protocol(), protocol()));
    Writer w;
    write(w, std::nullopt, patch);
    Reader r(w.bytes());
    auto read_back = read(r, ctx);
    if (!read_back) return std::unexpected(read_back.error());
    if (read_back->damage) return std::unexpected("component minecraft:damage: stored with the other components");
    if (!(read_back->rest == patch) || !(read_back->rest.typed() == patch.typed()))
        return std::unexpected("components not in canonical form");
    return read_back->rest;
}

namespace {
// Components whose save form mirrors the network form in protocol 772
// (minecraft.wiki "Data component format", revision 3135677): plain values,
// text components, NBT and lists of them.
constexpr std::string_view save_mirrors_772[] = {
    "custom_data", "max_stack_size", "max_damage", "unbreakable", "custom_name", "item_name", "item_model", "lore", "rarity",
    "repair_cost", "enchantment_glint_override", "intangible_projectile", "glider", "tooltip_style", "dyed_color", "map_color",
    "map_id", "map_decorations", "potion_duration_scale", "recipes", "ominous_bottle_amplifier", "note_block_sound",
    "provides_banner_patterns", "lock", "container_loot", "debug_stick_state", "entity_data", "bucket_entity_data",
    "block_entity_data",
};

// Directly mirrored values observed in 1.21.4 saves. Text and tooltip
// options have distinct encodings and are handled below.
constexpr std::string_view save_mirrors_769[] = {
    "custom_data", "max_stack_size", "max_damage", "item_model", "rarity", "repair_cost", "enchantment_glint_override",
    "map_color", "map_id", "ominous_bottle_amplifier", "intangible_projectile", "glider", "tooltip_style", "note_block_sound",
    "recipes", "lock", "container_loot", "debug_stick_state", "entity_data", "bucket_entity_data", "block_entity_data",
    "map_decorations", "hide_additional_tooltip", "hide_tooltip",
};

const SchemaNode& resolve(const ComponentSchema& s, std::uint32_t index) {
    while (s.nodes[index].op == SchemaOp::ref_) index = s.nodes[index].a;
    return s.nodes[index];
}

// Dye colors by id (minecraft.wiki "Dye", data values).
constexpr std::string_view dye_colors[] = {
    "white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
    "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black",
};
std::optional<std::int32_t> dye_id(std::string_view name) {
    for (std::size_t i = 0; i < std::size(dye_colors); ++i)
        if (dye_colors[i] == name) return static_cast<std::int32_t>(i);
    return std::nullopt;
}

enum class Named {
    none, trim, banner_patterns, base_color, enchantments, text_769, lore_769, dye_769, unbreakable_769,
    axolotl_variant, salmon_size, fish_pattern, painting, registry_variant
};
// The registry whose entries an entity variant component names.
std::string_view variant_registry(std::string_view component) {
    if (component == "wolf/variant") return "wolf_variant";
    if (component == "wolf/sound_variant") return "wolf_sound_variant";
    if (component == "pig/variant") return "pig_variant";
    if (component == "cow/variant") return "cow_variant";
    if (component == "chicken/variant") return "chicken_variant";
    if (component == "frog/variant") return "frog_variant";
    if (component == "cat/variant") return "cat_variant";
    return {};
}
Named named_form(const ComponentSchema& s, std::uint16_t type) {
    const std::string_view name = schema_string(s.components[type].name);
    if (name == "enchantments" || name == "stored_enchantments") return Named::enchantments;
    if (s.protocol == 769) {
        if (name == "item_name" || name == "custom_name") return Named::text_769;
        if (name == "lore") return Named::lore_769;
        if (name == "unbreakable") return Named::unbreakable_769;
        if (name == "dyed_color") return Named::dye_769;
    }
    if (s.protocol != 769 && s.protocol != 772) return Named::none;
    if (name == "trim") return Named::trim;
    if (name == "banner_patterns") return Named::banner_patterns;
    if (name == "base_color") return Named::base_color;
    if (s.protocol == 772) {
        if (name == "axolotl/variant") return Named::axolotl_variant;
        if (name == "salmon/size") return Named::salmon_size;
        if (name == "tropical_fish/pattern") return Named::fish_pattern;
        if (name == "tropical_fish/base_color" || name == "tropical_fish/pattern_color" || name == "wolf/collar" ||
            name == "cat/collar" || name == "sheep/color" || name == "shulker/color") return Named::base_color;
        if (name == "painting/variant") return Named::painting;
        if (!variant_registry(name).empty()) return Named::registry_variant;
    }
    return Named::none;
}

// A registry holder (0: an inline definition, else id + 1) as an entry name.
std::expected<nbt::Tag, std::string> holder_name(Reader& r, std::string_view registry, const ComponentContext& ctx) {
    const auto v = r.varint();
    if (!v) return std::unexpected("truncated");
    if (!*v && registry == "banner_pattern") {
        auto asset = r.identifier();
        auto key = r.string();
        if (!asset || !key) return std::unexpected("invalid inline banner pattern");
        auto pattern = nbt::Tag::compound();
        pattern.set("asset_id", nbt::Tag::string(std::move(*asset)));
        pattern.set("translation_key", nbt::Tag::string(std::move(*key)));
        return pattern;
    }
    if (*v == 0) return std::unexpected(std::format("an inline {} definition has no save form yet", registry));
    const auto name = ctx.name_of ? ctx.name_of(registry, static_cast<std::uint32_t>(*v - 1)) : std::nullopt;
    if (!name) return std::unexpected(std::format("{} id {} has no name", registry, *v - 1));
    return nbt::Tag::string(std::string(*name));
}
std::optional<std::int32_t> holder_id(const nbt::Tag& t, std::string_view registry, const ComponentContext& ctx) {
    if (t.type() != nbt::TagType::string || !ctx.id_of) return std::nullopt;
    const auto id = ctx.id_of(registry, t.text());
    return id && *id < INT32_MAX ? std::optional(static_cast<std::int32_t>(*id + 1)) : std::nullopt;
}

bool mirrors(const ComponentSchema& s, std::uint16_t type) {
    const std::string_view name = schema_string(s.components[type].name);
    if (s.protocol == 769) return std::ranges::find(save_mirrors_769, name) != std::end(save_mirrors_769);
    return s.protocol == 772 && std::ranges::find(save_mirrors_772, name) != std::end(save_mirrors_772);
}

// In 1.21.4 a saved text is an NBT string containing JSON. Network
// values are NBT strings or compounds. Keep supported styles and extra
// text intact and reject richer structures instead of flattening them.
using auth::Json;
using nbt::Tag;
using nbt::TagType;

bool mirrored_nbt(std::int32_t protocol, std::string_view key, const Tag& value) {
    if (entity_component(key)) return entity_fields(key, value);
    if (protocol != 769) return true;
    if (key == "recipes") {
        if (value.type() != TagType::list || (value.element() != TagType::string && value.element() != TagType::end)) return false;
        return std::ranges::all_of(value.items(), [](const Tag& id) {
            return valid_identifier(id.text()) && nbt::to_modified_utf8(id.text()).size() <= 65535;
        });
    }
    return value.type() == TagType::compound;
}

bool text_string(std::string_view key) {
    return key == "text" || key == "color" || key == "font" || key == "insertion" ||
           key == "translate" || key == "fallback" || key == "keybind";
}
bool text_flag(std::string_view key) {
    return key == "bold" || key == "italic" || key == "underlined" || key == "strikethrough" || key == "obfuscated";
}

// Fields of 1.21.4 text saved in the official worlds. A JSON number in
// these positions is an Int, a show_entity UUID is an IntArray. Never
// infer tag types for an arbitrary item component inside a hover event.
bool text_769(const Tag& text, unsigned depth = 0);

bool event_769(const Tag& event, bool click, unsigned depth) {
    const auto* action = event.find("action");
    if (event.keys().size() != 2 || !action || action->type() != TagType::string) return false;
    if (click) {
        constexpr std::string_view actions[]{"open_url", "run_command", "suggest_command", "change_page", "copy_to_clipboard"};
        const auto* value = event.find("value");
        return value && value->type() == TagType::string && std::ranges::contains(actions, action->text());
    }
    const auto* contents = event.find("contents");
    if (!contents) return false;
    if (action->text() == "show_text") return text_769(*contents, depth + 2);
    const auto* id = contents->find("id");
    if (!id) return false;
    const auto* tables = ContentTables::for_protocol(769);
    if (action->text() == "show_entity") {
        const auto* type = contents->find("type");
        const auto* name = contents->find("name");
        return contents->keys().size() == (name ? 3u : 2u) && type && tables->entity_type(type->text()) &&
               id->type() == TagType::int_array && id->array().size() == 4 && (!name || text_769(*name, depth + 3));
    }
    if (action->text() != "show_item" || !tables->item_id(id->text()).value_or(0)) return false;
    const auto* count = contents->find("count");
    const auto* patch = contents->find("components");
    if (contents->keys().size() != 1u + bool(count) + bool(patch) ||
        (count && (count->type() != TagType::int_ || count->integer() < 1 || count->integer() > 99))) return false;
    if (!patch) return true;
    if (patch->type() != TagType::compound) return false;
    for (const auto& key : patch->keys()) {
        const auto& n = *patch->find(key);
        if (n.type() != TagType::int_ || n.integer() < 0) return false;
        if (key == "minecraft:max_stack_size") {
            if (!n.integer() || n.integer() > 99) return false;
        } else if (key == "minecraft:max_damage") {
            if (!n.integer()) return false;
        } else if (key != "minecraft:damage") return false;
    }
    return true;
}

bool text_769(const Tag& text, unsigned depth) {
    if (depth > 32) return false;
    if (text.type() == TagType::string) return true;
    if (text.type() != TagType::compound ||
        bool(text.find("text")) + bool(text.find("translate")) + bool(text.find("keybind")) + bool(text.find("selector")) +
        bool(text.find("score")) + bool(text.find("nbt")) != 1) return false;
    if ((text.find("fallback") || text.find("with")) && !text.find("translate")) return false;
    for (std::size_t i = 0; i < text.keys().size(); ++i) {
        const auto& key = text.keys()[i];
        const auto& value = text.items()[i];
        if (text_string(key) && value.type() == TagType::string) continue;
        if (text_flag(key) && value.type() == TagType::byte_ && (value.integer() == 0 || value.integer() == 1)) continue;
        if (key == "shadow_color" && value.type() == TagType::int_) continue;
        // Parts that nobody has resolved yet.
        if ((key == "selector" || key == "nbt") && value.type() == TagType::string) continue;
        if (text.find("nbt")) {
            if ((key == "block" || key == "entity" || key == "storage") && value.type() == TagType::string) continue;
            if (key == "interpret" && value.type() == TagType::byte_) continue;
        }
        if (key == "separator" && (text.find("selector") || text.find("nbt")) && text_769(value, depth + 1)) continue;
        if (key == "score" && value.type() == TagType::compound && value.keys().size() == 2) {
            const auto* name = value.find("name");
            const auto* objective = value.find("objective");
            if (name && objective && name->type() == TagType::string && objective->type() == TagType::string) continue;
        }
        if (key == "clickEvent" || key == "hoverEvent") {
            if (!event_769(value, key == "clickEvent", depth)) return false;
        } else if (key == "with" && text_numbers::array(value)) {
        } else if ((key == "extra" || key == "with") && value.type() == TagType::list && !value.items().empty()) {
            for (const auto& entry : value.items()) {
                const auto& child = nbt::list_element(entry);
                if (key == "with" && text_numbers::number(child)) continue;
                if (!text_769(child, depth + 1)) return false;
            }
        } else return false;
    }
    return true;
}

std::optional<Tag> text_part_769(const Json& text, bool uuid = false) {
    if (text.kind() == Json::Kind::string) return Tag::string(text.as_string());
    if (text.kind() == Json::Kind::boolean) return Tag::boolean(text.as_bool());
    if (text.kind() == Json::Kind::number) {
        const auto n = text.as_number();
        if (n < INT32_MIN || n > INT32_MAX || std::trunc(n) != n) return {};
        return Tag::int_(static_cast<std::int32_t>(n));
    }
    if (text.kind() == Json::Kind::array) {
        std::vector<Tag> parts;
        std::vector<std::int32_t> words;
        for (const auto& part : text.items()) {
            auto child = text_part_769(part);
            if (!child) return {};
            if (!uuid) parts.push_back(std::move(*child));
            else if (child->type() == TagType::int_) words.push_back(static_cast<std::int32_t>(child->integer()));
            else return {};
        }
        return uuid ? Tag::int_array(std::move(words)) : nbt::list_elements(std::move(parts));
    }
    if (text.kind() != Json::Kind::object || text.members().size() > 20) return {};
    auto out = Tag::compound();
    for (const auto& [key, value] : text.members()) {
        if (key.empty() || out.find(key)) return {};
        if (key == "with" && value.kind() == Json::Kind::array) {
            std::vector<Tag> parts;
            for (const auto& part : value.items()) {
                auto child = part.kind() == Json::Kind::number ? std::optional(text_numbers::smallest(part.as_number())) : text_part_769(part);
                if (!child) return {};
                parts.push_back(std::move(*child));
            }
            out.set(key, text_numbers::arguments(std::move(parts)));
            continue;
        }
        auto child = text_part_769(value, key == "id");
        if (!child) return {};
        out.set(key, std::move(*child));
    }
    return out;
}

std::optional<Tag> parse_text_769(const Json& text) {
    auto result = text_part_769(text);
    if (!result || !text_769(*result)) return {};
    return result;
}

void quote_text(std::string& out, std::string_view text) {
    out += '"';
    for (const unsigned char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        if (c < 32) out += std::format("\\u{:04x}", c);
        else out += static_cast<char>(c);
    }
    out += '"';
}

void append_part_769(std::string& out, const Tag& value, bool argument = false) {
    if (value.type() == TagType::string) quote_text(out, value.text());
    else if (argument && (value.type() == TagType::float_ || value.type() == TagType::double_)) out += std::format("{}", value.real());
    else if (argument && text_numbers::number(value)) out += std::to_string(value.integer());
    else if (value.type() == TagType::byte_) out += value.integer() ? "true" : "false";
    else if (value.type() == TagType::int_) out += std::to_string(value.integer());
    else if (text_numbers::array(value)) {
        out += '[';
        for (std::size_t i = 0; i < value.array().size(); ++i) {
            if (i) out += ',';
            out += std::to_string(value.array()[i]);
        }
        out += ']';
    } else {
        const bool list = value.type() == TagType::list;
        out += list ? '[' : '{';
        for (std::size_t i = 0; i < value.items().size(); ++i) {
            if (i) out += ',';
            if (!list) {
                quote_text(out, value.keys()[i]);
                out += ':';
            }
            if (list) append_part_769(out, nbt::list_element(value.items()[i]), argument);
            else append_part_769(out, value.items()[i], value.keys()[i] == "with");
        }
        out += list ? ']' : '}';
    }
}

bool append_text_769(std::string& out, const Tag& text) {
    if (!text_769(text)) return false;
    append_part_769(out, text);
    return true;
}

std::optional<bool> tooltip_769(const Tag& value, std::string_view field, std::string_view second = {}) {
    if (value.type() != TagType::compound) return std::nullopt;
    const auto* flag = value.find("show_in_tooltip");
    const auto count = std::size_t(!field.empty()) + std::size_t(!second.empty()) + std::size_t(flag != nullptr);
    if (value.keys().size() != count || (!field.empty() && !value.find(field)) || (!second.empty() && !value.find(second)))
        return std::nullopt;
    if (!flag) return true;
    if (flag->type() != TagType::byte_ || (flag->integer() != 0 && flag->integer() != 1)) return std::nullopt;
    return flag->integer() != 0;
}

std::optional<std::int64_t> whole(const nbt::Tag& t) {
    switch (t.type()) {
    case nbt::TagType::byte_: case nbt::TagType::short_: case nbt::TagType::int_: case nbt::TagType::long_: return t.integer();
    default: return std::nullopt;
    }
}
} // namespace

namespace {
// Text inside another component: JSON in a string for 1.21.4.
detail::TextForm text_form(std::int32_t protocol) {
    if (protocol == 769) return {
        [](const Tag& text) -> std::optional<Tag> {
            std::string json;
            if (!append_text_769(json, text) || nbt::to_modified_utf8(json).size() > 65535) return {};
            return Tag::string(std::move(json));
        },
        [](const Tag& saved) -> std::optional<Tag> {
            if (saved.type() != TagType::string) return {};
            const auto json = Json::parse(saved.text());
            return json ? parse_text_769(*json) : std::nullopt;
        }};
    const auto same = [](const Tag& text) -> std::optional<Tag> {
        if (text.type() != TagType::string && text.type() != TagType::compound && text.type() != TagType::list) return {};
        return text;
    };
    return {same, same};
}
} // namespace

std::expected<nbt::Tag, std::string> ComponentCodec::to_save(std::uint16_t type, std::span<const std::byte> value,
                                                             const ComponentContext& ctx) const {
    const auto& s = schema_of(schema_);
    if (type >= s.component_count) return std::unexpected("unknown component type");
    const std::string name = std::format("item component minecraft:{}", schema_string(s.components[type].name));
    if (type_name(type) == "tooltip_display") {
        Reader reader(value);
        const auto hide = reader.boolean();
        const auto count = reader.varint();
        if (!hide || !count || *count < 0 || static_cast<std::size_t>(*count) > type_count())
            return std::unexpected(name + " has an invalid component list");
        auto result = Tag::compound();
        if (*hide) result.set("hide_tooltip", Tag::boolean(true));
        auto hidden = Tag::list(TagType::string);
        std::vector<bool> seen(type_count());
        Writer canonical;
        canonical.boolean(*hide).varint(*count);
        for (int i = 0; i < *count; ++i) {
            const auto id = reader.varint();
            if (!id || *id < 0 || static_cast<std::size_t>(*id) >= seen.size() || seen[*id])
                return std::unexpected(name + " has a duplicate or unknown hidden component");
            seen[*id] = true;
            canonical.varint(*id);
            hidden.push(Tag::string(std::format("minecraft:{}", type_name(static_cast<std::uint16_t>(*id)))));
        }
        if (reader.remaining() || !std::ranges::equal(canonical.bytes(), value))
            return std::unexpected(name + " has a noncanonical encoding");
        if (*count) result.set("hidden_components", std::move(hidden));
        return result;
    }
    if (type_name(type) == "pot_decorations") {
        const auto* table = ContentTables::for_protocol(protocol());
        Reader reader(value);
        if (!table || reader.varint() != 4) return std::unexpected(name + ": missing faces");
        Tag result = Tag::list(TagType::string);
        Writer canonical;
        canonical.varint(4);
        for (int i = 0; i < 4; ++i) {
            const auto id = reader.varint();
            if (!id || *id <= 0) return std::unexpected(name + ": invalid item");
            const auto key = table->item_name(*id);
            if (!key) return std::unexpected(name + ": unknown item");
            result.push(Tag::string(std::string(*key)));
            canonical.varint(*id);
        }
        if (reader.remaining() || !std::ranges::equal(canonical.bytes(), value))
            return std::unexpected(name + ": noncanonical decoration list");
        return result;
    }
    if (type_name(type) == "provides_trim_material") {
        // The saved form names a registered material.
        Reader reader(value);
        const auto holder = reader.boolean();
        const auto id = reader.varint();
        if (!holder || !*holder || !id || *id <= 0 || !ctx.name_of)
            return std::unexpected(name + ": expected a registered material");
        const auto key = ctx.name_of("trim_material", static_cast<std::uint32_t>(*id - 1));
        if (!key) return std::unexpected(name + ": unknown material");
        Writer canonical;
        canonical.boolean(true).varint(*id);
        if (!std::ranges::equal(canonical.bytes(), value)) return std::unexpected(name + ": noncanonical material");
        return Tag::string(std::string(*key));
    }
    if (type_name(type) == "jukebox_playable") {
        // The saved form references a registered song by name. Only
        // the older release also stores a tooltip flag on this component.
        Reader reader(value);
        const auto holder = reader.boolean();
        const auto id = reader.varint();
        if (!holder || !*holder || !id || *id <= 0 || !ctx.name_of)
            return std::unexpected(name + ": expected a registered song");
        const auto key = ctx.name_of("jukebox_song", static_cast<std::uint32_t>(*id - 1));
        if (!key) return std::unexpected(name + ": unknown song");
        auto song = Tag::string(std::string(*key));
        Writer canonical;
        canonical.boolean(true).varint(*id);
        if (protocol() == 769) {
            const auto show = reader.boolean();
            if (!show) return std::unexpected(name + ": missing tooltip flag");
            canonical.boolean(*show);
            auto saved = Tag::compound();
            saved.set("song", std::move(song));
            if (!*show) saved.set("show_in_tooltip", Tag::boolean(false));
            song = std::move(saved);
        }
        if (reader.remaining() || !std::ranges::equal(canonical.bytes(), value))
            return std::unexpected(name + ": invalid song reference");
        return song;
    }
    if (type_name(type) == "damage_resistant") {
        Reader reader(value);
        const auto tag = reader.identifier();
        if (!tag || !tag->contains(':') || tag->starts_with(':') || reader.remaining() ||
            !std::ranges::equal(Writer{}.string(*tag).bytes(), value))
            return std::unexpected(name + ": invalid damage type tag");
        auto out = nbt::Tag::compound();
        out.set("types", nbt::Tag::string("#" + *tag));
        return out;
    }
    if (type_name(type) == "fireworks" || type_name(type) == "firework_explosion") {
        auto saved = detail::save_firework(protocol(), type_name(type), value);
        if (!saved) return std::unexpected(name + ": invalid or unsupported value");
        return std::move(*saved);
    }
    if (type_name(type) == "instrument" || type_name(type) == "use_cooldown") {
        auto saved = type_name(type) == "instrument" ? detail::save_instrument(protocol(), value, ctx)
                                                      : detail::save_use_cooldown(value);
        if (!saved) return std::unexpected(name + ": invalid or unsupported value");
        return std::move(*saved);
    }
    if (type_name(type) == "death_protection") {
        auto saved = detail::save_death_protection(protocol(), value, ctx);
        if (!saved) return std::unexpected(name + ": invalid or unsupported value");
        return std::move(*saved);
    }
    if (type_name(type) == "food" || type_name(type) == "consumable") {
        auto saved = type_name(type) == "food" ? detail::save_food(value) : detail::save_consumable(protocol(), value, ctx);
        if (!saved) return std::unexpected(name + ": invalid or unsupported value");
        return std::move(*saved);
    }
    if (type_name(type) == "block_state" || type_name(type) == "bees") {
        auto saved = type_name(type) == "block_state" ? detail::save_block_state(value) : detail::save_bees(value);
        if (!saved) return std::unexpected(name + ": invalid value");
        return std::move(*saved);
    }
    if (type_name(type) == "equippable") {
        auto saved = detail::save_equippable(protocol(), value);
        if (!saved) return std::unexpected(name + ": invalid value");
        return std::move(*saved);
    }
    if (detail::extra_component(protocol(), type_name(type))) {
        auto saved = detail::save_extra(type_name(type), value, ctx);
        if (!saved) return std::unexpected(name + " has an invalid value");
        return std::move(*saved);
    }
    if (detail::tool_component(type_name(type))) {
        auto saved = detail::save_tool(protocol(), type_name(type), value);
        if (!saved) return std::unexpected(name + ": invalid or unsupported value");
        return std::move(*saved);
    }
    if (detail::record_component(type_name(type))) {
        auto saved = detail::save_record(protocol(), type_name(type), value, text_form(protocol()));
        if (!saved) return std::unexpected(name + ": invalid or unsupported value");
        return std::move(*saved);
    }
    Reader r(value);
    const auto done = [&](nbt::Tag t) -> std::expected<nbt::Tag, std::string> {
        if (r.remaining() != 0) return std::unexpected(name + ": trailing bytes");
        return t;
    };
    const auto failed = [&](const std::string& why) { return std::unexpected(std::format("{}: {}", name, why)); };
    const auto with_tooltip = [&](Tag out) -> std::expected<Tag, std::string> {
        const auto show = r.u8();
        if (!show || *show > 1) return failed("invalid tooltip flag");
        if (!*show) out.set("show_in_tooltip", Tag::boolean(false));
        return done(std::move(out));
    };
    const auto form = named_form(s, type);
    switch (form) {
    case Named::text_769:
    case Named::lore_769: {
        const bool lore = form == Named::lore_769;
        const auto count = lore ? r.varint() : Decoded<std::int32_t>(1);
        if (!count || *count < 0 || *count > max_entries) return failed("invalid text list");
        auto lines = Tag::list(TagType::string);
        for (std::int32_t i = 0; i < *count; ++i) {
            const auto text = nbt::read_network(r);
            std::string json;
            if (!text || !append_text_769(json, *text) || nbt::to_modified_utf8(json).size() > 65535)
                return failed("invalid or unsupported 1.21.4 text");
            if (!lore) return done(Tag::string(std::move(json)));
            lines.push(Tag::string(std::move(json)));
        }
        return done(std::move(lines));
    }
    case Named::unbreakable_769: return with_tooltip(Tag::compound());
    case Named::dye_769: {
        auto out = Tag::compound();
        const auto color = r.i32();
        if (!color) return failed("missing color");
        out.set("rgb", Tag::int_(*color));
        return with_tooltip(std::move(out));
    }
    case Named::trim: {
        // {material: "minecraft:gold", pattern: "minecraft:coast"}
        auto out = nbt::Tag::compound();
        const auto part = [&](bool material) -> std::expected<Tag, std::string> {
            const auto registry = material ? "trim_material" : "trim_pattern";
            if (s.protocol == 769) return holder_name(r, registry, ctx);
            auto saved = detail::save_trim_part(r, material, ctx);
            return saved ? std::expected<Tag, std::string>(std::move(*saved)) : std::unexpected(std::format("invalid {}", registry));
        };
        auto material = part(true);
        if (!material) return failed(material.error());
        auto pattern = part(false);
        if (!pattern) return failed(pattern.error());
        out.set("material", std::move(*material));
        out.set("pattern", std::move(*pattern));
        if (s.protocol == 769) return with_tooltip(std::move(out));
        return done(std::move(out));
    }
    case Named::banner_patterns: {
        // [{pattern: "minecraft:stripe_top", color: "red"}, ...]
        const auto count = r.varint();
        if (!count || *count < 0 || *count > max_entries) return failed("invalid list");
        auto list = nbt::Tag::list(nbt::TagType::end);
        for (std::int32_t i = 0; i < *count; ++i) {
            auto pattern = holder_name(r, "banner_pattern", ctx);
            if (!pattern) return failed(pattern.error());
            const auto color = r.varint();
            if (!color || *color < 0 || *color >= static_cast<std::int32_t>(std::size(dye_colors))) return failed("invalid color");
            auto layer = nbt::Tag::compound();
            layer.set("pattern", std::move(*pattern));
            layer.set("color", nbt::Tag::string(std::string(dye_colors[*color])));
            list.push(std::move(layer));
        }
        return done(std::move(list));
    }
    case Named::painting: {
        auto entry = holder_name(r, "painting_variant", ctx);
        if (!entry) return failed(entry.error());
        return done(std::move(*entry));
    }
    case Named::registry_variant: {
        const auto registry = variant_registry(type_name(type));
        // Chicken variants carry a flag before the registry id (the cold
        // chicken in components/java-1.21.8.tsv). Only that form is recorded.
        if (registry == "chicken_variant" && r.boolean() != true) return failed("expected chicken variant registry id");
        const auto id = r.varint();
        const auto entry = id && *id >= 0 && ctx.name_of ? ctx.name_of(registry, static_cast<std::uint32_t>(*id)) : std::nullopt;
        if (!entry) return failed(std::format("unknown entry of {}", registry));
        return done(nbt::Tag::string(std::string(*entry)));
    }
    case Named::fish_pattern: {
        const auto id = r.varint();
        if (!id) return failed("missing tropical fish pattern");
        const auto pattern = std::ranges::find(fish_patterns, *id, &FishPattern::id);
        if (pattern == std::end(fish_patterns)) return failed("unknown tropical fish pattern");
        return done(nbt::Tag::string(std::string(pattern->key)));
    }
    case Named::axolotl_variant: {
        const auto id = r.varint();
        if (!id || *id < 0 || std::cmp_greater_equal(*id, std::size(axolotl_variants))) return failed("invalid axolotl variant");
        return done(nbt::Tag::string(std::string(axolotl_variants[*id])));
    }
    case Named::salmon_size: {
        const auto id = r.varint();
        if (!id || *id < 0 || std::cmp_greater_equal(*id, std::size(salmon_sizes))) return failed("invalid salmon size");
        return done(nbt::Tag::string(std::string(salmon_sizes[*id])));
    }
    case Named::base_color: {
        const auto color = r.varint();
        if (!color || *color < 0 || *color >= static_cast<std::int32_t>(std::size(dye_colors))) return failed("invalid color");
        return done(nbt::Tag::string(std::string(dye_colors[*color])));
    }
    case Named::enchantments: {
        // {"minecraft:sharpness": 3, ...}
        const auto count = r.varint();
        if (!count || *count < 0) return failed("invalid list");
        auto levels = nbt::Tag::compound();
        for (std::int32_t i = 0; i < *count; ++i) {
            const auto id = r.varint();
            const auto level = r.varint();
            if (!id || !level) return failed("truncated");
            const auto entry = ctx.name_of ? ctx.name_of("enchantment", static_cast<std::uint32_t>(*id)) : std::nullopt;
            if (!entry) return failed(std::format("enchantment id {} has no name", *id));
            if (s.protocol == 769 && (*level < 1 || *level > 255 || levels.find(*entry))) return failed("invalid enchantment");
            levels.set(std::string(*entry), nbt::Tag::int_(*level));
        }
        if (s.protocol == 769) {
            auto out = Tag::compound();
            out.set("levels", std::move(levels));
            return with_tooltip(std::move(out));
        }
        return done(std::move(levels));
    }
    case Named::none: break;
    }
    if (!mirrors(s, type)) return std::unexpected(name + " has no save form in Circuit yet");
    const auto& n = resolve(s, s.components[type].node);
    switch (n.op) {
    case SchemaOp::void_: return done(nbt::Tag::compound());
    case SchemaOp::nbt_: {
        auto t = nbt::read_network(r);
        if (!t || !mirrored_nbt(s.protocol, type_name(type), *t)) return failed("invalid NBT");
        return done(std::move(*t));
    }
    case SchemaOp::varint_: {
        const auto v = r.varint();
        if (!v) return std::unexpected(name + ": truncated");
        return done(nbt::Tag::int_(*v));
    }
    case SchemaOp::i32_: {
        const auto v = r.i32();
        if (!v) return std::unexpected(name + ": truncated");
        return done(nbt::Tag::int_(*v));
    }
    case SchemaOp::f32_: {
        const auto v = r.f32();
        if (!v) return std::unexpected(name + ": truncated");
        return done(nbt::Tag::float_(*v));
    }
    case SchemaOp::boolean_: {
        const auto v = r.u8();
        if (!v) return std::unexpected(name + ": truncated");
        if (s.protocol == 769 && *v > 1) return failed("invalid flag");
        return done(nbt::Tag::boolean(*v != 0));
    }
    case SchemaOp::string_: {
        const auto v = r.string();
        if (!v || nbt::to_modified_utf8(*v).size() > 65535 ||
            (s.protocol == 769 && !valid_identifier(*v))) return failed("invalid string");
        return done(nbt::Tag::string(*v));
    }
    case SchemaOp::mapper_: {
        const auto v = r.varint();
        if (!v) return std::unexpected(name + ": truncated");
        for (std::uint32_t i = 0; i < n.b; ++i)
            if (s.mappings[n.a + i].key == *v) return done(nbt::Tag::string(schema_string(s.mappings[n.a + i].value)));
        return std::unexpected(name + ": value outside its enumeration");
    }
    case SchemaOp::array_: {
        if (n.b != 0 || resolve(s, n.a).op != SchemaOp::nbt_) break;
        const auto count = r.varint();
        if (!count || *count < 0) return std::unexpected(name + ": invalid list");
        const bool lore = protocol() == 772 && type_name(type) == "lore";
        std::vector<Tag> entries;
        for (std::int32_t i = 0; i < *count; ++i) {
            auto t = nbt::read_network(r);
            if (!t) return std::unexpected(name + ": invalid NBT");
            if (!lore && !entries.empty() && t->type() != entries.front().type()) return std::unexpected(name + ": mixed list");
            if (lore && &nbt::list_element(*t) != &*t) return std::unexpected(name + ": ambiguous lore entry");
            entries.push_back(std::move(*t));
        }
        return done(nbt::list_elements(std::move(entries)));
    }
    default: break;
    }
    return std::unexpected(name + " has no save form in Circuit yet");
}

std::expected<Bytes, std::string> ComponentCodec::from_save(std::uint16_t type, const nbt::Tag& value, const ComponentContext& ctx) const {
    const auto& s = schema_of(schema_);
    if (type >= s.component_count) return std::unexpected("unknown component type");
    const std::string name = std::format("item component minecraft:{}", schema_string(s.components[type].name));
    Writer w;
    const auto bad = [&] { return std::unexpected(name + " with an invalid value"); };
    if (type_name(type) == "tooltip_display") {
        if (value.type() != TagType::compound) return bad();
        const auto* hide = value.find("hide_tooltip");
        const auto* list = value.find("hidden_components");
        if (value.keys().size() != (hide ? 1U : 0U) + (list ? 1U : 0U) ||
            (hide && (hide->type() != TagType::byte_ || (hide->integer() != 0 && hide->integer() != 1))) ||
            (list && (list->type() != TagType::list || list->items().size() > type_count() ||
                      (list->element() != TagType::string && list->element() != TagType::end)))) return bad();
        w.boolean(hide && hide->integer()).varint(list ? static_cast<std::int32_t>(list->items().size()) : 0);
        std::vector<bool> seen(type_count());
        if (list) for (const auto& entry : list->items()) {
            const auto id = type_id(entry.text());
            if (!id || seen[*id]) return bad();
            seen[*id] = true;
            w.varint(*id);
        }
        return canonical_value(type, w.bytes(), ctx);
    }
    if (type_name(type) == "pot_decorations") {
        if (value.type() != TagType::list || value.items().size() > 4 ||
            (value.element() != TagType::string && value.element() != TagType::end)) return bad();
        const auto* table = ContentTables::for_protocol(protocol());
        if (!table) return bad();
        w.varint(4);
        for (std::size_t i = 0; i < 4; ++i) {
            const auto item = table->item_id(i < value.items().size() ? value.items()[i].text() : "minecraft:brick");
            if (!item || *item <= 0) return bad();
            w.varint(*item);
        }
        return canonical_value(type, w.bytes(), ctx);
    }
    if (type_name(type) == "provides_trim_material") {
        if (value.type() != TagType::string || !ctx.id_of) return bad();
        const auto id = ctx.id_of("trim_material", value.text());
        if (!id || *id >= std::numeric_limits<std::int32_t>::max()) return bad();
        w.boolean(true).varint(static_cast<std::int32_t>(*id + 1));
        return canonical_value(type, w.bytes(), ctx);
    }
    if (type_name(type) == "jukebox_playable") {
        const auto* song = &value;
        bool tooltip = true;
        if (protocol() == 769) {
            const auto show = tooltip_769(value, "song");
            if (!show) return bad();
            tooltip = *show;
            song = value.find("song");
        }
        if (!song || song->type() != TagType::string || !ctx.id_of) return bad();
        const auto id = ctx.id_of("jukebox_song", song->text());
        if (!id || *id >= std::numeric_limits<std::int32_t>::max()) return bad();
        w.boolean(true).varint(static_cast<std::int32_t>(*id + 1));
        if (protocol() == 769) w.boolean(tooltip);
        return canonical_value(type, w.bytes(), ctx);
    }
    if (type_name(type) == "damage_resistant") {
        const auto* field = value.find("types");
        if (value.type() != nbt::TagType::compound || value.keys().size() != 1 || !field ||
            field->type() != nbt::TagType::string || !field->text().starts_with('#')) return bad();
        const auto tag = std::string_view(field->text()).substr(1);
        if (!valid_identifier(tag) || tag.starts_with(':') || !tag.contains(':')) return bad();
        return canonical_value(type, w.string(tag).bytes(), ctx);
    }
    if (type_name(type) == "fireworks" || type_name(type) == "firework_explosion") {
        auto encoded = detail::load_firework(protocol(), type_name(type), value);
        if (!encoded) return bad();
        return canonical_value(type, *encoded, ctx);
    }
    if (type_name(type) == "instrument" || type_name(type) == "use_cooldown") {
        auto encoded = type_name(type) == "instrument" ? detail::load_instrument(protocol(), value, ctx)
                                                        : detail::load_use_cooldown(value);
        if (!encoded) return bad();
        return canonical_value(type, *encoded, ctx);
    }
    if (type_name(type) == "death_protection") {
        auto encoded = detail::load_death_protection(protocol(), value, ctx);
        if (!encoded) return bad();
        return canonical_value(type, *encoded, ctx);
    }
    if (type_name(type) == "food" || type_name(type) == "consumable") {
        auto encoded = type_name(type) == "food" ? detail::load_food(value) : detail::load_consumable(protocol(), value, ctx);
        if (!encoded) return bad();
        return canonical_value(type, *encoded, ctx);
    }
    if (type_name(type) == "block_state" || type_name(type) == "bees") {
        auto encoded = type_name(type) == "block_state" ? detail::load_block_state(value) : detail::load_bees(value);
        if (!encoded) return bad();
        return canonical_value(type, *encoded, ctx);
    }
    if (type_name(type) == "equippable") {
        const auto encoded = detail::load_equippable(protocol(), value);
        if (!encoded) return bad();
        return canonical_value(type, *encoded, ctx);
    }
    if (detail::extra_component(protocol(), type_name(type))) {
        const auto encoded = detail::load_extra(type_name(type), value, ctx);
        if (!encoded) return bad();
        return canonical_value(type, *encoded, ctx);
    }
    if (detail::tool_component(type_name(type))) {
        const auto encoded = detail::load_tool(protocol(), type_name(type), value);
        if (!encoded) return bad();
        return canonical_value(type, *encoded, ctx);
    }
    if (detail::record_component(type_name(type))) {
        const auto encoded = detail::load_record(protocol(), type_name(type), value, text_form(protocol()));
        if (!encoded) return bad();
        return canonical_value(type, *encoded, ctx);
    }
    const auto form = named_form(s, type);
    switch (form) {
    case Named::text_769:
    case Named::lore_769: {
        const auto write_text = [&](const Tag& line) {
            if (line.type() != TagType::string || nbt::to_modified_utf8(line.text()).size() > 65535) return false;
            const auto json = Json::parse(line.text());
            const auto text = json ? parse_text_769(*json) : std::nullopt;
            if (!text) return false;
            nbt::write_network(w, *text);
            return true;
        };
        if (form == Named::lore_769) {
            if (value.type() != TagType::list || value.items().size() > max_entries) return bad();
            w.varint(static_cast<std::int32_t>(value.items().size()));
            for (const auto& line : value.items())
                if (!write_text(line)) return bad();
        } else if (!write_text(value)) return bad();
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::unbreakable_769:
    case Named::dye_769: {
        const bool dye = form == Named::dye_769;
        const auto show = tooltip_769(value, dye ? "rgb" : "");
        if (!show) return bad();
        if (dye) {
            const auto* color = value.find("rgb");
            if (color->type() != TagType::int_) return bad();
            w.i32(static_cast<std::int32_t>(color->integer()));
        }
        w.boolean(*show);
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::trim: {
        const auto* material = value.find("material");
        const auto* pattern = value.find("pattern");
        if (s.protocol == 772) {
            if (value.type() != nbt::TagType::compound || value.keys().size() != 2 || !material || !pattern ||
                !detail::load_trim_part(w, *material, true, ctx) || !detail::load_trim_part(w, *pattern, false, ctx)) return bad();
            return canonical_value(type, w.bytes(), ctx);
        }
        const auto m = material ? holder_id(*material, "trim_material", ctx) : std::nullopt;
        const auto p = pattern ? holder_id(*pattern, "trim_pattern", ctx) : std::nullopt;
        if (value.type() != nbt::TagType::compound || !m || !p) return bad();
        w.varint(*m).varint(*p);
        const auto show = tooltip_769(value, "material", "pattern");
        if (!show) return bad();
        w.boolean(*show);
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::banner_patterns: {
        if (value.type() != TagType::list || value.items().size() > max_entries ||
            (value.element() != TagType::compound && value.element() != TagType::end)) return bad();
        w.varint(static_cast<std::int32_t>(value.items().size()));
        for (const auto& layer : value.items()) {
            const auto* pattern = layer.type() == nbt::TagType::compound ? layer.find("pattern") : nullptr;
            const auto* color = layer.type() == nbt::TagType::compound ? layer.find("color") : nullptr;
            const auto c = color && color->type() == TagType::string ? dye_id(color->text()) : std::nullopt;
            if (!pattern || !c || layer.keys().size() != 2) return bad();
            if (pattern->type() == TagType::compound) {
                const auto* asset = pattern->find("asset_id");
                const auto* key = pattern->find("translation_key");
                if (pattern->keys().size() != 2 || !asset || asset->type() != TagType::string ||
                    !valid_identifier(asset->text()) || !key || key->type() != TagType::string) return bad();
                w.varint(0).string(asset->text()).string(key->text());
            } else {
                const auto p = holder_id(*pattern, "banner_pattern", ctx);
                if (!p) return bad();
                w.varint(*p);
            }
            w.varint(*c);
        }
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::painting: {
        const auto entry = holder_id(value, "painting_variant", ctx);
        if (!entry) return bad();
        w.varint(*entry);
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::registry_variant: {
        const auto registry = variant_registry(type_name(type));
        const auto entry = holder_id(value, registry, ctx);
        if (!entry) return bad();
        if (registry == "chicken_variant") w.boolean(true);
        w.varint(*entry - 1);
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::fish_pattern: {
        if (value.type() != nbt::TagType::string) return bad();
        const auto pattern = std::ranges::find(fish_patterns, value.text(), &FishPattern::key);
        if (pattern == std::end(fish_patterns)) return bad();
        w.varint(pattern->id);
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::axolotl_variant: {
        if (value.type() != nbt::TagType::string) return bad();
        const auto it = std::ranges::find(axolotl_variants, value.text());
        if (it == std::end(axolotl_variants)) return bad();
        w.varint(static_cast<std::int32_t>(it - std::begin(axolotl_variants)));
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::salmon_size: {
        if (value.type() != nbt::TagType::string) return bad();
        const auto it = std::ranges::find(salmon_sizes, value.text());
        if (it == std::end(salmon_sizes)) return bad();
        w.varint(static_cast<std::int32_t>(it - std::begin(salmon_sizes)));
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::base_color: {
        const auto c = value.type() == nbt::TagType::string ? dye_id(value.text()) : std::nullopt;
        if (!c) return bad();
        w.varint(*c);
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::enchantments: {
        if (!ctx.synced || !ctx.synced("enchantment"))
            return std::unexpected(name + ": the enchantment registry is not synchronized without the official data pack");
        const bool legacy = s.protocol == 769;
        const auto show = legacy ? tooltip_769(value, "levels") : std::optional(true);
        if (!show) return bad();
        const auto& levels = legacy ? *value.find("levels") : value;
        if (levels.type() != nbt::TagType::compound) return bad();
        w.varint(static_cast<std::int32_t>(levels.keys().size()));
        for (std::size_t i = 0; i < levels.keys().size(); ++i) {
            const auto id = ctx.id_of ? ctx.id_of("enchantment", levels.keys()[i]) : std::nullopt;
            const auto level = whole(levels.items()[i]);
            if (!id || !level || *level < 1 || *level > 255) return bad();
            w.varint(static_cast<std::int32_t>(*id)).varint(static_cast<std::int32_t>(*level));
        }
        if (legacy) w.boolean(*show);
        return canonical_value(type, w.bytes(), ctx);
    }
    case Named::none: break;
    }
    if (!mirrors(s, type)) return std::unexpected(s.protocol == 769 ? name + " has no 1.21.4 save form in Circuit yet" : name);
    const auto& n = resolve(s, s.components[type].node);
    switch (n.op) {
    case SchemaOp::void_:
        if (value.type() != nbt::TagType::compound || !value.keys().empty()) return bad();
        break;
    case SchemaOp::nbt_:
        if (!mirrored_nbt(s.protocol, type_name(type), value)) return bad();
        nbt::write_network(w, value);
        break;
    case SchemaOp::varint_: case SchemaOp::i32_: {
        const auto v = whole(value);
        if (!v || *v < INT32_MIN || *v > INT32_MAX) return bad();
        if (n.op == SchemaOp::varint_) w.varint(static_cast<std::int32_t>(*v));
        else w.i32(static_cast<std::int32_t>(*v));
        break;
    }
    case SchemaOp::f32_:
        if (value.type() == nbt::TagType::float_ || value.type() == nbt::TagType::double_) w.f32(static_cast<float>(value.real()));
        else if (const auto v = whole(value)) w.f32(static_cast<float>(*v));
        else return bad();
        break;
    case SchemaOp::boolean_: {
        const auto v = whole(value);
        if (!v || (s.protocol == 769 && (value.type() != TagType::byte_ || (*v != 0 && *v != 1)))) return bad();
        w.boolean(*v != 0);
        break;
    }
    case SchemaOp::string_:
        if (value.type() != nbt::TagType::string || (s.protocol == 769 && !valid_identifier(value.text()))) return bad();
        w.string(value.text());
        break;
    case SchemaOp::mapper_: {
        if (value.type() != nbt::TagType::string) return bad();
        std::optional<std::int32_t> key;
        for (std::uint32_t i = 0; i < n.b; ++i)
            if (schema_string(s.mappings[n.a + i].value) == value.text()) key = s.mappings[n.a + i].key;
        if (!key) return bad();
        w.varint(*key);
        break;
    }
    case SchemaOp::array_:
        if (value.type() != nbt::TagType::list) return bad();
        w.varint(static_cast<std::int32_t>(value.items().size()));
        for (const auto& item : value.items())
            nbt::write_network(w, protocol() == 772 && type_name(type) == "lore" ? nbt::list_element(item) : item);
        break;
    default: return std::unexpected(name);
    }
    // The value then goes through the same checks as one from a client.
    return canonical_value(type, w.bytes(), ctx);
}

std::expected<Bytes, std::string> ComponentCodec::canonical_value(std::uint16_t type, std::span<const std::byte> value,
                                                                   const ComponentContext& ctx) const {
    if (type >= type_count()) return std::unexpected("unknown component type");
    Transcoder t(schema_of(schema_), ctx);
    Reader r(value);
    Writer w;
    if (!t.value(r, w, type)) return std::unexpected(t.error());
    if (r.remaining() != 0) return std::unexpected(std::format("component minecraft:{}: trailing bytes", type_name(type)));
    return w.take();
}

long ComponentCodec::enchantment_level(const contracts::ComponentPatch& patch, std::uint32_t enchantment) const {
    if (patch.empty() || patch.protocol() != protocol()) return 0;
    const auto type = type_id("enchantments");
    if (!type) return 0;
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        // Canonical form: a count, then (enchantment id, level) pairs; 1.21.4
        // adds the tooltip flag after them.
        Reader r(a.value);
        const auto count = r.varint();
        for (std::int32_t i = 0; count && i < *count; ++i) {
            const auto id = r.varint();
            const auto level = r.varint();
            if (!id || !level) return 0;
            if (static_cast<std::uint32_t>(*id) == enchantment) return *level;
        }
    }
    return 0;
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::enchanted(std::span<const std::pair<std::uint32_t, std::int32_t>> levels,
                                                                                const ComponentContext& ctx) const {
    const auto type = type_id("enchantments");
    if (!type) return std::unexpected("no enchantments component");
    Writer w;
    w.varint(static_cast<std::int32_t>(levels.size()));
    for (const auto& [id, level] : levels) w.varint(static_cast<std::int32_t>(id)).varint(level);
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) {
        // 1.21.4's form ends with whether the tooltip shows them.
        w.boolean(true);
        value = canonical_value(*type, w.bytes(), ctx);
    }
    if (!value) return std::unexpected(value.error());
    return contracts::ComponentPatch::make(protocol(), {{*type, std::move(*value)}}, {}, {});
}

std::vector<std::pair<std::uint32_t, std::int32_t>> ComponentCodec::enchantments_of(const contracts::ComponentPatch& patch, bool stored) const {
    std::vector<std::pair<std::uint32_t, std::int32_t>> out;
    const auto type = type_id(stored ? "stored_enchantments" : "enchantments");
    if (patch.empty() || patch.protocol() != protocol() || !type) return out;
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        Reader r(a.value);
        const auto count = r.varint();
        if (!count) continue;
        auto levels = merged_levels(r, *count);
        if (!levels) return {};
        out = std::move(*levels);
        // Worlds from before the check on admission may hold other levels.
        std::erase_if(out, [](const auto& entry) { return entry.second < 1; });
        for (auto& [_, level] : out) level = std::min(level, 255);
    }
    return out;
}

std::optional<std::vector<ComponentCodec::AttributeRecord>> ComponentCodec::attributes_of(const contracts::ComponentPatch& patch) const {
    if (patch.empty() || patch.protocol() != protocol()) return {};
    const auto type = type_id("attribute_modifiers");
    if (!type) return {};
    if (std::ranges::binary_search(patch.removed(), *type)) return std::vector<AttributeRecord>{};
    const auto found = std::ranges::find(patch.added(), *type, &contracts::ComponentPatch::Added::type);
    if (found == patch.added().end()) return {};
    auto records = detail::attribute_records(protocol(), found->value);
    if (!records) return std::vector<AttributeRecord>{};
    for (auto& record : *records)
        if (record.id.starts_with("minecraft:")) record.id.erase(0, 10);
    return records;
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_enchantments(
    const contracts::ComponentPatch& base, bool stored, std::span<const std::pair<std::uint32_t, std::int32_t>> levels, bool keep_empty,
    std::int32_t repair_cost, const ComponentContext& ctx) const {
    const auto type = type_id(stored ? "stored_enchantments" : "enchantments");
    const auto cost_type = type_id("repair_cost");
    if (!type || !cost_type) return std::unexpected("no enchantment components");
    // 1.21.4's form ends with whether the tooltip shows them: kept as it was.
    std::optional<bool> flag;
    for (const auto& a : base.added())
        if (a.type == *type && !a.value.empty()) flag = a.value.back() != std::byte{0};
    std::vector<contracts::ComponentPatch::Added> added;
    for (const auto& a : base.added())
        if (a.type != *type && a.type != *cost_type) added.push_back(a);
    if (!levels.empty() || keep_empty) {
        Writer w;
        w.varint(static_cast<std::int32_t>(levels.size()));
        for (const auto& [id, level] : levels) w.varint(static_cast<std::int32_t>(id)).varint(level);
        auto value = canonical_value(*type, w.bytes(), ctx);
        if (!value) {
            w.boolean(flag.value_or(true));
            value = canonical_value(*type, w.bytes(), ctx);
        }
        if (!value) return std::unexpected(value.error());
        added.push_back({*type, std::move(*value)});
    }
    if (repair_cost > 0) {
        Writer w;
        w.varint(repair_cost);
        auto value = canonical_value(*cost_type, w.bytes(), ctx);
        if (!value) return std::unexpected(value.error());
        added.push_back({*cost_type, std::move(*value)});
    }
    std::ranges::sort(added, {}, &contracts::ComponentPatch::Added::type);
    std::vector<std::uint16_t> removed;
    for (const auto r : base.removed())
        if (r != *type && r != *cost_type) removed.push_back(r);
    if (added.empty() && removed.empty()) return contracts::ComponentPatch{};
    return contracts::ComponentPatch::make(protocol(), std::move(added), std::move(removed), base.typed());
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_banner_layer(const contracts::ComponentPatch& base,
                                                                                        std::uint32_t pattern, std::uint32_t color,
                                                                                        const ComponentContext& ctx) const {
    const auto type = type_id("banner_patterns");
    if (!type) return std::unexpected("no banner_patterns component");
    // The layers so far (a count, then each layer's pattern holder and
    // color), then the new one as a registry reference (id + 1).
    std::int32_t count = 0;
    std::span<const std::byte> layers;
    for (const auto& a : base.added())
        if (a.type == *type) {
            Reader r(a.value);
            const auto n = r.varint();
            if (!n) return std::unexpected("banner_patterns: unreadable");
            count = *n;
            layers = std::span(a.value).subspan(a.value.size() - r.remaining());
        }
    Writer w;
    w.varint(count + 1);
    w.raw(layers);
    w.varint(static_cast<std::int32_t>(pattern) + 1).varint(static_cast<std::int32_t>(color));
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) return std::unexpected(value.error());
    std::vector<contracts::ComponentPatch::Added> added;
    for (const auto& a : base.added())
        if (a.type != *type) added.push_back(a);
    added.push_back({*type, std::move(*value)});
    std::ranges::sort(added, {}, &contracts::ComponentPatch::Added::type);
    std::vector<std::uint16_t> removed;
    for (const auto r : base.removed())
        if (r != *type) removed.push_back(r);
    return contracts::ComponentPatch::make(protocol(), std::move(added), std::move(removed), base.typed());
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_trim(const contracts::ComponentPatch& base, std::uint32_t material,
                                                                                std::uint32_t pattern, const ComponentContext& ctx) const {
    const auto type = type_id("trim");
    if (!type) return std::unexpected("no trim component");
    // Both holders as registry references (id + 1).
    Writer w;
    w.varint(static_cast<std::int32_t>(material) + 1).varint(static_cast<std::int32_t>(pattern) + 1);
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) {
        // 1.21.4's form ends with whether the tooltip shows it.
        w.boolean(true);
        value = canonical_value(*type, w.bytes(), ctx);
    }
    if (!value) return std::unexpected(value.error());
    std::vector<contracts::ComponentPatch::Added> added;
    for (const auto& a : base.added())
        if (a.type != *type) added.push_back(a);
    added.push_back({*type, std::move(*value)});
    std::ranges::sort(added, {}, &contracts::ComponentPatch::Added::type);
    std::vector<std::uint16_t> removed;
    for (const auto r : base.removed())
        if (r != *type) removed.push_back(r);
    return contracts::ComponentPatch::make(protocol(), std::move(added), std::move(removed), base.typed());
}


std::expected<contracts::ComponentPatch, std::string> ComponentCodec::writable_book(std::int32_t pages, const ComponentContext& ctx) const {
    const auto type = type_id("writable_book_content");
    if (!type) return std::unexpected("no writable_book_content component");
    // Pages "1" to "n", none filtered.
    Writer w;
    w.varint(pages);
    for (std::int32_t k = 1; k <= pages; ++k) w.string(std::to_string(k)).boolean(false);
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) return std::unexpected(value.error());
    return contracts::ComponentPatch::make(protocol(), {{*type, std::move(*value)}}, {}, {});
}

namespace {
// `base` without the components `gone`, with `added` (none: nothing more).
contracts::ComponentPatch replaced(const contracts::ComponentPatch& base, std::int32_t protocol, std::span<const std::uint16_t> gone,
                                   std::optional<contracts::ComponentPatch::Added> added) {
    std::vector<contracts::ComponentPatch::Added> out;
    for (const auto& a : base.added())
        if (std::ranges::find(gone, a.type) == gone.end() && (!added || a.type != added->type)) out.push_back(a);
    if (added) out.push_back(std::move(*added));
    std::ranges::sort(out, {}, &contracts::ComponentPatch::Added::type);
    std::vector<std::uint16_t> removed;
    for (const auto r : base.removed())
        if (std::ranges::find(gone, r) == gone.end() && (!added || r != added->type)) removed.push_back(r);
    if (out.empty() && removed.empty()) return contracts::ComponentPatch{};
    return contracts::ComponentPatch::make(protocol, std::move(out), std::move(removed), base.typed());
}
} // namespace

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_book_pages(const contracts::ComponentPatch& base,
                                                                                      std::span<const std::string> pages,
                                                                                      const ComponentContext& ctx) const {
    const auto type = type_id("writable_book_content");
    if (!type) return std::unexpected("no writable_book_content component");
    Writer w;
    w.varint(static_cast<std::int32_t>(pages.size()));
    for (const auto& p : pages) w.string(p).boolean(false);
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) return std::unexpected(value.error());
    return replaced(base, protocol(), {}, contracts::ComponentPatch::Added{*type, std::move(*value)});
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::signed_book(const contracts::ComponentPatch& base,
                                                                                  std::span<const std::string> pages, std::string_view title,
                                                                                  std::string_view author, const ComponentContext& ctx) const {
    const auto writable = type_id("writable_book_content");
    const auto written = type_id("written_book_content");
    if (!writable || !written) return std::unexpected("no book content components");
    // The title (no filtered title), the author, generation 0, the pages as
    // plain text (none filtered), resolved.
    Writer w;
    w.string(std::string(title)).boolean(false).string(std::string(author)).varint(0).varint(static_cast<std::int32_t>(pages.size()));
    for (const auto& p : pages) {
        nbt::write_network(w, nbt::Tag::string(p));
        w.boolean(false);
    }
    w.boolean(true);
    auto value = canonical_value(*written, w.bytes(), ctx);
    if (!value) return std::unexpected(value.error());
    const std::array gone{*writable};
    return replaced(base, protocol(), gone, contracts::ComponentPatch::Added{*written, std::move(*value)});
}

namespace {
// A written book content's generation and where its bytes start and end:
// the title (and its filtered form) and the author come first.
struct Generation {
    std::size_t start{}, end{};
    std::int32_t value{};
};
std::optional<Generation> generation_at(std::span<const std::byte> value) {
    Reader r(value);
    const auto title = r.string();
    const auto filtered = r.boolean();
    if (!title || !filtered || (*filtered && !r.string()) || !r.string()) return std::nullopt;
    const auto start = r.position_in_input();
    const auto generation = r.varint();
    if (!generation) return std::nullopt;
    return Generation{start, r.position_in_input(), *generation};
}
} // namespace

std::optional<std::int32_t> ComponentCodec::book_generation(const contracts::ComponentPatch& patch) const {
    const auto written = type_id("written_book_content");
    if (!written || patch.empty() || patch.protocol() != protocol()) return std::nullopt;
    for (const auto& a : patch.added())
        if (a.type == *written) {
            const auto found = generation_at(a.value);
            return found ? std::optional(found->value) : std::nullopt;
        }
    return std::nullopt;
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_book_generation(const contracts::ComponentPatch& base,
                                                                                           std::int32_t generation,
                                                                                           const ComponentContext& ctx) const {
    const auto written = type_id("written_book_content");
    if (!written || base.protocol() != protocol()) return std::unexpected("no written book content");
    for (const auto& a : base.added()) {
        if (a.type != *written) continue;
        const auto found = generation_at(a.value);
        if (!found) return std::unexpected("invalid written book content");
        const auto value = std::span<const std::byte>(a.value);
        Writer w;
        w.raw(value.first(found->start)).varint(generation).raw(value.subspan(found->end));
        auto canonical = canonical_value(*written, w.bytes(), ctx);
        if (!canonical) return std::unexpected(canonical.error());
        return replaced(base, protocol(), {}, contracts::ComponentPatch::Added{*written, std::move(*canonical)});
    }
    return std::unexpected("no written book content");
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::pot_decorations(
    std::span<const std::uint16_t, 4> items, const ComponentContext& ctx,
    const std::function<std::optional<std::int32_t>(std::uint16_t)>& wire_of) const {
    const auto type = type_id("pot_decorations");
    if (!type) return std::unexpected("no pot_decorations component");
    // The four items as plain ids (client/special_d: both versions).
    Writer w;
    w.varint(static_cast<std::int32_t>(items.size()));
    for (const auto item : items) {
        const auto wire = wire_of(item);
        if (!wire) return std::unexpected(std::format("pot_decorations: item {} has no id in this protocol", item));
        w.varint(*wire);
    }
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) return std::unexpected(value.error());
    return contracts::ComponentPatch::make(protocol(), {{*type, std::move(*value)}}, {}, {});
}

std::optional<contracts::ComponentPatch> ComponentCodec::washed_banner(const contracts::ComponentPatch& base,
                                                                         const ComponentContext& ctx) const {
    const auto type = type_id("banner_patterns");
    if (!type || base.empty() || base.protocol() != protocol()) return {};
    const auto& schema = schema_of(schema_);
    const auto& patterns = resolve(schema, schema.components[*type].node);
    if (patterns.op != SchemaOp::container_ || patterns.b != 1) return {};
    const auto& list = resolve(schema, schema.fields[patterns.a].node);
    if (list.op != SchemaOp::array_ || list.b || list.c) return {};
    for (const auto& a : base.added()) {
        if (a.type != *type) continue;
        Reader r(a.value);
        const auto count = r.length(max_entries, 2);
        if (!count || !*count) return {};
        // A pattern holder may be inline. Decode each complete layer,
        // including the one being discarded, using the protocol schema.
        Transcoder decode(schema, ctx);
        Writer kept, last;
        kept.varint(static_cast<std::int32_t>(*count - 1));
        for (std::size_t i = 0; i < *count; ++i)
            if (!decode.node(r, i + 1 == *count ? last : kept, list.a)) return {};
        if (r.remaining()) return {};
        if (*count == 1) {
            const std::array gone{*type};
            return replaced(base, protocol(), gone, std::nullopt);
        }
        return replaced(base, protocol(), {}, contracts::ComponentPatch::Added{*type, kept.take()});
    }
    return {};
}

std::int32_t ComponentCodec::banner_layers(const contracts::ComponentPatch& patch) const {
    const auto type = type_id("banner_patterns");
    if (!type || patch.empty() || patch.protocol() != protocol()) return 0;
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        // The layers' count first.
        Reader r(a.value);
        const auto n = r.varint();
        return n && *n > 0 ? *n : 0;
    }
    return 0;
}

std::optional<std::int32_t> ComponentCodec::dyed_color_of(const contracts::ComponentPatch& patch) const {
    const auto type = type_id("dyed_color");
    if (!type || patch.empty() || patch.protocol() != protocol()) return std::nullopt;
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        // The color first (1.21.4's tooltip flag after it).
        Reader r(a.value);
        const auto rgb = r.i32();
        if (!rgb) return std::nullopt;
        return *rgb;
    }
    return std::nullopt;
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_dyed_color(const contracts::ComponentPatch& base, std::int32_t rgb,
                                                                                      const ComponentContext& ctx) const {
    const auto type = type_id("dyed_color");
    if (!type) return std::unexpected("no dyed_color component");
    std::optional<bool> flag;
    for (const auto& a : base.added())
        if (a.type == *type && a.value.size() == 5) flag = a.value.back() != std::byte{0};
    Writer w;
    w.i32(rgb);
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) {
        w.boolean(flag.value_or(true));
        value = canonical_value(*type, w.bytes(), ctx);
    }
    if (!value) return std::unexpected(value.error());
    return replaced(base, protocol(), {}, contracts::ComponentPatch::Added{*type, std::move(*value)});
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_component_from(const contracts::ComponentPatch& base,
                                                                                          const contracts::ComponentPatch& from,
                                                                                          std::string_view name) const {
    const auto type = type_id(name);
    if (!type) return std::unexpected(std::format("no {} component", name));
    for (const auto& a : from.added())
        if (a.type == *type) return replaced(base, protocol(), {}, a);
    const std::array gone{*type};
    return replaced(base, protocol(), gone, std::nullopt);
}

namespace {
// A firework explosion: its shape, colors, fade colors, trail and twinkle.
void write_explosion(Writer& w, std::int32_t shape, std::span<const std::int32_t> colors, std::span<const std::int32_t> fades, bool trail,
                     bool twinkle) {
    w.varint(shape).varint(static_cast<std::int32_t>(colors.size()));
    for (const auto c : colors) w.i32(c);
    w.varint(static_cast<std::int32_t>(fades.size()));
    for (const auto c : fades) w.i32(c);
    w.boolean(trail).boolean(twinkle);
}
} // namespace

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::firework_star(std::int32_t shape, std::span<const std::int32_t> colors,
                                                                                    bool trail, bool twinkle,
                                                                                    const ComponentContext& ctx) const {
    const auto type = type_id("firework_explosion");
    if (!type) return std::unexpected("no firework_explosion component");
    Writer w;
    write_explosion(w, shape, colors, {}, trail, twinkle);
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) return std::unexpected(value.error());
    return contracts::ComponentPatch::make(protocol(), {{*type, std::move(*value)}}, {}, {});
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_fade_colors(const contracts::ComponentPatch& base,
                                                                                       std::span<const std::int32_t> fades,
                                                                                       const ComponentContext& ctx) const {
    const auto type = type_id("firework_explosion");
    if (!type) return std::unexpected("no firework_explosion component");
    std::int32_t shape = 0;
    std::vector<std::int32_t> colors;
    bool trail = false, twinkle = false;
    for (const auto& a : base.added()) {
        if (a.type != *type) continue;
        Reader r(a.value);
        const auto s = r.varint();
        const auto n = r.length(max_entries, 4);
        if (!s || !n) return std::unexpected("firework_explosion: unreadable");
        shape = *s;
        for (std::size_t k = 0; k < *n; ++k) {
            const auto c = r.i32();
            if (!c) return std::unexpected("firework_explosion: unreadable");
            colors.push_back(*c);
        }
        const auto m = r.length(max_entries, 4);
        if (!m || !r.raw(*m * 4)) return std::unexpected("firework_explosion: unreadable");
        const auto has_trail = r.boolean();
        const auto has_twinkle = r.boolean();
        if (!has_trail || !has_twinkle) return std::unexpected("firework_explosion: unreadable");
        trail = *has_trail;
        twinkle = *has_twinkle;
    }
    Writer w;
    write_explosion(w, shape, colors, fades, trail, twinkle);
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) return std::unexpected(value.error());
    return replaced(base, protocol(), {}, contracts::ComponentPatch::Added{*type, std::move(*value)});
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::firework_rocket(std::int32_t flight,
                                                                                      std::span<const contracts::ComponentPatch> stars,
                                                                                      const ComponentContext& ctx) const {
    const auto type = type_id("fireworks");
    const auto explosion = type_id("firework_explosion");
    if (!type || !explosion) return std::unexpected("no fireworks components");
    std::vector<std::span<const std::byte>> explosions;
    for (const auto& star : stars)
        for (const auto& a : star.added())
            if (a.type == *explosion && star.protocol() == protocol()) explosions.emplace_back(a.value);
    Writer w;
    w.varint(flight).varint(static_cast<std::int32_t>(explosions.size()));
    for (const auto e : explosions) w.raw(e);
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) return std::unexpected(value.error());
    return contracts::ComponentPatch::make(protocol(), {{*type, std::move(*value)}}, {}, {});
}

std::optional<std::vector<std::string>> ComponentCodec::recipes_of(const contracts::ComponentPatch& patch) const {
    const auto type = type_id("recipes");
    if (!type || patch.empty() || patch.protocol() != protocol()) return std::nullopt;
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        // A list of ids, as NBT.
        Reader r(a.value);
        const auto tag = nbt::read_network(r);
        if (!tag) return std::nullopt;
        std::vector<std::string> out;
        if (tag->type() == nbt::TagType::list)
            for (const auto& e : tag->items())
                if (e.type() == nbt::TagType::string) out.push_back(e.text());
        return out;
    }
    return std::nullopt;
}

std::int32_t ComponentCodec::book_pages_of(const contracts::ComponentPatch& patch) const {
    const auto writable = type_id("writable_book_content");
    const auto written = type_id("written_book_content");
    if (patch.empty() || patch.protocol() != protocol()) return 0;
    for (const auto& a : patch.added()) {
        Reader r(a.value);
        if (writable && a.type == *writable) {
            // The pages first.
            const auto n = r.varint();
            return n && *n > 0 ? *n : 0;
        }
        if (written && a.type == *written) {
            // The title (and its filtered form), the author and the generation, then the pages.
            const auto title = r.string();
            const auto filtered = r.boolean();
            if (!title || !filtered || (*filtered && !r.string())) return 0;
            if (!r.string() || !r.varint()) return 0;
            const auto n = r.varint();
            return n && *n > 0 ? *n : 0;
        }
    }
    return 0;
}

std::expected<std::vector<contracts::ItemStack>, std::string> ComponentCodec::container_of(
    const contracts::ComponentPatch& patch, const ComponentContext& ctx,
    const std::function<std::optional<std::uint16_t>(std::int32_t)>& item_of, JoinDamage join, StackList list) const {
    const bool charged = list == StackList::charged_projectiles;
    const bool dense = list != StackList::container;
    const auto type = type_id(charged ? "charged_projectiles" : dense ? "bundle_contents" : "container");
    std::vector<contracts::ItemStack> out;
    if (patch.empty()) return out;
    if (!type || patch.protocol() != protocol()) return std::unexpected("container: incompatible patch protocol");
    if (list == StackList::bundle && std::ranges::find(patch.removed(), *type) != patch.removed().end())
        return std::unexpected("bundle: component removed");
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        // The slots as optional stacks: a count, then (when not 0) the item
        // and its components (client/shulker: both versions).
        Reader r(a.value);
        const auto n = r.varint();
        if (!n || *n < 0 || static_cast<std::size_t>(*n) > (charged ? max_nested_stacks : 256))
            return std::unexpected("container: invalid slot count");
        for (std::int32_t k = 0; k < *n; ++k) {
            const auto count = r.varint();
            if (!count || *count < 0 || *count > 99) return std::unexpected("container: invalid count");
            if (*count == 0) {
                if (dense) return std::unexpected("stack list: empty stack");
                out.emplace_back();
                continue;
            }
            const auto wire = r.varint();
            if (!wire || *wire <= 0 || static_cast<std::uint32_t>(*wire) >= ctx.items || !item_of)
                return std::unexpected("container: invalid item");
            const auto item = item_of(*wire);
            if (!item || !*item) return std::unexpected(std::format("container: unknown item {}", *wire));
            auto components = read(r, ctx);
            if (!components) return std::unexpected("container: " + components.error());
            contracts::ItemStack stack{*item, static_cast<std::uint8_t>(*count), 0, std::move(components->rest)};
            if (join) {
                if (!join(stack, protocol(), components->damage))
                    return std::unexpected("container: invalid damage component");
            } else if (components->damage) {
                if (!*components->damage || !std::in_range<std::uint16_t>(*components->damage))
                    return std::unexpected("container: unrepresentable damage component");
                stack.damage = static_cast<std::uint16_t>(*components->damage);
            }
            out.push_back(std::move(stack));
        }
        if (r.remaining()) return std::unexpected("container: trailing bytes");
        return out;
    }
    return out;
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_container(
    const contracts::ComponentPatch& base, std::span<const contracts::ItemStack> stacks, const ComponentContext& ctx,
    const std::function<std::optional<std::int32_t>(std::uint16_t)>& wire_of, SplitDamage split, StackList list) const {
    const bool charged = list == StackList::charged_projectiles;
    const bool dense = list != StackList::container;
    const auto type = type_id(charged ? "charged_projectiles" : dense ? "bundle_contents" : "container");
    if (!type) return std::unexpected("no container component");
    if (!base.empty() && base.protocol() != protocol()) return std::unexpected("container: incompatible base protocol");
    std::vector<contracts::ComponentPatch::Added> added;
    for (const auto& a : base.added())
        if (a.type != *type) added.push_back(a);
    if (list == StackList::bundle && std::ranges::find(base.removed(), *type) != base.removed().end())
        return std::unexpected("bundle: component removed");
    if (dense && std::ranges::any_of(stacks, [](const auto& stack) { return stack.empty() || stack.count > 99; }))
        return std::unexpected("stack list: invalid stack");
    std::size_t last = stacks.size();
    while (last > 0 && stacks[last - 1].empty()) --last;
    if (last > (charged ? max_nested_stacks : 256)) return std::unexpected("container: too many slots");
    if (last > 0) {
        Writer w;
        w.varint(static_cast<std::int32_t>(last));
        for (std::size_t k = 0; k < last; ++k) {
            const auto& s = stacks[k];
            w.varint(s.empty() ? 0 : s.count);
            if (s.empty()) continue;
            if (!s.components.empty() && s.components.protocol() != protocol())
                return std::unexpected("container: incompatible child protocol");
            const auto wire = wire_of ? wire_of(s.item) : std::nullopt;
            if (!wire) return std::unexpected(std::format("container: item {} has no id in this protocol", s.item));
            w.varint(*wire);
            if (split) {
                const auto parts = split(s);
                if (!parts) return std::unexpected("container: invalid damage component");
                write(w, parts->damage, parts->rest);
            } else {
                if (std::ranges::any_of(s.components.added(), [this](const auto& a) { return a.type == type_id("damage"); }))
                    return std::unexpected("container: raw damage requires item defaults");
                write(w, s.damage ? std::optional<std::int32_t>(s.damage) : std::nullopt, s.components);
            }
        }
        auto value = canonical_value(*type, w.bytes(), ctx);
        if (!value) return std::unexpected(value.error());
        added.push_back({*type, std::move(*value)});
    }
    std::ranges::sort(added, {}, &contracts::ComponentPatch::Added::type);
    std::vector<std::uint16_t> removed;
    for (const auto r : base.removed())
        if (r != *type) removed.push_back(r);
    if (added.empty() && removed.empty()) return contracts::ComponentPatch{};
    return contracts::ComponentPatch::make(protocol(), std::move(added), std::move(removed), base.typed());
}

std::optional<std::uint32_t> ComponentCodec::potion_of(const contracts::ComponentPatch& patch) const {
    const auto type = type_id("potion_contents");
    if (patch.empty() || patch.protocol() != protocol() || !type) return std::nullopt;
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        // Whether there is a potion, then its id.
        Reader r(a.value);
        const auto has = r.boolean();
        if (!has || !*has) return std::nullopt;
        const auto id = r.varint();
        if (!id || *id < 0) return std::nullopt;
        return static_cast<std::uint32_t>(*id);
    }
    return std::nullopt;
}

namespace {
// Both call sites decode the same potion layout. The historical effects
// projection skips hidden levels and ignores the display suffix. Arrows
// need the complete component and cannot represent a hidden chain.
std::optional<ComponentCodec::PotionContents> read_potion(Reader& r, bool strict) {
    ComponentCodec::PotionContents out;
    const auto has = r.boolean();
    if (!has) return {};
    if (*has) {
        const auto potion = r.varint();
        if (!potion || (strict && *potion < 0)) return {};
        out.potion = static_cast<std::uint32_t>(*potion);
    }
    const auto colored = r.boolean();
    if (!colored) return {};
    if (*colored) {
        const auto color = r.i32();
        if (!color) return {};
        out.color = *color;
    }
    const auto n = r.varint();
    if (!n || *n < 0 || *n > 1024) return {};
    for (std::int32_t k = 0; k < *n; ++k) {
        const auto id = r.varint();
        if (!id) return {};
        for (bool first = true;; first = false) {
            const auto amplifier = r.varint();
            const auto duration = r.varint();
            const auto ambient = r.boolean();
            const auto particles = r.boolean();
            const auto icon = r.boolean();
            const auto hidden = r.boolean();
            if (!amplifier || !duration || !ambient || !particles || !icon || !hidden) return {};
            if (strict && (*amplifier < 0 || *amplifier > 255 || *hidden)) return {};
            if (first) out.effects.push_back({*id, *amplifier, *duration, *ambient, *particles, *icon});
            if (!*hidden) break;
        }
    }
    if (strict) {
        const auto named = r.boolean();
        if (!named) return {};
        if (*named) {
            auto suffix = r.string();
            if (!suffix) return {};
            out.custom_name = std::move(*suffix);
        }
        if (r.remaining()) return {};
    }
    return out;
}
} // namespace

std::optional<ComponentCodec::PotionContents> ComponentCodec::potion_contents_of(
    const contracts::ComponentPatch& patch) const {
    if (patch.empty()) return PotionContents{};
    const auto type = type_id("potion_contents");
    if (patch.protocol() != protocol() || !type) return {};
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        const auto checked = canonical_value(*type, a.value, {});
        if (!checked || *checked != a.value) return {};
        Reader r(a.value);
        return read_potion(r, true);
    }
    return PotionContents{};
}

std::vector<ComponentCodec::ItemEffect> ComponentCodec::potion_effects_of(const contracts::ComponentPatch& patch) const {
    const auto type = type_id("potion_contents");
    if (patch.empty() || patch.protocol() != protocol() || !type) return {};
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        Reader r(a.value);
        if (auto contents = read_potion(r, false)) return std::move(contents->effects);
        return {};
    }
    return {};
}

std::vector<ComponentCodec::ItemEffect> ComponentCodec::stew_effects_of(const contracts::ComponentPatch& patch) const {
    const auto type = type_id("suspicious_stew_effects");
    if (patch.empty() || patch.protocol() != protocol() || !type) return {};
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        Reader r(a.value);
        const auto n = r.varint();
        if (!n || *n < 0 || *n > 1024) return {};
        std::vector<ItemEffect> out;
        for (std::int32_t k = 0; k < *n; ++k) {
            const auto id = r.varint();
            const auto duration = r.varint();
            if (!id || !duration) return {};
            out.push_back({*id, 0, *duration, false, true, true});
        }
        return out;
    }
    return {};
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_potion(const contracts::ComponentPatch& base, std::uint32_t potion,
                                                                                  const ComponentContext& ctx) const {
    const auto type = type_id("potion_contents");
    if (!type) return std::unexpected("no potion_contents component");
    Writer w;
    w.boolean(true).varint(static_cast<std::int32_t>(potion));
    // The rest of the contents as they were: the custom color, effects and
    // name; none of them without contents.
    bool had = false;
    for (const auto& a : base.added()) {
        if (a.type != *type) continue;
        Reader r(a.value);
        const auto has = r.boolean();
        if (!has || (*has && !r.varint())) return std::unexpected("potion_contents: unreadable");
        w.raw(std::span(a.value).subspan(a.value.size() - r.remaining()));
        had = true;
    }
    if (!had) w.boolean(false).varint(0).boolean(false);
    auto value = canonical_value(*type, w.bytes(), ctx);
    if (!value) return std::unexpected(value.error());
    std::vector<contracts::ComponentPatch::Added> added;
    for (const auto& a : base.added())
        if (a.type != *type) added.push_back(a);
    added.push_back({*type, std::move(*value)});
    std::ranges::sort(added, {}, &contracts::ComponentPatch::Added::type);
    std::vector<std::uint16_t> removed;
    for (const auto r : base.removed())
        if (r != *type) removed.push_back(r);
    return contracts::ComponentPatch::make(protocol(), std::move(added), std::move(removed), base.typed());
}


std::vector<ComponentCodec::MapPoint> ComponentCodec::map_points(const contracts::ComponentPatch& patch) const {
    using enum nbt::TagType;
    std::vector<MapPoint> out;
    const auto type = type_id("map_decorations");
    if (patch.empty() || patch.protocol() != protocol() || !type) return out;
    auto number = [](const nbt::Tag* field) -> std::optional<double> {
        if (!field) return {};
        switch (field->type()) {
        case int_: case byte_: case short_: case long_: return static_cast<double>(field->integer());
        case float_: case double_: if (std::isfinite(field->real())) return field->real(); break;
        default: break;
        }
        return {};
    };
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        Reader r(a.value);
        const auto root = nbt::read_network(r);
        if (!root || r.remaining() || root->type() != compound) return {};
        for (std::size_t i = 0; i < root->items().size(); ++i) {
            const auto& data = root->items()[i];
            const auto* name = data.find("type");
            const auto x = number(data.find("x")), z = number(data.find("z"));
            const auto rotation = number(data.find("rotation"));
            if (!name || name->type() != string || !x || !z || !rotation) continue;
            out.push_back({root->keys()[i], name->text(), *x, *z, static_cast<float>(std::fmod(*rotation, 360.))});
        }
    }
    return out;
}

std::optional<contracts::ComponentPatch> ComponentCodec::explorer_map(
    std::int32_t id, std::int32_t color, std::string_view label, contracts::BlockPos site,
    std::string_view decoration, const ComponentContext& ctx) const {
    if (id < 0 || !contracts::within_border(site) || decoration.empty()) return {};
    using nbt::Tag;
    std::vector<contracts::ComponentPatch::Added> added;
    const auto put = [&](std::string_view key, const Writer& w) {
        const auto type = type_id(key);
        if (!type) return false;
        auto value = canonical_value(*type, w.bytes(), ctx);
        if (!value) return false;
        added.push_back({*type, std::move(*value)});
        return true;
    };
    Writer title, markers;
    auto text = Tag::compound();
    text.set("translate", Tag::string(std::string(label)));
    nbt::write_network(title, text);
    auto point = Tag::compound();
    point.set("type", Tag::string(std::string(decoration)));
    point.set("x", Tag::double_(site.x));
    point.set("z", Tag::double_(site.z));
    point.set("rotation", Tag::float_(180.f));
    auto pins = Tag::compound();
    pins.set("+", std::move(point));
    nbt::write_network(markers, pins);
    if (!put("map_id", Writer{}.varint(id)) || (color >= 0 && !put("map_color", Writer{}.i32(color))) ||
        (!label.empty() && !put("item_name", title)) || !put("map_decorations", markers)) return {};
    std::ranges::sort(added, {}, &contracts::ComponentPatch::Added::type);
    return contracts::ComponentPatch::make(protocol(), std::move(added), {}, {});
}

std::optional<std::int32_t> ComponentCodec::varint_of(const contracts::ComponentPatch& patch, std::string_view component) const {
    const auto type = type_id(component);
    if (patch.empty() || patch.protocol() != protocol() || !type) return std::nullopt;
    for (const auto& a : patch.added())
        if (a.type == *type) {
            Reader r(a.value);
            if (const auto v = r.varint()) return *v;
        }
    return std::nullopt;
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_varint(const contracts::ComponentPatch& base,
                                                                                  std::string_view component,
                                                                                  std::optional<std::int32_t> value,
                                                                                  const ComponentContext& ctx) const {
    const auto type = type_id(component);
    if (!type) return std::unexpected(std::format("no {} component", component));
    std::vector<contracts::ComponentPatch::Added> added;
    for (const auto& a : base.added())
        if (a.type != *type) added.push_back(a);
    if (value) {
        Writer w;
        w.varint(*value);
        auto canonical = canonical_value(*type, w.bytes(), ctx);
        if (!canonical) return std::unexpected(canonical.error());
        added.push_back({*type, std::move(*canonical)});
        std::ranges::sort(added, {}, &contracts::ComponentPatch::Added::type);
    }
    std::vector<std::uint16_t> removed;
    for (const auto r : base.removed())
        if (r != *type) removed.push_back(r);
    return contracts::ComponentPatch::make(protocol(), std::move(added), std::move(removed), base.typed());
}

std::int32_t ComponentCodec::repair_cost_of(const contracts::ComponentPatch& patch) const {
    const auto type = type_id("repair_cost");
    if (patch.empty() || patch.protocol() != protocol() || !type) return 0;
    for (const auto& a : patch.added())
        if (a.type == *type) {
            Reader r(a.value);
            if (const auto v = r.varint()) return *v;
        }
    return 0;
}

namespace {
// A text component's plain text: its own text and its children's, in
// order, without their style (translations and other contents count as
// their key or nothing).
void plain_text(const nbt::Tag& tag, std::string& out, int depth) {
    if (depth > 32) return;
    if (tag.type() == nbt::TagType::string) {
        out += tag.text();
    } else if (tag.type() == nbt::TagType::list) {
        for (const auto& e : tag.items()) plain_text(e, out, depth + 1);
    } else if (tag.type() == nbt::TagType::compound) {
        if (const auto* text = tag.find("text"); text && text->type() == nbt::TagType::string) out += text->text();
        else if (const auto* key = tag.find("translate"); key && key->type() == nbt::TagType::string) out += key->text();
        if (const auto* extra = tag.find("extra")) plain_text(*extra, out, depth + 1);
    }
}
} // namespace

std::optional<std::string> ComponentCodec::custom_name_of(const contracts::ComponentPatch& patch) const {
    const auto type = type_id("custom_name");
    if (patch.empty() || patch.protocol() != protocol() || !type) return std::nullopt;
    for (const auto& a : patch.added()) {
        if (a.type != *type) continue;
        Reader r(a.value);
        const auto tag = nbt::read_network(r);
        if (!tag) return std::string{};
        std::string out;
        plain_text(*tag, out, 0);
        return out;
    }
    return std::nullopt;
}

std::expected<contracts::ComponentPatch, std::string> ComponentCodec::with_custom_name(const contracts::ComponentPatch& base,
                                                                                       const std::optional<std::string>& name,
                                                                                       const ComponentContext& ctx) const {
    const auto type = type_id("custom_name");
    if (!type) return std::unexpected("no custom_name component");
    std::vector<contracts::ComponentPatch::Added> added;
    for (const auto& a : base.added())
        if (a.type != *type) added.push_back(a);
    if (name) {
        Writer w;
        nbt::write_network(w, nbt::Tag::string(*name));
        auto value = canonical_value(*type, w.bytes(), ctx);
        if (!value) return std::unexpected(value.error());
        added.push_back({*type, std::move(*value)});
    }
    std::ranges::sort(added, {}, &contracts::ComponentPatch::Added::type);
    std::vector<std::uint16_t> removed;
    for (const auto r : base.removed())
        if (r != *type) removed.push_back(r);
    if (added.empty() && removed.empty()) return contracts::ComponentPatch{};
    return contracts::ComponentPatch::make(protocol(), std::move(added), std::move(removed), base.typed());
}

} // namespace circuit::protocol
