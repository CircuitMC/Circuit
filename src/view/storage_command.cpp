// SPDX-License-Identifier: AGPL-3.0-only
#include "storage_path.hpp"
#include "command_feedback.hpp"
#include "data_command.hpp"
#include "../server/item_argument.hpp"
#include "../server/storage_order.hpp"
#include <circuit/contracts/text.hpp>
#include <charconv>

namespace circuit::view {

gameplay::StorageResult StorageView::restore(const gameplay::CommandStore::Image& image) {
    if (auto result = values_.restore(image); !result) return result;
    restored_.clear();
    for (const auto& entry : image) restored_.insert(entry.id);
    return {};
}

gameplay::StorageResult StorageView::apply(const contracts::CommandStorage& write,
                                           const std::optional<contracts::StorageValue>& live) {
    auto result = live ? values_.apply({write.id, *live}) : values_.apply(write);
    if (result) restored_.erase(write.id);
    return result;
}

std::optional<protocol::nbt::Tag> StorageView::read(std::string_view id) const {
    const auto value = values_.get(id);
    if (value.empty()) return protocol::nbt::Tag::compound();
    protocol::Reader reader(value.bytes());
    auto tag = protocol::nbt::read_network(reader);
    if (!tag) return {};
    if (restored_.contains(id)) return server::storage_order(*tag, false);
    return std::move(*tag);
}

namespace {
using namespace command_feedback;
using namespace storage;
using Words = std::span<const std::string_view>;

Result<Tag> open(const StorageView& store, std::string_view id) {
    auto tag = store.read(id);
    if (!tag) return unsupported();
    return std::move(*tag);
}

Result<int> integer(std::string_view token, std::size_t offset) {
    const auto number = token.substr(0, token.find_first_not_of("0123456789.-"));
    if (number.empty()) return std::unexpected(CommandError{translated("parsing.int.expected"), offset});
    int value;
    const auto [last, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
    if (ec != std::errc{} || last != number.data() + number.size())
        return std::unexpected(CommandError{translated("parsing.int.invalid", strings({number})), offset});
    if (number != token)
        return std::unexpected(CommandError{translated("command.expected.separator"), offset + number.size()});
    return value;
}

Result<Tag> substring(const Tag& input, int begin, std::optional<int> end, bool modern) {
    std::string text;
    if (input.type() == TagType::string) text = input.text();
    else {
        auto value = storage_text(input);
        if (!value) return unsupported();
        if (input.type() < TagType::byte_ || input.type() > TagType::double_)
            return std::unexpected(CommandError{
                translated("commands.data.modify.expected_value", strings({*value}))});
        text = std::move(*value);
    }
    const auto size = contracts::utf16_length(text, UINT16_MAX);
    if (!size) return unsupported();
    const auto length = static_cast<int>(*size);
    const auto first = begin < 0 ? begin + length : begin;
    const auto last = end && *end < 0 ? *end + length : end.value_or(length);
    if (first < 0 || first > last || last > length)
        return std::unexpected(CommandError{
            numeric_arguments("commands.data.modify.invalid_substring", {first, last}, modern)});
    // The saved value must round-trip through standard and modified UTF-8.
    // Reject a boundary inside a surrogate pair instead of splitting it.
    std::size_t start = text.npos;
    int units{};
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i < text.size() && continuation(text[i])) continue;
        if (units == first) start = i;
        if (units == last && start != text.npos) return Tag::string(text.substr(start, i - start));
        if (i < text.size()) units += static_cast<unsigned char>(text[i]) >= 0xf0 ? 2 : 1;
    }
    return unsupported();
}

struct Request {
    std::string_view text;
    Words words;
    bool modern;
    const StorageView& current;
    const StorageLookup& lookup;

    std::size_t offset(std::size_t i) const {
        return i < words.size() ? words[i].data() - text.data() : text.size();
    }
    std::unexpected<CommandError> syntax(std::size_t i) const {
        return std::unexpected(CommandError{
            translated(i < words.size() ? "command.unknown.argument" : "command.unknown.command"), offset(i)});
    }

    Result<std::string> resource(std::size_t i) const {
        const auto token = words[i];
        const auto invalid = token.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._:/-");
        if (invalid != token.npos)
            return std::unexpected(CommandError{translated("command.expected.separator"), offset(i) + invalid});
        std::string id;
        if (!token.contains(':')) id = "minecraft:";
        else if (token.starts_with(':')) id = "minecraft";
        id += token;
        if (!contracts::valid_storage_id(id))
            return std::unexpected(CommandError{translated("argument.id.invalid"), offset(i)});
        return id;
    }

