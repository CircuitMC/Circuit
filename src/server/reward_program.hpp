// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "reward_tables.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <cmath>
#include <functional>
#include <set>

namespace circuit::server::rewards {
using auth::Json;
using contracts::ItemStack;
using gameplay::GameData;
using gameplay::RewardRandom;
using gameplay::RewardContext;
using gameplay::RewardTable;

// Exceptions are private to the compiler and a single transactional roll.
// The caller can distinguish an unsupported definition from an empty roll.
struct Unavailable {};
// Only a definite input error can remove a file. An implementation limit
// or a missing execution context is not evidence of malformed data.
struct Invalid : Unavailable { std::string reason; };
struct Unsupported : Unavailable { std::string feature; };
[[noreturn]] inline void invalid(std::string reason) { throw Invalid{{}, std::move(reason)}; }
[[noreturn]] inline void unsupported(std::string feature) { throw Unsupported{{}, std::move(feature)}; }
inline void require(bool ok) { if (!ok) throw Unavailable{}; }
inline const Json& field(const Json& obj, std::string_view key) {
    const auto* v = obj.find(key);
    if (!v) invalid("missing " + std::string(key));
    return *v;
}
inline std::string key(std::string_view raw) {
    std::string result = raw.find(':') == std::string_view::npos ? "minecraft:" + std::string(raw) : std::string(raw);
    if (!protocol::valid_identifier(result)) invalid("invalid identifier");
    require(contracts::valid_storage_id(result));
    return result;
}
inline std::string key(const Json& v) {
    if (v.kind() != Json::Kind::string) invalid("expected an identifier");
    return key(std::string_view(v.as_string()));
}
inline std::string type(const Json& obj, std::string_view name = "type") {
    auto raw = key(field(obj, name));
    if (!raw.starts_with("minecraft:")) unsupported(std::string(name) + " " + raw);
    return raw.substr(10);
}
inline bool flag(const Json& obj, std::string_view name, bool fallback = false) {
    const auto* v = obj.find(name);
    if (!v) return fallback;
    if (v->kind() != Json::Kind::boolean) invalid(std::string(name) + " is not a boolean");
    return v->as_bool();
}
inline int integer(const Json& v, int lo, int hi) {
    const double f = v.as_number();
    if (v.kind() != Json::Kind::number || std::trunc(f) != f) invalid("expected an integer");
    require(f >= lo && f <= hi);
    return static_cast<int>(f);
}
// Fields of other forms, and those which Circuit cannot run everywhere. A name
// that no form has is passed over, as both official servers do.
[[nodiscard]] bool format_field(std::string_view name);
inline void fields(const Json& v, std::initializer_list<std::string_view> names) {
    if (v.kind() != Json::Kind::object) invalid("expected an object");
    for (const auto& [name, value] : v.members())
        if (std::ranges::find(names, name) == names.end() && format_field(name)) unsupported("field " + name);
}

struct Draw {
    const GameData& data;
    RewardRandom random;
    const RewardContext& context;
    int budget{65536};
    void spend(int amount = 1) { require((budget -= amount) >= 0); }
    int next_int(int bound) { spend(); return random.next_int(bound); }
    float next_float() { spend(); return random.next_float(); }
    int between(int lo, int hi) { return hi <= lo ? lo : lo + random.next_int(hi - lo + 1); }
};
struct Draft {
    ItemStack item;
    int count{1};
};
using Number = std::function<float(Draw&, bool)>;
using Condition = std::function<bool(Draw&)>;
using Modifier = std::function<void(Draw&, Draft&)>;
using LevelValue = std::function<float(int level)>;
using StackTest = std::function<bool(Draw&, const ItemStack&, int count)>;
using Conditions = std::vector<Condition>;
using Modifiers = std::vector<Modifier>;
inline bool pass(Draw& d, const Conditions& tests) {
    for (const auto& test : tests) {
        d.spend();
        if (!test(d)) return false;
    }
    return true;
}
inline void apply(Draw& d, Draft& s, const Modifiers& methods) {
    for (const auto& method : methods) {
        d.spend();
        method(d, s);
    }
}
struct Table;
struct Entry {
    enum class Kind { empty, item, table, group, alternatives, sequence, tag };
    Kind kind{Kind::empty};
    int weight{1}, quality{};
    Conditions tests;
    Modifiers methods;
    std::vector<Entry> children;
    std::vector<std::uint16_t> items;
    std::shared_ptr<const Table> nested;
};
struct Pool {
    Conditions tests;
    Number rolls, bonus;
    std::vector<Entry> entries;
    Modifiers methods;
};
struct Chain {
    const Modifiers &entry, &pool, &table;
    const Chain* outer;
    void finish(Draw& d, Draft& s) const {
        apply(d, s, entry);
        apply(d, s, pool);
        apply(d, s, table);
        if (outer) outer->finish(d, s);
    }
};
struct Table final : RewardTable {
    std::string stream;
    gameplay::SequenceIdHash hash{};
    std::vector<Pool> pools;
    Modifiers methods;
    [[nodiscard]] const std::string& sequence() const noexcept override { return stream; }
    [[nodiscard]] gameplay::SequenceIdHash sequence_hash() const noexcept override { return hash; }
    [[nodiscard]] std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom&, const RewardContext&) const override;
    void generate(Draw&, std::vector<Draft>&, int depth, const Chain*) const;
};

