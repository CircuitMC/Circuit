// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/one_of.hpp>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace circuit::test;
using namespace circuit::contracts;

// Counts its live objects and fails to copy on request.
struct Counted {
    static inline int live = 0;
    static inline bool fail = false;
    int value{};
    Counted(int v = 0) : value(v) { ++live; }
    Counted(const Counted& other) : value(other.value) {
        if (fail) throw std::runtime_error("copy");
        ++live;
    }
    Counted(Counted&& other) noexcept : value(std::exchange(other.value, -1)) { ++live; }
    Counted& operator=(const Counted& other) {
        if (fail) throw std::runtime_error("assign");
        value = other.value;
        return *this;
    }
    Counted& operator=(Counted&& other) noexcept {
        value = std::exchange(other.value, -1);
        return *this;
    }
    ~Counted() { --live; }
    bool operator==(const Counted&) const = default;
};
struct alignas(64) Wide {
    double x{};
    bool operator==(const Wide&) const = default;
};
struct Nested;
using Children = std::vector<Nested>;
struct Leaf {
    int n{};
    bool operator==(const Leaf&) const = default;
};
struct NestedKinds : Alternatives<Leaf, Children> {};
struct Nested {
    OneOf<NestedKinds> value;
    bool operator==(const Nested&) const = default;
};

struct Plain : Alternatives<int, std::string, Counted, Wide> {};
struct Twice : Alternatives<int, std::string, int> {};
using Value = OneOf<Plain>;

static_assert(sizeof(OneOf<Twice>) == sizeof(std::variant<int, std::string, int>) && Value::size() == 4);
static_assert(alignof(Value) == 64);
static_assert(std::is_same_v<Value::Alternative<1>, std::string> && std::is_same_v<OneOf<Twice>::Alternative<2>, int>);
static_assert(std::is_nothrow_move_constructible_v<Value> && std::is_copy_constructible_v<Value>);
// Only a listed type, listed once, becomes an alternative.
static_assert(std::is_constructible_v<Value, int> && std::is_constructible_v<Value, const std::string&>);
static_assert(!std::is_constructible_v<Value, short> && !std::is_constructible_v<Value, const char*>);
static_assert(!std::is_constructible_v<OneOf<Twice>, int> && !std::is_assignable_v<OneOf<Twice>&, int>);
static_assert(!std::is_constructible_v<Value, OneOf<Twice>>);
// The functions of namespace std do not accept it, so a missed caller is an error.
template<class V>
concept StandardAccess = requires(V& v) { std::get_if<int>(&v); } || requires(V& v) { std::get<int>(v); } ||
                         requires(V& v) { std::get<0>(v); } || requires(V& v) { std::holds_alternative<int>(v); };
static_assert(!StandardAccess<Value> && !StandardAccess<const Value> && StandardAccess<std::variant<int, std::string>>);

CIRCUIT_TEST("a OneOf numbers its alternatives in the order of the list") {
    require(Value{}.index() == 0 && get<int>(Value{}) == 0, "the first alternative by default");
    require(Value{7}.index() == 0 && Value{std::string("a")}.index() == 1 && Value{Counted{3}}.index() == 2 &&
            Value{Wide{}}.index() == 3, "the index of each alternative");
    OneOf<Twice> twice;
    twice.emplace<2>(5);
    require(twice.index() == 2 && get<2>(twice) == 5 && !get_if<0>(&twice) && *get_if<2>(&twice) == 5, "a repeated type by position");
    OneOf<Twice> first;
    first.emplace<0>(5);
    require(first != twice, "equal values in different positions differ");
}

CIRCUIT_TEST("a OneOf gives access only to the alternative it holds") {
    Value v{std::string("text")};
    const Value& c = v;
    require(holds_alternative<std::string>(v) && !holds_alternative<int>(v), "the held type");
    require(get_if<std::string>(&v) && *get_if<std::string>(&c) == "text" && !get_if<int>(&v), "pointers");
    require(!get_if<int>(static_cast<Value*>(nullptr)), "no value behind a null pointer");
    get<std::string>(v) += "s";
    require(get<std::string>(c) == "texts", "a change in place");
    int thrown = 0;
    try { (void)get<int>(v); } catch (const std::bad_variant_access&) { ++thrown; }
    try { (void)get<2>(c); } catch (const std::bad_variant_access&) { ++thrown; }
    require(thrown == 2, "the same exception as std::get");
    const std::string moved = get<std::string>(std::move(v));
    require(moved == "texts" && get<std::string>(v).empty(), "moved out");
    alignas(Wide) Value wide{Wide{2.5}};
    require(reinterpret_cast<std::uintptr_t>(&get<Wide>(wide)) % 64 == 0 && get<Wide>(wide).x == 2.5, "alignment");
}

