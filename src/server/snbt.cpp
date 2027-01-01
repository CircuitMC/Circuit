// SPDX-License-Identifier: AGPL-3.0-only
#include "snbt.hpp"
#include "snbt_suggestions.hpp"
#include "snbt_legacy.hpp"
#include "entity_selector.hpp"
#include "item_argument.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <optional>

namespace circuit::server::snbt {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace {
bool digit(char c) { return c >= '0' && c <= '9'; }
bool hexadecimal(char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }
char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

void utf8(std::string& out, std::uint32_t code) {
    if (code < 0x80) out += static_cast<char>(code);
    else if (code < 0x800) { out += static_cast<char>(0xc0 | code >> 6); out += static_cast<char>(0x80 | (code & 63)); }
    else if (code < 0x10000) {
        out += static_cast<char>(0xe0 | code >> 12);
        out += static_cast<char>(0x80 | (code >> 6 & 63));
        out += static_cast<char>(0x80 | (code & 63));
    } else {
        out += static_cast<char>(0xf0 | code >> 18);
        out += static_cast<char>(0x80 | (code >> 12 & 63));
        out += static_cast<char>(0x80 | (code >> 6 & 63));
        out += static_cast<char>(0x80 | (code & 63));
    }
}

// The grammar of 1.21.8. Alternatives are tried in order; of all the places
// where one stopped, the farthest is reported, with the first reason noted
// there.
class Reader {
public:
    Reader(std::string_view text, std::size_t at, std::string* hints = nullptr) : text_(text), at_(at), hints_(hints) {}
    std::expected<Value, CommandFailure> run() {
        auto tag = value(0);
        if (!tag) return std::unexpected(std::move(fault_));
        return Value{std::move(*tag), at_};
    }

private:
    std::nullopt_t fail(std::size_t at, std::string key, std::vector<CommandArgument> arguments = {}) {
        if (fault_.key.empty() || at > *fault_.cursor) fault_ = {std::move(key), std::move(arguments), at};
        return std::nullopt;
    }
    // Alternatives can offer literals even when a shorter parse succeeds
    // (an integer can still take a decimal point, exponent or suffix).
    void offer(std::size_t at, std::string_view choices) {
        if (hints_ && at == text_.size())
            for (const char c : choices)
                if (c != '|' && !hints_->contains(c)) *hints_ += c;
    }
    std::nullopt_t want(std::size_t at, std::string_view literal) {
        offer(at, literal);
        return fail(at, "argument.literal.incorrect", {std::string(literal)});
    }
    char look(std::size_t at) const { return at < text_.size() ? text_[at] : '\0'; }
    void space() { while (at_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[at_]))) ++at_; }
    bool take(char c) {
        space();
        if (look(at_) == c) return ++at_, true;
        want(at_, c == '"' ? "\"" : std::string(1, c));
        return false;
    }
    // The place of the next token: every one may follow whitespace.
    std::size_t skip(std::size_t p) const {
        while (p < text_.size() && std::isspace(static_cast<unsigned char>(text_[p]))) ++p;
        return p;
    }
    // One character of a pair such as "e|E".
    bool letter(std::size_t& p, std::string_view pair) {
        const auto at = skip(p);
        if (look(at) == pair[0] || look(at) == pair[2]) return p = at + 1, true;
        want(at, pair);
        return false;
    }
    std::string sign(std::size_t& p) {
        const auto at = skip(p);
        if (look(at) != '+' && look(at) != '-') return want(at, "+"), std::string();
        p = at + 1;
        return look(at) == '-' ? "-" : "";
    }

    // Digits, which may contain underscores but not start or end with one.
    template <class Accept>
    std::optional<std::string> digits(std::size_t& p, Accept accept, std::string_view missing) {
        const auto from = skip(p);
        auto end = from;
        while (accept(look(end)) || look(end) == '_') ++end;
        if (end == from) return fail(from, std::string(missing));
        const auto run = text_.substr(from, end - from);
        if (run.front() == '_' || run.back() == '_') return fail(from, "snbt.parser.underscore_not_allowed");
        p = end;
        std::string out;
        std::ranges::copy_if(run, std::back_inserter(out), [](char c) { return c != '_'; });
        return out;
    }
    std::optional<std::string> decimals(std::size_t& p) { return digits(p, digit, "snbt.parser.expected_decimal_numeral"); }