// Every entry whose conditions hold, without a weighted choice.
void expand_all(Draw&, const Entry&, std::vector<Draft>&);

// Closures outlive the compiler: they share a copy of its context.
struct Kit {
    const protocol::ComponentCodec& codec;
    protocol::ComponentContext context;
};
[[nodiscard]] bool modern(const Kit&);
// A set component or the item's default; no value for neither.
[[nodiscard]] std::optional<protocol::Bytes> component_of(const Kit&, const ItemStack&, std::string_view key);
// Sets a component, or removes it. A value equal to the default leaves the
// patch, as in both official servers.
void set_component(const Kit&, ItemStack&, std::string_view key, std::optional<protocol::Bytes>);
// Drops what repeats the defaults of the stack's (new) item.
void settle_components(const Kit&, ItemStack&);

struct Compiler {
    const data::DataPacks& packs;
    const protocol::ContentTables& tables;
    const protocol::ComponentCodec& codec;
    const protocol::ComponentContext& context;
    const GameData& data;
    std::map<std::string, std::shared_ptr<const Table>, std::less<>> cache{};
    Condition entity(const Json&, std::string_view target, int depth);
    // The tests that a roll answers from its own fields.
    Condition known_entity(const Json&, std::string_view target, int depth);
    Condition known_location(const Json&, int depth);
    int remaining{};
    using Bounds = std::pair<std::optional<Number>, std::optional<Number>>;
    Bounds bounds(const Json&, int depth);

    void consume(int depth) { require(depth < 48 && --remaining >= 0); }
    std::shared_ptr<const Table> named(const std::string& name, int depth);
    std::shared_ptr<const Table> table(const Json&, int depth);
    Entry entry(const Json&, int depth);
    Number number(const Json&, int depth);
    LevelValue level_value(const Json&, int depth);
    Condition condition(const Json&, int depth);
    std::vector<std::string> referring{}; // The predicates that led to this one.
    Conditions conditions(const Json&, int depth);
    Modifiers modifiers(const Json&, int depth);
    Modifier modifier(const Json&, int depth);
    Modifier enchantment(const Json&, std::string_view kind, int depth);
    Modifier component(const Json&, std::string_view kind, int depth);
    // Functions which edit the data of a stack (reward_items.cpp), and
    // those which copy it from the context (reward_copies.cpp).
    Modifier edit(const Json&, std::string_view kind, int depth);
    Modifier copy(const Json&, std::string_view kind, int depth);
    // A file of the packs, or nothing when it is missing or no JSON.
    [[nodiscard]] std::optional<Json> resource(std::string_view kind, const std::string& name) const;
    StackTest stack_test(const Json&, int depth);
    // A component as a table of components in JSON gives it.
    protocol::Bytes component_value(std::string_view name, const Json&);
    // A table of components ("!name" removes one) as changes of a stack.
    struct ComponentChange {
        std::string key;
        std::optional<protocol::Bytes> value;
        std::optional<std::int32_t> damage;
    };
    std::vector<ComponentChange> component_changes(const Json& components);
    // A test of one component: its value, or a predicate on parts of it.
    std::function<bool(const ItemStack&)> component_test(std::string_view name, const Json&, bool partial, int depth);
    std::shared_ptr<const Kit> kit();
    std::uint16_t item(std::string_view name) const;
    std::vector<std::string> ids(std::string_view registry, const Json& spec) const;

    std::shared_ptr<const Kit> shared{};
    std::string_view checking_file{}; // validate one external file before linking references
};

// False when the components do not go together; the stack stays as it was.
bool change_components(const Kit&, ItemStack&, const std::vector<Compiler::ComponentChange>&);
[[nodiscard]] std::expected<void, std::string> check_files(data::DataPacks&, const GameData&,
    const protocol::ContentTables&, const protocol::ComponentCodec&, const protocol::ComponentContext&,
    std::string_view release);

// The entity in a role, or nothing when the roll has none.
[[nodiscard]] const gameplay::RewardEntity* entity_in(const RewardContext&, gameplay::RewardSource);
[[nodiscard]] gameplay::RewardSource entity_role(std::string_view name);
[[nodiscard]] protocol::nbt::Tag read_tag(std::span<const std::byte>);
// Text of a pack that needs no entity to resolve.
[[nodiscard]] protocol::nbt::Tag plain_text(const Json&, const protocol::ContentTables&);
// Text that may name an entity, a score or data: they are read for an entity
// of the roll each time.
struct ItemText {
    protocol::nbt::Tag form{};
    std::optional<gameplay::RewardSource> reader{};
    [[nodiscard]] protocol::nbt::Tag shown(Draw&) const;
};
[[nodiscard]] ItemText item_text(const Json& text, const Json* entity, const protocol::ContentTables&);
[[nodiscard]] protocol::nbt::Tag literal(const Json&);
// A number or an array that a command wrote with its type.
[[nodiscard]] std::optional<protocol::nbt::Tag> typed_value(const Json&);
// Data as an item keeps it: 1.21.4 turns a list of one integer type into an
// array.
[[nodiscard]] protocol::nbt::Tag stored_data(const protocol::nbt::Tag&, bool modern);

} // namespace circuit::server::rewards
