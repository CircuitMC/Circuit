// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_program.hpp"
#include "item_argument.hpp"
#include "loot_compiler.hpp"
#include "nbt_path.hpp"
#include "storage_edit.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <limits>

// Loot functions which copy data from an entity, a block, the command
// storage or the tool, and those which test the stack or its context. A
// roll without the source leaves the stack as it is.
namespace circuit::server::rewards {
namespace {
using gameplay::RewardSource;
using protocol::Bytes;
using protocol::Reader;
using protocol::Writer;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

RewardSource source_named(std::string_view name) {
    if (name == "block_entity") return RewardSource::block;
    if (name == "attacking_entity") return RewardSource::attacker;
    if (name == "last_damage_player") return RewardSource::killer;
    return entity_role(name);
}
bool present(const RewardContext& context, RewardSource source) {
    if (source == RewardSource::block) return context.block && context.block->entity;
    return entity_in(context, source) != nullptr;
}

struct Copy {
    storage_edit::Operation operation{};
    nbt_path::Path source, target;
};
nbt_path::Path path(const Json& v) {
    require(v.kind() == Json::Kind::string);
    // The whole value.
    if (v.as_string() == "{}") return {};
    auto parsed = nbt_path::parse(v.as_string());
    require(parsed && !parsed->empty() && parsed->back().prefix == v.as_string().size());
    return std::move(*parsed);
}
// One edit of custom data. A target of the wrong type stays as it is.
Tag edited(Tag root, const Copy& copy, nbt_path::Values values, bool modern) {
    using storage_edit::Operation;
    storage_edit::Edit edit{copy.operation, -1};
    if (copy.operation == Operation::set) edit.values.push_back(std::move(values.back()));
    else if (copy.operation == Operation::insert) {
        if (const auto old = nbt_path::select(root, copy.target))
            if (std::ranges::any_of(*old, [](const Tag& v) { return v.type() != TagType::list; })) return root;
        edit.values = std::move(values);
    } else {
        std::erase_if(values, [](const Tag& v) { return v.type() != TagType::compound; });
        // The target is made even when nothing can be merged into it.
        if (values.empty()) values.push_back(Tag::compound());
        edit.values = std::move(values);
    }
    // An edit of an empty root that only makes empty values reports none.
    constexpr auto anchor = "circuit:anchor";
    root.set(anchor, Tag::boolean(true));
    const auto change = storage_edit::apply(root, copy.target, edit, modern);
    Tag result = root;
    if (change && change->write) {
        const auto& written = change->write->live ? *change->write->live : change->write->saved;
        result = read_tag(written.bytes());
    }
    auto out = Tag::compound();
    for (std::size_t i = 0; i < result.keys().size(); ++i)
        if (result.keys()[i] != anchor) out.set(result.keys()[i], result.items()[i]);
    return out;
}

std::set<std::string> component_names(const Kit& kit, const Json& list) {
    std::set<std::string> out;
    require(list.kind() == Json::Kind::array);
    for (const auto& v : list.items()) {
        const auto name = key(v);
        require(name.starts_with("minecraft:") && kit.codec.type_id(name.substr(10)));
        out.insert(name.substr(10));
    }
    return out;
}
} // namespace

Tag read_tag(std::span<const std::byte> bytes) {
    if (bytes.empty()) return Tag::compound();
    Reader in(bytes);
    auto value = protocol::nbt::read_network(in);
    require(value && !in.remaining());
    return std::move(*value);
}

RewardSource entity_role(std::string_view name) {
    if (name == "this") return RewardSource::subject;
    if (name == "attacker") return RewardSource::attacker;
    if (name == "direct_attacker") return RewardSource::direct;
    require(name == "attacking_player");
    return RewardSource::killer;
}

const gameplay::RewardEntity* entity_in(const RewardContext& c, RewardSource source) {
    const auto found = [](const gameplay::RewardEntity& e) { return e.type.empty() ? nullptr : &e; };
    switch (source) {
    case RewardSource::subject: return found(c.subject);
    case RewardSource::attacker: return found(c.attacker);
    case RewardSource::direct: return found(c.direct);
    case RewardSource::killer:
        if (!c.killed_by_player) return nullptr;
        // Another player can have hurt it last. The context has no room for
        // two attackers.
        require(c.attacker.type == "minecraft:player");
        return &c.attacker;
    default: throw Unavailable{};
    }
}

Modifier Compiler::copy(const Json& node, std::string_view kind, int depth) {
    const auto parts = kit();
    if (kind == "copy_name") {
        fields(node, {"function", "conditions", "source"});
        const auto& name = field(node, "source");
        require(name.kind() == Json::Kind::string);
        return [parts, source = source_named(name.as_string())](Draw& d, Draft& s) {
            if (!present(d.context, source)) return;
            // A player's own name is no custom name.
            if (source != RewardSource::block && entity_in(d.context, source)->type == "minecraft:player") return;
            require(static_cast<bool>(d.context.queries.name));
            const auto name = d.context.queries.name(source);
            require(name.has_value());
            const auto type = *parts->codec.type_id("custom_name");
            for (const auto& part : name->added())
                if (part.type == type) set_component(*parts, s.item, "custom_name", part.value);
        };
    }
    if (kind == "copy_custom_data") {
        fields(node, {"function", "conditions", "source", "ops"});
        const auto& from = field(node, "source");
        std::string storage;
        RewardSource source{};
        if (from.kind() == Json::Kind::string) source = source_named(from.as_string());
        else if (type(from) == "storage") {
            fields(from, {"type", "source"});
            storage = key(field(from, "source"));
        } else {
            fields(from, {"type", "target"});
            const auto* target = from.string("target");
            require(type(from) == "context" && target);
            source = source_named(*target);
        }
        const auto& list = field(node, "ops");
        require(list.kind() == Json::Kind::array && list.items().size() <= 256);
        std::vector<Copy> copies;
        for (const auto& op : list.items()) {
            fields(op, {"source", "target", "op"});
            const auto* name = op.string("op");
            require(name != nullptr);
            auto& copy = copies.emplace_back();
            if (*name == "replace") copy.operation = storage_edit::Operation::set;
            else if (*name == "append") copy.operation = storage_edit::Operation::insert;
            else if (*name == "merge") copy.operation = storage_edit::Operation::merge;
            else throw Unavailable{};
            copy.source = path(field(op, "source"));
            copy.target = path(field(op, "target"));
            require(!copy.target.empty());
        }
        return [parts, storage, source, copies = std::move(copies)](Draw& d, Draft& s) {
            Tag root;
            if (!storage.empty()) {
                require(static_cast<bool>(d.context.queries.storage));
                root = read_tag(d.context.queries.storage(storage).bytes());
            } else {
                if (!present(d.context, source)) return;
                require(static_cast<bool>(d.context.queries.data));
                const auto value = d.context.queries.data(source);
                require(value.has_value());
                root = read_tag(value->bytes());
                // A player projection is partial. Never copy it wholesale
                // or treat an unavailable field as a missing path.
                if (source == RewardSource::subject && d.context.subject.type == "minecraft:player")
                    for (const auto& copy : copies)
                        require(!copy.source.empty() && copy.source.front().kind == nbt_path::Step::field &&
                                root.find(copy.source.front().key));
            }
            const auto old = component_of(*parts, s.item, "custom_data");
            auto data = old ? read_tag(*old) : Tag::compound();
            for (const auto& copy : copies) {
                d.spend();
                auto values = nbt_path::select(root, copy.source);
                if (!values) {
                    require(values.error() != 0);
                    continue;
                }
                if (values->empty()) continue;
                data = edited(std::move(data), copy, std::move(*values), modern(*parts));
                data = stored_data(data, modern(*parts));
            }
            if (data.keys().empty()) return set_component(*parts, s.item, "custom_data", {});
            auto bytes = parts->codec.from_save(*parts->codec.type_id("custom_data"), data, parts->context);
            require(bytes.has_value());
            set_component(*parts, s.item, "custom_data", std::move(*bytes));
        };
    }
    if (kind == "copy_components") {
        fields(node, {"function", "conditions", "source", "include", "exclude"});
        const auto* name = node.string("source");
        require(name && *name == "block_entity");
        std::optional<std::set<std::string>> only;
        std::set<std::string> without;
        if (const auto* v = node.find("include")) only = component_names(*parts, *v);
        if (const auto* v = node.find("exclude")) without = component_names(*parts, *v);
        return [parts, only, without](Draw& d, Draft& s) {
            if (!present(d.context, RewardSource::block)) return;
            require(static_cast<bool>(d.context.queries.components));
            const auto from = d.context.queries.components(RewardSource::block);
            require(from.has_value());
            const auto selected = [&](const auto& part) {
                const std::string name(parts->codec.type_name(part.type));
                return (!only || only->contains(name)) && !without.contains(name);
            };
            // A filled shulker can be larger than a network item. Share
            // the canonical patch when the table keeps it in full.
            if (s.item.components.empty() && from->removed().empty() && std::ranges::all_of(from->added(), selected)) {
                s.item.components = *from;
                return;
            }
            for (const auto& part : from->added())
                if (selected(part)) set_component(*parts, s.item, parts->codec.type_name(part.type), part.value);
        };
    }
    if (kind == "copy_state") {
        fields(node, {"function", "conditions", "block", "properties"});
        std::set<std::string> names;
        const auto& list = field(node, "properties");
        require(list.kind() == Json::Kind::array);
        for (const auto& v : list.items()) {
            require(v.kind() == Json::Kind::string);
            names.insert(v.as_string());
        }
        return [parts, block = key(field(node, "block")), names](Draw& d, Draft& s) {
            if (!d.context.block) return;
            // What another block's state would give was not observed.
            require(d.context.block->id == block);
            std::map<std::string, std::string> state;
            if (const auto old = component_of(*parts, s.item, "block_state")) {
                Reader in(*old);
                for (auto n = in.varint().value(); n > 0; --n) {
                    auto name = in.string().value();
                    state[std::move(name)] = in.string().value();
                }
            }
            for (const auto& [name, value] : d.context.block->state) if (names.contains(name)) state[name] = value;
            if (state.empty()) return;
            Writer w;
            w.varint(static_cast<std::int32_t>(state.size()));
            for (const auto& [name, value] : state) w.string(name).string(value);
            auto bytes = parts->codec.canonical_value(*parts->codec.type_id("block_state"), w.bytes(), parts->context);
            require(bytes.has_value());
            set_component(*parts, s.item, "block_state", std::move(*bytes));
        };
    }
    if (kind == "fill_player_head") {
        fields(node, {"function", "conditions", "entity"});
        const auto* name = node.string("entity");
        require(name != nullptr);
        return [parts, source = entity_role(*name)](Draw& d, Draft& s) {
            if (s.item.item != gameplay::items::player_head) return;
            const auto* owner = entity_in(d.context, source);
            if (!owner || owner->type != "minecraft:player") return;
            require(!owner->holder.empty());
            Writer w;
            w.boolean(true).string(owner->holder).boolean(true).uuid({owner->player.hi, owner->player.lo}).varint(0);
            set_component(*parts, s.item, "profile", w.take());
        };
    }
    if (kind == "filtered") {
        fields(node, {"function", "conditions", "item_filter", "modifier"});
        return [test = stack_test(field(node, "item_filter"), depth + 1),
                body = modifier(field(node, "modifier"), depth + 1)](Draw& d, Draft& s) {
            if (test(d, s.item, s.count)) body(d, s);
        };
    }
    if (kind == "explosion_decay") {
        fields(node, {"function", "conditions"});
        return [](Draw& d, Draft& s) {
            const auto radius = d.context.explosion_radius;
            if (radius <= 1.f) return;
            d.spend(std::max(0, s.count));
            int kept = 0;
            for (int i = 0; i < s.count; ++i) kept += d.random.next_float() <= 1.f / radius;
            s.count = kept;
        };
    }
    if (kind == "apply_bonus") {
        fields(node, {"function", "conditions", "enchantment", "formula", "parameters"});
        const auto name = key(field(node, "enchantment"));
        auto bonus = block_bonus(key(field(node, "formula")), node.find("parameters"));
        require(bonus.has_value());
        bonus->enchantment = context.id_of ? context.id_of("enchantment", name).value_or(UINT32_MAX) : UINT32_MAX;
        return [fn = std::move(*bonus)](Draw& d, Draft& s) {
            // A command without a tool leaves the stack alone. An empty
            // hand on a block still takes the level-zero draws.
            if (!d.context.tool) return;
            require(d.context.block_drop);
            const auto& tool = *d.context.tool;
            const long level = tool.empty() || !d.data.enchantment_level ? 0 :
                std::clamp(d.data.enchantment_level(tool, fn.enchantment), 0L, 255L);
            s.count = static_cast<int>(std::clamp(fn.bonus(s.count, level, d), -fn.max_count, fn.max_count));
        };
    }
    unsupported("function minecraft:" + std::string(kind));
}

StackTest Compiler::stack_test(const Json& node, int depth) {
    consume(depth);
    fields(node, {"items", "count", "components", "predicates"});
    std::optional<std::set<std::uint16_t>> allowed;
    if (const auto* v = node.find("items")) {
        allowed.emplace();
        for (const auto& name : ids("item", *v)) allowed->insert(item(name));
    }
    Bounds count;
    if (const auto* v = node.find("count")) count = bounds(*v, depth + 1);
    std::vector<std::function<bool(const ItemStack&)>> parts;
    for (const auto* form : {"components", "predicates"})
        if (const auto* v = node.find(form)) {
            require(v->kind() == Json::Kind::object);
            for (const auto& [name, value] : v->members())
                parts.push_back(component_test(name, value, form == std::string_view("predicates"), depth + 1));
        }
    return [parts = std::move(parts), allowed = std::move(allowed), count](Draw& d, const ItemStack& stack, int n) {
        if (n <= 0 || (allowed && !allowed->contains(stack.item))) return false;
        if (count.first && n < static_cast<int>((*count.first)(d, true))) return false;
        if (count.second && n > static_cast<int>((*count.second)(d, true))) return false;
        return std::ranges::all_of(parts, [&](const auto& test) { return test(stack); });
    };
}

} // namespace circuit::server::rewards
