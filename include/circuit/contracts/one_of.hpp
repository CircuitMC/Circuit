// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <variant>

namespace circuit::contracts {
// A tagged union for long lists of alternatives. std::variant keeps them in a
// recursive union, and the symbol of every level repeats the rest of the list,
// so the size of an object file and the time to compile it grow with the
// square of the list. OneOf uses flat storage and is named by a tag type:
//
//     struct ShapeKinds : Alternatives<Circle, Square> {};
//     using Shape = OneOf<ShapeKinds>;
//     extern template class OneOf<ShapeKinds>; // defined in one source file
//
// It has the interface of std::variant as far as Circuit uses it, with the
// functions visit, get, get_if and holds_alternative in this namespace. Every
// alternative can be copied and compared, and moves without throwing. So a
// OneOf always holds a value: when an assignment fails to make a value of
// another alternative, the old value stays.
template<class... Ts>
struct Alternatives {
    using List = Alternatives;
};

namespace one_of {
inline constexpr std::size_t none = std::numeric_limits<std::size_t>::max();

template<class T, class... Ts>
consteval std::size_t find(Alternatives<Ts...>) {
    constexpr bool same[]{__is_same(T, Ts)...};
    std::size_t found = none;
    for (std::size_t i = 0; i < sizeof...(Ts); ++i) {
        if (!same[i]) continue;
        if (found != none) return none;
        found = i;
    }
    return found;
}
// The position of T, or none when T is absent or occurs more than once.
template<class T, class Tag>
inline constexpr std::size_t position = find<T>(typename Tag::List{});

template<std::size_t I, class T>
struct Slot {};
template<class Is, class... Ts>
struct Slots;
template<std::size_t... Is, class... Ts>
struct Slots<std::index_sequence<Is...>, Ts...> : Slot<Is, Ts>... {};
template<class... Ts>
auto slots(Alternatives<Ts...>) -> Slots<std::index_sequence_for<Ts...>, Ts...>;
template<std::size_t I, class T>
auto pick(const Slot<I, T>&) -> std::type_identity<T>;

// What a OneOf does with the alternative that it holds.
struct Operations {
    void (*copy)(void* to, const void* from);
    void (*move)(void* to, void* from) noexcept;
    void (*copy_assign)(void* to, const void* from);
    void (*move_assign)(void* to, void* from);
    void (*destroy)(void*) noexcept;
    bool (*equal)(const void*, const void*);
};
template<class T>
struct Operate {
    static_assert(std::is_copy_constructible_v<T> && std::is_copy_assignable_v<T>);
    static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_destructible_v<T>);
    static void copy(void* to, const void* from) { ::new (to) T(*static_cast<const T*>(from)); }
    static void move(void* to, void* from) noexcept { ::new (to) T(std::move(*static_cast<T*>(from))); }
    static void copy_assign(void* to, const void* from) { *static_cast<T*>(to) = *static_cast<const T*>(from); }
    static void move_assign(void* to, void* from) { *static_cast<T*>(to) = std::move(*static_cast<T*>(from)); }
    static void destroy(void* at) noexcept { static_cast<T*>(at)->~T(); }
    static bool equal(const void* a, const void* b) { return *static_cast<const T*>(a) == *static_cast<const T*>(b); }
    static constexpr Operations table{copy, move, copy_assign, move_assign, destroy, equal};
};
template<class... Ts>
constexpr const Operations& operations(Alternatives<Ts...>, std::size_t index) noexcept {
    static constexpr const Operations* all[]{&Operate<Ts>::table...};
    return *all[index];
}

template<class... Ts>
consteval std::size_t largest(Alternatives<Ts...>) {
    std::size_t out = 0;
    for (const auto size : {sizeof(Ts)...}) out = size > out ? size : out;
    return out;
}
template<class... Ts>
consteval std::size_t strictest(Alternatives<Ts...>) {
    std::size_t out = 1;
    for (const auto align : {alignof(Ts)...}) out = align > out ? align : out;
    return out;
}
template<class... Ts>
consteval std::size_t count(Alternatives<Ts...>) { return sizeof...(Ts); }
} // namespace one_of

template<class Tag>
class OneOf {
public:
    template<std::size_t I>
    using Alternative = typename decltype(one_of::pick<I>(
        std::declval<decltype(one_of::slots(typename Tag::List{}))>()))::type;

