// SPDX-License-Identifier: AGPL-3.0-only
#include "snbt_legacy.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <limits>
#include <optional>

namespace circuit::server::snbt {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace {
constexpr std::array<std::string_view, 13> type_names{
    "TAG_End", "TAG_Byte", "TAG_Short", "TAG_Int", "TAG_Long", "TAG_Float", "TAG_Double", "TAG_Byte_Array",
    "TAG_String", "TAG_List", "TAG_Compound", "TAG_Int_Array", "TAG_Long_Array"};
std::string type_name(TagType type) { return std::string(type_names[static_cast<std::size_t>(type)]); }

bool digit(char c) { return c >= '0' && c <= '9'; }

// What the characters of a number are, before their type is known.
struct Shape {
    std::size_t whole{}, fraction{}, exponent{};
    bool dot{}, leading_zero{};
};
std::optional<Shape> shape(std::string_view text) {
    Shape s;
    std::size_t i = text.starts_with('+') || text.starts_with('-');
    const auto digits = [&] { const auto from = i; while (i < text.size() && digit(text[i])) ++i; return i - from; };
    const auto first = i;
    s.whole = digits();
    s.leading_zero = s.whole > 1 && text[first] == '0';
    if (i < text.size() && text[i] == '.') { s.dot = true; ++i; s.fraction = digits(); }
    if (!s.whole && !s.fraction) return {};
    if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
        ++i;
        if (i < text.size() && (text[i] == '+' || text[i] == '-')) ++i;
        s.exponent = digits();
        if (!s.exponent) return {};
    }
    return i == text.size() ? std::optional{s} : std::nullopt;
}

template <class T>
T real(std::string_view text) {
    if (text.starts_with('+')) text.remove_prefix(1);
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc::result_out_of_range) return value;
    // Too large or too small: the exponent decides which.
    const auto at = text.find_first_of("eE");
    const bool small = at != text.npos && at + 1 < text.size() && text[at + 1] == '-';
    value = small ? T{} : std::numeric_limits<T>::infinity();
    return text.starts_with('-') ? -value : value;
}

// Official servers read a negative zero as a plain one.
Tag wide(std::string_view text) {
    const auto value = real<double>(text);
    return Tag::double_(value == 0 ? 0. : value);
}

template <class T>
std::optional<T> whole(std::string_view text) {
    if (text.starts_with('+')) text.remove_prefix(1);
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return {};
    return value;
}

// An unquoted word is a number when it has exactly the form of one.
Tag word(std::string_view text) {
    const auto lower = static_cast<char>(std::tolower(static_cast<unsigned char>(text.back())));
    const auto body = text.substr(0, text.size() - 1);
    if (lower == 'f' || lower == 'd') {
        if (shape(body)) return lower == 'f' ? Tag::float_(real<float>(body)) : wide(body);
    } else if (lower == 'b' || lower == 's' || lower == 'l') {
        if (const auto s = shape(body); s && !s->dot && !s->exponent && !s->leading_zero) {
            if (lower == 'b') { if (const auto v = whole<std::int8_t>(body)) return Tag::byte(*v); }
            else if (lower == 's') { if (const auto v = whole<std::int16_t>(body)) return Tag::short_(*v); }
            else if (const auto v = whole<std::int64_t>(body)) return Tag::long_(*v);
        }
    } else if (const auto s = shape(text)) {
        if (s->dot) return wide(text);
        if (!s->exponent && !s->leading_zero)
            if (const auto v = whole<std::int32_t>(text)) return Tag::int_(*v);
    }
    const auto is = [&](std::string_view name) {
        return std::ranges::equal(text, name, {}, [](char c) { return std::tolower(static_cast<unsigned char>(c)); });
    };
    if (is("true") || is("false")) return Tag::boolean(is("true"));
    return Tag::string(std::string(text));
}