    Result<Tag> literal(std::size_t i) const {
        if (i >= words.size()) return syntax(i);
        server::MixedList mixed;
        auto tag = server::storage_literal(text.substr(offset(i)), modern, &mixed);
        if (!tag && mixed.actual != TagType::end) {
            constexpr std::string_view types[] = {"TAG_End", "TAG_Byte", "TAG_Short", "TAG_Int", "TAG_Long",
                "TAG_Float", "TAG_Double", "TAG_Byte_Array", "TAG_String", "TAG_List", "TAG_Compound",
                "TAG_Int_Array", "TAG_Long_Array"};
            return std::unexpected(CommandError{translated("argument.nbt.list.mixed",
                strings({types[static_cast<unsigned>(mixed.actual)], types[static_cast<unsigned>(mixed.expected)]})),
                offset(i) + mixed.offset});
        }
        if (!tag) return unsupported();
        return std::move(*tag);
    }

    Result<Values> source(std::size_t i) const {
        if (i >= words.size()) return syntax(i);
        const bool string = words[i] == "string";
        if (words[i] == "value") {
            auto value = literal(i + 1);
            if (!value) return std::unexpected(value.error());
            Values result;
            result.push_back(std::move(*value));
            return result;
        }
        if (!string && words[i] != "from") return syntax(i);
        ++i;
        if (i >= words.size()) return syntax(i);
        const auto kind = words[i];
        if (kind != "storage" && kind != "block" && kind != "entity") return syntax(i);
        const auto at = i + (kind == "block" ? 4 : 2);
        if (at > words.size()) return syntax(words.size());
        if (words.size() > at + (string ? 3 : 1)) return syntax(at + (string ? 3 : 1));
        Path path;
        if (at < words.size()) {
            auto parsed = parse_path(words[at]);
            if (!parsed) return std::unexpected(parsed.error());
            path = std::move(*parsed);
        }
        int begin{};
        std::optional<int> end;
        for (auto index = at + 1; index < words.size(); ++index) {
            const auto n = integer(words[index], offset(index));
            if (!n) return std::unexpected(n.error());
            if (index == at + 1) begin = *n;
            else end = *n;
        }

        Result<Tag> root;
        if (kind == "storage") {
            const auto id = resource(i + 1);
            if (!id) return std::unexpected(id.error());
            root = open(current, *id);
        } else {
            if (!lookup) return unsupported();
            root = lookup(words.subspan(i, at - i), path.empty() ? std::string_view{} : path.front().key);
        }
        if (!root) return std::unexpected(root.error());
        auto values = select(std::move(*root), path);
        if (!values || !string) return values;
        for (auto& field : *values) {
            auto converted = substring(field, begin, end, modern);
            if (!converted) return std::unexpected(converted.error());
            field = std::move(*converted);
        }
        return values;
    }

    Result<StorageAnswer> execute() const {
        if (words.size() < 2) return syntax(words.size());
        const auto op = words[1];
        if (op != "get" && op != "merge" && op != "remove" && op != "modify") return syntax(1);
        if (words.size() < 4) return syntax(words.size());
        if (words[2] != "storage") return syntax(2);
        auto id = resource(3);
        if (!id) return std::unexpected(id.error());
        auto root = open(current, *id);
        if (!root) return std::unexpected(root.error());
        if (op == "merge") {
            auto value = literal(4);
            if (!value) return std::unexpected(value.error());
            if (value->type() != TagType::compound) return unsupported();
            return change(*root, std::move(*id), {}, Edit{Operation::merge, 0, {std::move(*value)}}, modern);
        }
        if (words.size() == 4) {
            if (op != "get") return syntax(4);
            return StorageAnswer{storage_data_query(*root, *id, {}, {})};
        }
        auto path = parse_path(words[4]);
        if (!path) return std::unexpected(path.error());
        if (op == "get") {
            if (words.size() > 6) return syntax(6);
            auto values = select(std::move(*root), *path);
            if (!values) return std::unexpected(values.error());
            if (values->size() != 1) return std::unexpected(CommandError{translated("commands.data.get.multiple")});
            const auto scale = words.size() == 6 ? std::optional{words[5]} : std::nullopt;
            return StorageAnswer{storage_data_query(values->front(), *id, words[4], scale)};
        }
        if (op == "remove") {
            if (words.size() > 5) return syntax(5);
            return change(*root, std::move(*id), *path, Edit{Operation::remove}, modern);
        }
        if (words.size() < 6) return syntax(5);
        const auto action = words[5];
        std::size_t i = 6;
        Edit edit{Operation::insert};
        if (action == "merge") edit.action = Operation::merge;
        else if (action == "set") edit.action = Operation::set;
        else if (action == "append") edit.index = -1;
        else if (action == "insert") {
            if (words.size() <= i) return syntax(i);
            const auto index = integer(words[i], offset(i));
            if (!index) return std::unexpected(index.error());
            edit.index = *index;
            ++i;
        } else if (action != "prepend") return syntax(5);
        auto values = source(i);
        if (!values) return std::unexpected(values.error());
        edit.values = std::move(*values);
        return change(*root, std::move(*id), *path, edit, modern);
    }
};
} // namespace

std::expected<StorageAnswer, command_feedback::CommandError> storage_command(
    std::string_view text, Words words, bool modern, const StorageView& current,
    const StorageLookup& lookup) {
    return Request{text, words, modern, current, lookup}.execute();
}
} // namespace circuit::view