    OneOf();
    OneOf(const OneOf&);
    OneOf(OneOf&&) noexcept;
    OneOf& operator=(const OneOf&);
    OneOf& operator=(OneOf&&);
    ~OneOf();

    // Only from a listed type itself: nothing is converted to an alternative.
    template<class T>
        requires(one_of::position<std::remove_cvref_t<T>, Tag> != one_of::none)
    OneOf(T&& value) : index_(one_of::position<std::remove_cvref_t<T>, Tag>) {
        ::new (static_cast<void*>(store_)) std::remove_cvref_t<T>(std::forward<T>(value));
    }
    template<class T, class... Args>
        requires(one_of::position<T, Tag> != one_of::none)
    explicit OneOf(std::in_place_type_t<T>, Args&&... args)
        : OneOf(std::in_place_index<one_of::position<T, Tag>>, std::forward<Args>(args)...) {}
    template<std::size_t I, class... Args>
    explicit OneOf(std::in_place_index_t<I>, Args&&... args) : index_(I) {
        ::new (static_cast<void*>(store_)) Alternative<I>(std::forward<Args>(args)...);
    }
    template<class T>
        requires(one_of::position<std::remove_cvref_t<T>, Tag> != one_of::none)
    OneOf& operator=(T&& value) {
        using Value = std::remove_cvref_t<T>;
        if (index_ == one_of::position<Value, Tag>) *static_cast<Value*>(address()) = std::forward<T>(value);
        else replace(OneOf(std::forward<T>(value)));
        return *this;
    }

    // The new value is made first, so arguments may refer to the old one.
    template<std::size_t I, class... Args>
    Alternative<I>& emplace(Args&&... args) {
        replace(OneOf(std::in_place_index<I>, std::forward<Args>(args)...));
        return *static_cast<Alternative<I>*>(address());
    }
    template<class T, class... Args>
        requires(one_of::position<T, Tag> != one_of::none)
    T& emplace(Args&&... args) { return emplace<one_of::position<T, Tag>>(std::forward<Args>(args)...); }

    [[nodiscard]] std::size_t index() const noexcept { return index_; }
    [[nodiscard]] static consteval std::size_t size() { return one_of::count(typename Tag::List{}); }
    [[nodiscard]] bool operator==(const OneOf&) const;

    // The held value, whatever its type. For the functions below. Without
    // std::launder, which would hide from the compiler that it is not null.
    [[nodiscard]] void* address() noexcept { return store_; }
    [[nodiscard]] const void* address() const noexcept { return store_; }

private:
    void clear() noexcept;
    void replace(OneOf&& made) noexcept;

    static_assert(one_of::count(typename Tag::List{}) <= 256);
    alignas(one_of::strictest(typename Tag::List{})) std::byte store_[one_of::largest(typename Tag::List{})];
    std::uint8_t index_;
};

// Not declared inline: a file that sees `extern template` only calls them.
template<class Tag>
OneOf<Tag>::OneOf() : index_(0) { ::new (static_cast<void*>(store_)) Alternative<0>(); }
template<class Tag>
OneOf<Tag>::OneOf(const OneOf& other) : index_(other.index_) {
    one_of::operations(typename Tag::List{}, index_).copy(store_, other.address());
}
template<class Tag>
OneOf<Tag>::OneOf(OneOf&& other) noexcept : index_(other.index_) {
    one_of::operations(typename Tag::List{}, index_).move(store_, other.address());
}
template<class Tag>
OneOf<Tag>& OneOf<Tag>::operator=(const OneOf& other) {
    if (this == &other) return *this;
    if (index_ == other.index_) one_of::operations(typename Tag::List{}, index_).copy_assign(address(), other.address());
    else replace(OneOf(other));
    return *this;
}
template<class Tag>
OneOf<Tag>& OneOf<Tag>::operator=(OneOf&& other) {
    if (this == &other) return *this;
    if (index_ == other.index_) one_of::operations(typename Tag::List{}, index_).move_assign(address(), other.address());
    else replace(OneOf(std::move(other))); // `other` may be part of the old value
    return *this;
}
template<class Tag>
OneOf<Tag>::~OneOf() { clear(); }
template<class Tag>
void OneOf<Tag>::clear() noexcept { one_of::operations(typename Tag::List{}, index_).destroy(address()); }
template<class Tag>
void OneOf<Tag>::replace(OneOf&& made) noexcept {
    clear();
    one_of::operations(typename Tag::List{}, made.index_).move(store_, made.address());
    index_ = made.index_;
}
template<class Tag>
bool OneOf<Tag>::operator==(const OneOf& other) const {
    return index_ == other.index_ &&
           one_of::operations(typename Tag::List{}, index_).equal(address(), other.address());
}