class Reader {
public:
    Reader(std::string_view text, std::size_t at) : text_(text), at_(at) {}
    std::expected<Value, CommandFailure> run() {
        auto tag = value(0);
        if (!tag) return std::unexpected(std::move(fault_));
        return Value{std::move(*tag), at_};
    }

private:
    std::nullopt_t fail(std::string key, std::size_t at, std::vector<CommandArgument> arguments = {}) {
        fault_ = {std::move(key), std::move(arguments), at};
        return std::nullopt;
    }
    bool end() const { return at_ >= text_.size(); }
    void space() { while (!end() && std::isspace(static_cast<unsigned char>(text_[at_]))) ++at_; }
    bool expect(char c) {
        space();
        if (!end() && text_[at_] == c) return ++at_, true;
        fail("parsing.expected", at_, {std::string(1, c)});
        return false;
    }
    bool separator() {
        space();
        if (end() || text_[at_] != ',') return false;
        ++at_;
        space();
        return true;
    }
    std::optional<std::string> quoted() {
        const char quote = text_[at_++];
        std::string result;
        for (; !end(); ++at_) {
            const char c = text_[at_];
            if (c == quote) return ++at_, result;
            if (c != '\\') { result += c; continue; }
            if (at_ + 1 >= text_.size()) { ++at_; break; }
            const char next = text_[at_ + 1];
            if (next != quote && next != '\\') return fail("parsing.quote.escape", at_ + 1, {std::string(1, next)});
            result += next;
            ++at_;
        }
        return fail("parsing.quote.expected.end", text_.size());
    }
    std::string_view unquoted() {
        const auto from = at_;
        while (!end() && word_character(text_[at_])) ++at_;
        return text_.substr(from, at_ - from);
    }
    std::optional<Tag> value(int depth) {
        space();
        if (end()) return fail("argument.nbt.expected.value", at_);
        const char c = text_[at_];
        if (c == '{' || c == '[') {
            if (depth >= max_depth) { fault_ = {"arguments.nbtpath.too_deep"}; return std::nullopt; }
            if (c == '{') return compound(depth);
            return text_.size() - at_ > 2 && text_[at_ + 1] != '"' && text_[at_ + 1] != '\'' && text_[at_ + 2] == ';'
                ? array() : list(depth);
        }
        if (c == '"' || c == '\'') {
            auto string = quoted();
            if (!string) return std::nullopt;
            return Tag::string(std::move(*string));
        }
        const auto from = at_;
        const auto text = unquoted();
        if (text.empty()) return fail("argument.nbt.expected.value", from);
        return word(text);
    }
    std::optional<Tag> compound(int depth) {
        auto result = Tag::compound();
        ++at_;
        space();
        while (!end() && text_[at_] != '}') {
            const auto from = at_;
            std::optional<std::string> key;
            if (text_[at_] == '"' || text_[at_] == '\'') { key = quoted(); if (!key) return std::nullopt; }
            else key = std::string(unquoted());
            if (key->empty()) return fail("argument.nbt.expected.key", from);
            if (!expect(':')) return std::nullopt;
            auto item = value(depth + 1);
            if (!item) return std::nullopt;
            result.set(std::move(*key), std::move(*item));
            if (!separator()) break;
            if (end()) return fail("argument.nbt.expected.key", at_);
        }
        if (!expect('}')) return std::nullopt;
        return result;
    }
    std::optional<Tag> list(int depth) {
        ++at_;
        space();
        if (end()) return fail("argument.nbt.expected.value", at_);
        std::vector<Tag> items;
        while (text_[at_] != ']') {
            const auto from = at_;
            auto item = value(depth + 1);
            if (!item) return std::nullopt;
            if (!items.empty() && items.front().type() != item->type())
                return fail("argument.nbt.list.mixed", from, {type_name(item->type()), type_name(items.front().type())});
            items.push_back(std::move(*item));
            if (!separator()) break;
            if (end()) return fail("argument.nbt.expected.value", at_);
        }
        if (!expect(']')) return std::nullopt;
        auto result = Tag::list(items.empty() ? TagType::end : items.front().type());
        for (auto& item : items) result.push(std::move(item));
        return result;
    }
    template <class T>
    std::optional<Tag> elements(TagType type, TagType array, Tag (*make)(std::vector<T>)) {
        std::vector<T> items;
        space();
        while (!end() && text_[at_] != ']') {
            const auto from = at_;
            auto item = value(0);
            if (!item) return std::nullopt;
            if (item->type() != type) return fail("argument.nbt.array.mixed", from, {type_name(item->type()), type_name(array)});
            items.push_back(static_cast<T>(item->integer()));
            if (!separator()) break;
            if (end()) return fail("argument.nbt.expected.value", at_);
        }
        if (!expect(']')) return std::nullopt;
        return make(std::move(items));
    }
    std::optional<Tag> array() {
        const auto from = ++at_;
        const char kind = text_[at_];
        at_ += 2;
        space();
        if (end()) return fail("argument.nbt.expected.value", at_);
        if (kind == 'B') return elements<std::int8_t>(TagType::byte_, TagType::byte_array, Tag::byte_array);
        if (kind == 'I') return elements<std::int32_t>(TagType::int_, TagType::int_array, Tag::int_array);
        if (kind == 'L') return elements<std::int64_t>(TagType::long_, TagType::long_array, Tag::long_array);
        return fail("argument.nbt.array.invalid", from, {std::string(1, kind)});
    }

    std::string_view text_;
    std::size_t at_{};
    CommandFailure fault_{};
};
} // namespace

std::expected<Value, CommandFailure> read_legacy(std::string_view text, std::size_t at) { return Reader(text, at).run(); }
} // namespace circuit::server::snbt
