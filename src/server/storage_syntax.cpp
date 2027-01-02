// SPDX-License-Identifier: AGPL-3.0-only
#include "storage_syntax.hpp"
#include "snbt.hpp"
#include "item_argument.hpp"
#include <charconv>

namespace circuit::server::storage_syntax {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using storage_edit::Operation;
using Words = std::span<const std::string_view>;
template<class T> using Result = std::expected<T, Error>;

Result<int> integer(std::string_view token, std::size_t offset) {
    const auto number = token.substr(0, token.find_first_not_of("0123456789.-"));
    if (number.empty()) return std::unexpected(Error{"parsing.int.expected", offset});
    int value;
    const auto [last, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
    if (ec != std::errc{} || last != number.data() + number.size())
        return std::unexpected(Error{"parsing.int.invalid", offset, number});
    if (number != token)
        return std::unexpected(Error{"command.expected.separator", offset + number.size()});
    return value;
}

struct Request {
    std::string_view text;
    Words words;
    bool modern;

    std::size_t offset(std::size_t i) const {
        return i < words.size() ? words[i].data() - text.data() : text.size();
    }
    std::unexpected<Error> syntax(std::size_t i) const {
        // The separator is there, but nothing follows it.
        if (i >= words.size() && text.ends_with(' ')) return std::unexpected(Error{"command.unknown.argument", text.size() - 1});
        return std::unexpected(Error{
            i < words.size() ? "command.unknown.argument" : "command.unknown.command", offset(i)});
    }

    Result<std::string> resource(std::size_t i) const {
        const auto token = words[i];
        const auto invalid = token.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._:/-");
        if (invalid != token.npos)
            return std::unexpected(Error{"command.expected.separator", offset(i) + invalid});
        std::string id;
        if (!token.contains(':')) id = "minecraft:";
        else if (token.starts_with(':')) id = "minecraft";
        id += token;
        if (!contracts::valid_storage_id(id))
            return std::unexpected(Error{"argument.id.invalid", offset(i)});
        return id;
    }

    Result<Tag> literal(std::size_t i) const {
        if (i >= words.size()) return syntax(i);
        auto value = snbt::read(text, offset(i), modern);
        if (!value) return std::unexpected(Error{.failure = std::move(value.error())});
        if (value->end != text.size()) {
            // An unquoted word of 1.21.8 takes the spaces after it along.
            const bool behind = value->end && text[value->end - 1] == ' ';
            const bool separated = text[value->end] == ' ' || behind;
            const auto next = value->end + (separated && !behind && value->end + 1 < text.size());
            return std::unexpected(Error{separated ? "command.unknown.argument" : "command.expected.separator", next});
        }
        return std::move(value->tag);
    }

    // The outer command splitter also separates spaces inside quoted
    // names and compound filters. Advance by the parsed NBT path instead.
    Result<Path> path(std::size_t& i) const {
        if (i >= words.size()) return syntax(i);
        const auto rest = text.substr(offset(i));
        auto steps = nbt_path::parse(rest);
        if (!steps) return std::unexpected(Error{});
        const auto count = steps->back().prefix;
        if (count != rest.size() && rest[count] != ' ') return std::unexpected(Error{});
        const auto stop = offset(i) + count;
        while (i < words.size() && offset(i) < stop) ++i;
        return Path{std::string(rest.substr(0, count)), std::move(*steps)};
    }

    Result<void> source(std::size_t i, Instruction& result) const {
        if (i >= words.size()) return syntax(i);
        if (words[i] == "value") {
            auto value = literal(i + 1);
            if (!value) return std::unexpected(value.error());
            result.edit.values.push_back(std::move(*value));
            return {};
        }
        auto& src = result.source.emplace();
        src.string = words[i] == "string";
        if (!src.string && words[i] != "from") return syntax(i);
        if (++i == words.size()) return syntax(i);
        const auto kind = words[i];
        if (kind != "storage" && kind != "block" && kind != "entity") return syntax(i);
        src.first = i;
        src.count = kind == "block" ? 4 : 2;
        if (src.count > words.size() - i) return syntax(words.size());
        if (kind == "storage") {
            auto id = resource(i + 1);
            if (!id) return std::unexpected(id.error());
            src.id = std::move(*id);
        }
        i += src.count;
        if (i < words.size()) {
            auto parsed = path(i);
            if (!parsed) return std::unexpected(parsed.error());
            src.path = std::move(*parsed);
        }
        const auto count = src.string ? 2u : 0u;
        if (words.size() - i > count) return syntax(i + count);
        for (auto at = i; at < words.size(); ++at) {
            auto n = integer(words[at], offset(at));
            if (!n) return std::unexpected(n.error());
            if (at == i) src.begin = *n;
            else src.end = *n;
        }
        return {};
    }

    enum class Target { storage, block, entity };

    Result<Instruction> parse(Target where = Target::storage) const {
        const bool block = where == Target::block;
        if (words.size() < 2) return syntax(words.size());
        const auto op = words[1];
        if (op != "get" && op != "merge" && op != "remove" && op != "modify") return syntax(1);
        if (words.size() < 4) return syntax(words.size());
        Instruction result;
        result.query = op == "get";
        std::size_t i = block ? 6 : 4;
        if (block) {
            if (words[2] != "block" || result.query) return syntax(2);
            if (words.size() < i) return syntax(words.size());
        } else if (where == Target::entity) {
            if (words[2] != "entity" || result.query) return syntax(2);
        } else {
            if (words[2] != "storage") return syntax(2);
            auto id = resource(3);
            if (!id) return std::unexpected(id.error());
            result.id = std::move(*id);
        }
        if (op == "merge") {
            auto value = literal(i);
            if (!value) return std::unexpected(value.error());
            if (value->type() != TagType::compound) return std::unexpected(Error{});
            result.edit.action = Operation::merge;
            result.edit.values.push_back(std::move(*value));
            return result;
        }
        if (i == words.size() && result.query) return result;
        auto target = path(i);
        if (!target) return std::unexpected(target.error());
        result.target = std::move(*target);
        if (result.query) {
            if (i + 1 < words.size()) return syntax(i + 1);
            if (i < words.size()) result.scale = words[i];
            return result;
        }
        if (op == "remove") {
            if (i < words.size()) return syntax(i);
            result.edit.action = Operation::remove;
            return result;
        }
        if (i == words.size()) return syntax(i);
        const auto action = words[i++];
        auto& edit = result.edit;
        if (action == "merge") edit.action = Operation::merge;
        else if (action == "set") edit.action = Operation::set;
        else {
            edit.action = Operation::insert;
            if (action == "append") edit.index = -1;
            else if (action == "insert") {
                if (i == words.size()) return syntax(i);
                auto n = integer(words[i], offset(i));
                if (!n) return std::unexpected(n.error());
                edit.index = *n;
                ++i;
            } else if (action != "prepend") return syntax(i - 1);
        }
        if (auto ok = source(i, result); !ok) return std::unexpected(ok.error());
        return result;
    }
};
} // namespace

std::expected<Instruction, Error> parse(std::string_view text, Words words, bool modern) {
    return Request{text, words, modern}.parse();
}

std::expected<Instruction, Error> parse_block(std::string_view text, Words words, bool modern) {
    return Request{text, words, modern}.parse(Request::Target::block);
}

std::expected<Instruction, Error> parse_entity(std::string_view text, Words words, bool modern) {
    return Request{text, words, modern}.parse(Request::Target::entity);
}
} // namespace circuit::server::storage_syntax