template<class T, class Tag>
[[nodiscard]] bool holds_alternative(const OneOf<Tag>& value) noexcept {
    static_assert(one_of::position<T, Tag> != one_of::none, "the type occurs exactly once in the list");
    return value.index() == one_of::position<T, Tag>;
}
template<std::size_t I, class Tag>
[[nodiscard]] auto* get_if(OneOf<Tag>* value) noexcept {
    using T = typename OneOf<Tag>::template Alternative<I>;
    return value && value->index() == I ? static_cast<T*>(value->address()) : nullptr;
}
template<std::size_t I, class Tag>
[[nodiscard]] const auto* get_if(const OneOf<Tag>* value) noexcept {
    using T = typename OneOf<Tag>::template Alternative<I>;
    return value && value->index() == I ? static_cast<const T*>(value->address()) : nullptr;
}
template<class T, class Tag>
[[nodiscard]] T* get_if(OneOf<Tag>* value) noexcept {
    static_assert(one_of::position<T, Tag> != one_of::none, "the type occurs exactly once in the list");
    return value && value->index() == one_of::position<T, Tag> ? static_cast<T*>(value->address()) : nullptr;
}
template<class T, class Tag>
[[nodiscard]] const T* get_if(const OneOf<Tag>* value) noexcept {
    static_assert(one_of::position<T, Tag> != one_of::none, "the type occurs exactly once in the list");
    return value && value->index() == one_of::position<T, Tag> ? static_cast<const T*>(value->address()) : nullptr;
}
// Throws std::bad_variant_access, as std::get does.
template<class T, class Tag>
[[nodiscard]] T& get(OneOf<Tag>& value) {
    if (auto* held = contracts::get_if<T>(&value)) return *held;
    throw std::bad_variant_access();
}
template<class T, class Tag>
[[nodiscard]] const T& get(const OneOf<Tag>& value) {
    if (const auto* held = contracts::get_if<T>(&value)) return *held;
    throw std::bad_variant_access();
}
template<class T, class Tag>
[[nodiscard]] T&& get(OneOf<Tag>&& value) { return std::move(contracts::get<T>(value)); }
template<std::size_t I, class Tag>
[[nodiscard]] auto& get(OneOf<Tag>& value) {
    if (auto* held = contracts::get_if<I>(&value)) return *held;
    throw std::bad_variant_access();
}
template<std::size_t I, class Tag>
[[nodiscard]] const auto& get(const OneOf<Tag>& value) {
    if (const auto* held = contracts::get_if<I>(&value)) return *held;
    throw std::bad_variant_access();
}

namespace one_of {
template<class Result, class Visitor, class T, class Address>
Result call(Visitor& visitor, Address at) {
    static_assert(std::is_same_v<Result, std::invoke_result_t<Visitor&, T&>>, "one result type for all alternatives");
    return std::invoke(visitor, *static_cast<T*>(at));
}
template<class Address, class Visitor, class Held, class First, class... Rest>
decltype(auto) visit(Visitor& visitor, Held& value, Alternatives<First, Rest...>) {
    using Result = std::invoke_result_t<Visitor&, First&>;
    static constexpr Result (*calls[])(Visitor&, Address){call<Result, Visitor, First, Address>,
                                                          call<Result, Visitor, Rest, Address>...};
    return calls[value.index()](visitor, value.address());
}
template<class... Ts>
auto constant(Alternatives<Ts...>) -> Alternatives<const Ts...>;
} // namespace one_of
template<class Visitor, class Tag>
decltype(auto) visit(Visitor&& visitor, OneOf<Tag>& value) {
    return one_of::visit<void*>(visitor, value, typename Tag::List{});
}
template<class Visitor, class Tag>
decltype(auto) visit(Visitor&& visitor, const OneOf<Tag>& value) {
    return one_of::visit<const void*>(visitor, value, decltype(one_of::constant(typename Tag::List{})){});
}
} // namespace circuit::contracts