    std::optional<Tag> real(std::size_t from) {
        auto p = from;
        std::string body = sign(p);
        bool dot{}, exponent{};
        const auto point = [&] {
            const auto at = skip(p);
            if (look(at) != '.') return want(at, "."), false;
            p = at + 1;
            return true;
        };
        if (const auto whole = decimals(p)) {
            body += *whole;
            if (dot = point(); dot) {
                const auto at = skip(p);
                const bool more = digit(look(at)) || look(at) == '_';
                const auto part = decimals(p);
                if (!part && more) return std::nullopt;
                body += "." + part.value_or("0");
            }
        } else {
            if (!point()) return std::nullopt;
            const auto part = decimals(p);
            if (!part) return std::nullopt;
            dot = true;
            body += "0." + *part;
        }
        if (letter(p, "e|E")) {
            exponent = true;
            body += 'e' + sign(p);
            const auto part = decimals(p);
            if (!part) return std::nullopt;
            body += *part;
        }
        const bool narrow = letter(p, "f|F");
        if (!narrow && !letter(p, "d|D") && !dot && !exponent) return std::nullopt;
        const auto convert = [&]<class T>(T value) {
            const auto [end, code] = std::from_chars(body.data(), body.data() + body.size(), value);
            if (code == std::errc::result_out_of_range) {
                value = body.contains("e-") ? T{} : std::numeric_limits<T>::infinity();
                if (body.front() == '-') value = -value;
            }
            return value;
        };
        const auto single = narrow ? convert(float{}) : 0.f;
        const auto value = narrow ? 0. : convert(double{});
        if (std::isinf(value) || std::isinf(single)) return fail(p, "snbt.parser.infinity_not_allowed");
        at_ = p;
        // The official servers read a negative zero as a plain one.
        return narrow ? Tag::float_(single) : Tag::double_(value == 0 ? 0. : value);
    }

    // `array`: the elements of a typed array take the array's own type, and
    // are converted only when the array has ended.
    std::optional<Tag> whole(std::size_t from, TagType array = TagType::end) {
        auto p = from;
        const auto minus = sign(p);
        const auto start = skip(p);
        int radix = 10;
        std::optional<std::string> run;
        if (look(start) == '0' && lower(look(start + 1)) == 'x') {
            p = start + 2;
            radix = 16;
            run = digits(p, hexadecimal, "snbt.parser.expected_hex_numeral");
        } else if (look(start) == '0' && lower(look(start + 1)) == 'b') {
            p = start + 2;
            radix = 2;
            run = digits(p, [](char c) { return c == '0' || c == '1'; }, "snbt.parser.expected_binary_numeral");
            if (!run) p = start, radix = 10, run = decimals(p);
        } else run = decimals(p);
        if (!run) return std::nullopt;
        if (radix == 10 && run->size() > 1 && run->front() == '0') return fail(p, "snbt.parser.leading_zero_not_allowed");

        auto type = array == TagType::byte_array ? TagType::byte_ : array == TagType::long_array ? TagType::long_ : TagType::int_;
        const auto width = [&](std::size_t& at) {
            if (letter(at, "b|B")) return type = TagType::byte_, true;
            if (letter(at, "s|S")) return type = TagType::short_, true;
            if (letter(at, "i|I")) return type = TagType::int_, true;
            if (letter(at, "l|L")) return type = TagType::long_, true;
            return false;
        };
        std::optional<bool> declared;
        auto next = p;
        if (letter(next, "u|U") && width(next)) declared = true, p = next;
        else if (next = p, letter(next, "s|S") && width(next)) declared = false, p = next;
        else if (next = p, width(next)) p = next;
        const bool unsign = declared.value_or(radix != 10);
        const bool negative = !minus.empty();
        const auto refuse = [&](std::string key, std::vector<CommandArgument> arguments = {}) -> std::optional<Tag> {
            if (array == TagType::end) return fail(p, std::move(key), std::move(arguments));
            if (!late_) late_ = CommandFailure{std::move(key), std::move(arguments), {}};
            at_ = p;
            return Tag::int_(0);
        };
        if (unsign && negative) return refuse("snbt.parser.expected_non_negative_number");
        const auto written = minus + *run;
        const int bits = type == TagType::byte_ ? 8 : type == TagType::short_ ? 16 : type == TagType::int_ ? 32 : 64;
        std::uint64_t magnitude{};
        const auto [end, code] = std::from_chars(run->data(), run->data() + run->size(), magnitude, radix);
        const auto limit = unsign ? (bits == 64 ? UINT64_MAX : (std::uint64_t{1} << bits) - 1)
                                  : (std::uint64_t{1} << (bits - 1)) - !negative;
        if (code != std::errc{} || magnitude > limit) {
            const auto reason = unsign && bits < 32 ? "out of range: " + written
                : unsign && bits == 32 ? std::format("String value {} exceeds range of unsigned int.", written)
                : bits < 32 ? std::format("Value out of range. Value:\"{}\" Radix:{}", written, radix)
                : std::format("For input string: \"{}\"{}", written, radix == 10 ? "" : std::format(" under radix {}", radix));
            return refuse("snbt.parser.number_parse_failure", {reason});
        }
        if (array != TagType::end) {
            const auto widest = array == TagType::byte_array ? TagType::byte_ : array == TagType::int_array ? TagType::int_ : TagType::long_;
            if (type > widest) return refuse("snbt.parser.invalid_array_element_type");
        }
        const auto value = static_cast<std::int64_t>(negative ? -magnitude : magnitude);
        at_ = p;
        switch (type) {
        case TagType::byte_: return Tag::byte(static_cast<std::int8_t>(value));
        case TagType::short_: return Tag::short_(static_cast<std::int16_t>(value));
        case TagType::int_: return Tag::int_(static_cast<std::int32_t>(value));
        default: return Tag::long_(value);
        }
    }