CIRCUIT_TEST("visiting a OneOf passes the held alternative with its constness") {
    Value v{Counted{4}};
    const auto name = [](const auto& held) -> std::string {
        using T = std::remove_cvref_t<decltype(held)>;
        return std::is_same_v<T, int> ? "int" : std::is_same_v<T, std::string> ? "string" : std::is_same_v<T, Counted> ? "counted" : "wide";
    };
    require(visit(name, v) == "counted" && visit(name, Value{1}) == "int" && visit(name, Value{Wide{}}) == "wide", "dispatch");
    visit([]<class T>(T& held) {
        static_assert(!std::is_const_v<T>);
        if constexpr (std::is_same_v<T, Counted>) held.value = 9;
    }, v);
    const Value& c = v;
    require(visit([]<class T>(T& held) {
        static_assert(std::is_const_v<T>);
        if constexpr (std::is_same_v<T, const Counted>) return held.value;
        else return 0;
    }, c) == 9, "a result and a constant argument");
    int calls = 0;
    const auto count = [&](const auto&) -> int& { return ++calls; };
    visit(count, v) = 5;
    require(calls == 5, "a reference result");
}

CIRCUIT_TEST("a OneOf copies, moves and compares its value and destroys each once") {
    require(Counted::live == 0, "no objects before");
    {
        Value a{Counted{1}}, b{a}, c{std::move(a)};
        require(b == c && get<Counted>(a).value == -1 && a.index() == 2, "copy and move");
        a = std::string("other"); // another alternative
        require(Counted::live == 2 && a != b, "the replaced value is gone");
        b = a;
        require(Counted::live == 1 && a == b, "copy assignment across alternatives");
        a = std::move(c);
        require(get<Counted>(a).value == 1 && Counted::live == 2, "move assignment across alternatives");
        c = a; // the same alternative
        require(c == a && Counted::live == 2, "copy assignment within one alternative");
        auto& self = c;
        c = self;
        c = std::move(self);
        require(c == a, "assignment to itself");
        std::vector<Value> many;
        for (int i = 0; i < 40; ++i) many.emplace_back(Counted{i});
        many.erase(many.begin(), many.begin() + 10);
        require(many.size() == 30 && get<Counted>(many.front()).value == 10 && Counted::live == 32, "growth and removal in a vector");
        std::swap(many.front(), many.back());
        require(get<Counted>(many.front()).value == 39 && get<Counted>(many.back()).value == 10, "swap");
    }
    require(Counted::live == 0, "every object destroyed once");
}

CIRCUIT_TEST("a failed assignment to another alternative leaves the old value") {
    {
        const Value source{Counted{6}};
        Value target{std::string("kept")};
        const auto fails = [&](auto&& action) {
            Counted::fail = true;
            bool thrown = false;
            try { action(); } catch (const std::runtime_error&) { thrown = true; }
            Counted::fail = false;
            return thrown;
        };
        require(fails([&] { target = source; }) && get<std::string>(target) == "kept", "copy assignment");
        require(fails([&] { target = get<Counted>(source); }) && get<std::string>(target) == "kept", "a listed type");
        require(fails([&] { target.emplace<Counted>(get<Counted>(source)); }) && get<std::string>(target) == "kept", "emplace");
        require(fails([&] { Value copy{source}; }) && Counted::live == 1, "a failed copy leaves nothing behind");
        Value same{Counted{8}};
        require(fails([&] { same = source; }) && same.index() == 2 && get<Counted>(same).value == 8, "within one alternative");
        target = source;
        require(target == source, "later assignments work");
    }
    require(Counted::live == 0, "no object leaked");
}

CIRCUIT_TEST("a OneOf can take a value that is part of its old one") {
    Nested tree{Children{Nested{Children{Nested{Leaf{5}}}}, Nested{Leaf{6}}}};
    auto child = get<Children>(tree.value)[0];
    tree.value = get<Children>(tree.value)[0].value;
    require(tree == child, "copied from a child of the same alternative");
    tree.value = std::move(get<Children>(tree.value)[0].value);
    require(get<Leaf>(tree.value).n == 5, "moved from a child of another alternative");
    Nested again{Children{Nested{Leaf{7}}}};
    again.value = get<Leaf>(get<Children>(again.value)[0].value);
    require(get<Leaf>(again.value).n == 7, "a listed type from a child");
    Nested emplaced{Children{Nested{Leaf{8}}}};
    emplaced.value.emplace<Leaf>(get<Leaf>(get<Children>(emplaced.value)[0].value));
    require(get<Leaf>(emplaced.value).n == 8, "emplaced from a child");
}
} // namespace
