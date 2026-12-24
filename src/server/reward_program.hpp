// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "reward_tables.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <circuit/gameplay/items.hpp>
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
inline void require(bool ok) { if (!ok) throw Unavailable{}; }
inline const Json& field(const Json& obj, std::string_view key) {
    const auto* v = obj.find(key);
    require(v != nullptr);
    return *v;
}
inline std::string key(std::string_view raw) {
    std::string result = raw.find(':') == std::string_view::npos ? "minecraft:" + std::string(raw) : std::string(raw);
    require(contracts::valid_storage_id(result));
    return result;
}
inline std::string key(const Json& v) {
    require(v.kind() == Json::Kind::string);
    return key(std::string_view(v.as_string()));
}
inline std::string type(const Json& obj, std::string_view name = "type") {
    auto raw = key(field(obj, name));
    require(raw.starts_with("minecraft:"));
    return raw.substr(10);
}
inline bool flag(const Json& obj, std::string_view name, bool fallback = false) {
    const auto* v = obj.find(name);
    if (!v) return fallback;
    require(v->kind() == Json::Kind::boolean);
    return v->as_bool();
}
inline int integer(const Json& v, int lo, int hi) {
    const double f = v.as_number();
    require(v.kind() == Json::Kind::number && f >= lo && f <= hi && std::trunc(f) == f);
    return static_cast<int>(f);
}
inline void fields(const Json& v, std::initializer_list<std::string_view> names) {
    require(v.kind() == Json::Kind::object);
    for (const auto& [name, value] : v.members())
        require(std::ranges::find(names, name) != names.end());
}

struct Draw {
    const GameData& data;
    RewardRandom random;
    const RewardContext& context;
    int budget{65536};
    void spend(int amount = 1) { require((budget -= amount) >= 0); }
    int between(int lo, int hi) { return hi <= lo ? lo : lo + random.next_int(hi - lo + 1); }
};
struct Draft {
    ItemStack item;
    int count{1};
};
using Number = std::function<float(Draw&, bool)>;
using Condition = std::function<bool(Draw&)>;
using Modifier = std::function<void(Draw&, Draft&)>;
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

struct Compiler {
    const data::DataPacks& packs;
    const protocol::ContentTables& tables;
    const protocol::ComponentCodec& codec;
    const protocol::ComponentContext& context;
    const GameData& data;
    std::map<std::string, std::shared_ptr<const Table>, std::less<>> cache{};
    Condition entity(const Json&, std::string_view target, int depth);
    int remaining{};
    using Bounds = std::pair<std::optional<Number>, std::optional<Number>>;
    Bounds bounds(const Json&, int depth);

    void consume(int depth) { require(depth < 48 && --remaining >= 0); }
    std::shared_ptr<const Table> named(const std::string& name, int depth);
    std::shared_ptr<const Table> table(const Json&, int depth);
    Entry entry(const Json&, int depth);
    Number number(const Json&, int depth);
    Condition condition(const Json&, int depth);
    Conditions conditions(const Json&, int depth);
    Modifiers modifiers(const Json&, int depth);
    Modifier modifier(const Json&, int depth);
    Modifier enchantment(const Json&, std::string_view kind, int depth);
    Modifier component(const Json&, std::string_view kind, int depth);
    std::uint16_t item(std::string_view name) const;
    std::vector<std::string> ids(std::string_view registry, const Json& spec) const;
};

} // namespace circuit::server::rewards