    std::optional<std::string> quoted() {
        const char quote = text_[at_];
        auto p = at_ + 1;
        std::string out;
        for (;;) {
            const char c = look(p);
            if (p >= text_.size()) {
                offer(p, "\"'\\");
                return fail(p, "snbt.parser.invalid_string_contents");
            }
            if (c == quote) break;
            if (c != '\\') { out += c; ++p; continue; }
            const auto escape = ++p;
            const auto code = [&](std::size_t count) -> std::optional<std::uint32_t> {
                std::uint32_t value{};
                std::size_t n{};
                while (n < count && hexadecimal(look(p + n))) ++n;
                if (n < count) return fail(p, "snbt.parser.expected_hex_escape", {std::to_string(count)});
                std::from_chars(text_.data() + p, text_.data() + p + count, value, 16);
                p += count;
                return value;
            };
            std::optional<std::uint32_t> point;
            switch (look(p++)) {
            case 'b': out += '\b'; continue;
            case 's': out += ' '; continue;
            case 't': out += '\t'; continue;
            case 'n': out += '\n'; continue;
            case 'f': out += '\f'; continue;
            case 'r': out += '\r'; continue;
            case '\\': out += '\\'; continue;
            case '\'': out += '\''; continue;
            case '"': out += '"'; continue;
            case 'x': point = code(2); break;
            case 'u': point = code(4); break;
            case 'U': point = code(8); break;
            case 'N': {
                // The names of the characters are not known here.
                if (look(p) != '{') return want(p, "{");
                const auto end = text_.find('}', p);
                return fail(end == text_.npos ? text_.size() : end + 1, "snbt.parser.invalid_character_name");
            }
            default: return want(escape, "b");
            }
            if (!point) return std::nullopt;
            if (*point > 0x10ffff) return fail(p, "snbt.parser.invalid_codepoint", {std::format("U+{:08X}", *point)});
            utf8(out, *point);
        }
        at_ = p + 1;
        return out;
    }

    std::string word() {
        const auto from = at_;
        while (at_ < text_.size() && word_character(text_[at_])) ++at_;
        return std::string(text_.substr(from, at_ - from));
    }

    std::optional<Tag> value(int depth) {
        space();
        const auto from = at_;
        const char c = look(from);
        if (digit(c) || c == '+' || c == '-' || c == '.') {
            if (auto number = real(from)) return number;
            if (auto number = whole(from)) return number;
            // Last it is tried as a word, which cannot start like a number.
            auto end = from;
            while (word_character(look(end))) ++end;
            return want(skip(end), "(");
        }
        if (c == '"' || c == '\'') {
            auto string = quoted();
            if (!string) return std::nullopt;
            return Tag::string(std::move(*string));
        }
        if (c == '{' || c == '[') {
            if (depth >= max_depth) {
                fault_ = {"arguments.nbtpath.too_deep", {}, std::nullopt};
                return std::nullopt;
            }
            return c == '{' ? compound(depth) : list(depth);
        }
        const auto name = word();
        if (name.empty()) return fail(from, "snbt.parser.expected_unquoted_string");
        space();
        if (look(at_) == '(') return operation(name, depth);
        want(at_, "(");
        const auto is = [&](std::string_view other) { return std::ranges::equal(name, other, {}, lower); };
        if (is("true") || is("false")) return Tag::boolean(is("true"));
        return Tag::string(name);
    }

    std::optional<Tag> operation(const std::string& name, int depth) {
        if (depth >= max_depth) {
            fault_ = {"arguments.nbtpath.too_deep", {}, std::nullopt};
            return std::nullopt;
        }
        ++at_;
        std::vector<Tag> arguments;
        if (!sequence(')', arguments, [&] { return value(depth + 1); })) return std::nullopt;
        if (name == "bool" && arguments.size() == 1) {
            const auto& input = arguments.front();
            if (input.type() >= TagType::byte_ && input.type() <= TagType::long_) return Tag::boolean(input.integer() != 0);
            if (input.type() == TagType::float_ || input.type() == TagType::double_) return Tag::boolean(input.real() != 0);
            return fail(at_, "snbt.parser.expected_number_or_boolean");
        }
        if (name == "uuid" && arguments.size() == 1) {
            const auto id = arguments.front().type() == TagType::string ? selector::loose_uuid(arguments.front().text()) : std::nullopt;
            if (!id) return fail(at_, "snbt.parser.expected_string_uuid");
            return Tag::int_array({static_cast<std::int32_t>(id->high >> 32), static_cast<std::int32_t>(id->high),
                                   static_cast<std::int32_t>(id->low >> 32), static_cast<std::int32_t>(id->low)});
        }
        return fail(at_, "snbt.parser.no_such_operation", {std::format("{}/{}", name, arguments.size())});
    }

    // Items separated by commas, with an optional last comma.
    template <class Out, class Item>
    bool sequence(char close, Out& out, Item item) {
        for (;;) {
            space();
            if (look(at_) == close) return ++at_, true;
            if (at_ == text_.size()) offer(at_, std::string_view(&close, 1));
            auto next = item();
            if (!next) return false;
            out.push_back(std::move(*next));
            if (!take(',')) return take(close);
        }
    }

    std::optional<Tag> compound(int depth) {
        ++at_;
        std::vector<std::pair<std::string, Tag>> fields;
        const auto field = [&]() -> std::optional<std::pair<std::string, Tag>> {
            const char c = look(at_);
            std::optional<std::string> key;
            const auto from = at_;
            if (c == '"' || c == '\'') key = quoted();
            else if (key = word(); key->empty()) {
                offer(from, "'");
                want(from, "\"");
                return std::nullopt;
            }
            if (!key) return std::nullopt;
            if (!take(':')) return std::nullopt;
            auto tag = value(depth + 1);
            if (!tag) return std::nullopt;
            if (key->empty()) return fail(at_, "snbt.parser.empty_key");
            return std::pair{std::move(*key), std::move(*tag)};
        };
        if (!sequence('}', fields, field)) return std::nullopt;
        auto result = Tag::compound();
        for (auto& [key, tag] : fields) result.set(std::move(key), std::move(tag));
        return result;
    }

    std::optional<Tag> list(int depth) {
        ++at_;
        space();
        const char kind = look(at_);
        offer(at_, "BIL");
        std::vector<Tag> items;
        if (kind != 'B' && kind != 'I' && kind != 'L') want(at_, "B");
        else {
            const auto p = skip(at_ + 1);
            if (look(p) != ';') want(p, ";");
            else {
                at_ = p + 1;
                const auto type = kind == 'B' ? TagType::byte_array : kind == 'I' ? TagType::int_array : TagType::long_array;
                late_.reset();
                if (!sequence(']', items, [&] { return whole(at_, type); })) return std::nullopt;
                if (late_) return fail(at_, std::move(late_->key), std::move(late_->arguments));
                const auto convert = [&]<class T>(std::vector<T> out) {
                    for (const auto& item : items) out.push_back(static_cast<T>(item.integer()));
                    return out;
                };
                if (kind == 'B') return Tag::byte_array(convert(std::vector<std::int8_t>{}));
                if (kind == 'I') return Tag::int_array(convert(std::vector<std::int32_t>{}));
                return Tag::long_array(convert(std::vector<std::int64_t>{}));
            }
        }
        if (!sequence(']', items, [&] { return value(depth + 1); })) return std::nullopt;
        return storage_list(std::move(items));
    }

    std::string_view text_;
    std::size_t at_{};
    std::string* hints_{};
    CommandFailure fault_{};
    std::optional<CommandFailure> late_{}; // of an array element
};
} // namespace

std::string suggestions(std::string_view input) {
    std::string hints;
    (void)Reader(input, 0, &hints).run();
    return hints;
}

std::expected<Value, CommandFailure> read(std::string_view text, std::size_t at, bool modern) {
    return modern ? Reader(text, at).run() : read_legacy(text, at);
}
} // namespace circuit::server::snbt
