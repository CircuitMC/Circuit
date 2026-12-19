// SPDX-License-Identifier: AGPL-3.0-only
#include "storage_path.hpp"
#include "command_feedback.hpp"
#include "data_command.hpp"
#include "../server/item_argument.hpp"
#include "../server/storage_order.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>

namespace circuit::view::storage {
using namespace command_feedback;
using contracts::StorageValue;

using server::storage_order;

std::unexpected<CommandError> unsupported() {
    return std::unexpected(CommandError{Tag::string("Invalid or unsupported storage operation.")});
}

Result<Path> parse_path(std::string_view token) {
    const auto original = token;
    Path path;
    while (!token.empty()) {
        if (path.size() == StorageValue::max_depth) return unsupported();
        Step step{Step::field, {}};
        if (token.starts_with('[')) {
            const auto end = token.find(']');
            if (end == token.npos || path.empty()) return unsupported();
            const auto index = token.substr(1, end - 1);
            if (index.empty()) step.kind = Step::all;
            else if (index.starts_with('{')) {
                auto predicate = server::storage_literal(index);
                if (!predicate || predicate->type() != TagType::compound) return unsupported();
                step.kind = Step::filter;
                step.pattern = std::move(*predicate);
            } else {
                const auto [last, ec] = std::from_chars(index.data(), index.data() + index.size(), step.position);
                if (ec != std::errc{} || last != index.data() + index.size()) return unsupported();
                step.kind = Step::index;
            }
            token.remove_prefix(end + 1);
        } else {
            if (!path.empty()) {
                if (!token.starts_with('.')) return unsupported();
                token.remove_prefix(1);
            }
            if (token.starts_with('"') || token.starts_with('\'')) {
                const auto end = token.find(token.front(), 1);
                if (end == token.npos) return unsupported();
                auto key = server::storage_literal(token.substr(0, end + 1));
                if (!key || key->type() != TagType::string) return unsupported();
                step.key = key->text();
                token.remove_prefix(end + 1);
            } else {
                step.key = token.substr(0, token.find_first_of(".["));
                if (step.key.empty() || step.key.find_first_of(" {}]\"'") != std::string::npos) return unsupported();
                token.remove_prefix(step.key.size());
            }
        }
        step.prefix = original.substr(0, original.size() - token.size());
        path.push_back(std::move(step));
    }
    if (path.empty()) return unsupported();
    return path;
}

namespace {
bool matches(const Tag& value, const Tag& pattern) {
    if (value.type() != pattern.type()) return false;
    if (pattern.type() != TagType::compound) return pattern == value;
    for (std::size_t i = 0; i < pattern.keys().size(); ++i) {
        const auto* field = value.find(pattern.keys()[i]);
        if (!field || !matches(*field, pattern.items()[i])) return false;
    }
    return true;
}

bool selected(const Step& step, const Tag& value, std::size_t i, std::size_t length) {
    if (step.kind == Step::all) return true;
    if (step.kind == Step::filter) return matches(value, step.pattern);
    const auto at = step.position < 0 ? step.position + static_cast<int>(length) : step.position;
    return std::cmp_equal(at, i);
}

bool array(const Tag& value) {
    return value.type() == TagType::int_array || value.type() == TagType::long_array ||
           value.type() == TagType::byte_array;
}

Tag number(const Tag& value, std::size_t index) {
    const auto n = value.array()[index];
    if (value.type() == TagType::byte_array) return Tag::byte(static_cast<std::int8_t>(n));
    if (value.type() == TagType::int_array) return Tag::int_(static_cast<std::int32_t>(n));
    return Tag::long_(n);
}

std::unexpected<CommandError> wrong_type(std::string key, const Tag& value) {
    const auto text = storage_text(value);
    if (!text) return unsupported();
    return std::unexpected(CommandError{translated(std::move(key), strings({*text}))});
}

Tag combine(Tag value, const Tag& patch, bool compact) {
    for (std::size_t i = 0; i < patch.keys().size(); ++i) {
        const auto& key = patch.keys()[i];
        const auto& next = patch.items()[i];
        const auto* old = value.find(key);
        if (old && old->type() == TagType::compound && next.type() == TagType::compound)
            value.set(key, storage_order(combine(*old, next, compact), compact, false));
        else value.set(key, storage_order(next, compact));
    }
    return value;
}

struct Mutation {
    const Edit& edit;
    bool modern;
    bool changed{};
    std::string_view missing{};
    std::size_t nodes{StorageValue::max_tags};
    std::size_t bytes{StorageValue::max_bytes};

    // A wildcard can copy one large subtree to many destinations. Charge
    // the entire source before each copy, even if the result later fails.
    bool reserve(const Tag& value) {
        const auto size = value.text().size() + value.array().size();
        if (!nodes || size > bytes) return false;
        --nodes;
        bytes -= size;
        for (const auto& key : value.keys()) {
            if (key.size() > bytes) return false;
            bytes -= key.size();
        }
        return std::ranges::all_of(value.items(), [&](const Tag& child) { return reserve(child); });
    }

    // Primitive array elements have fixed widths. Numeric assignments
    // narrow to that width, unlike a homogeneous list in protocol 769.
    template<class T>
    Result<Tag> edit_array(const Tag& value, const Step* step, Tag (*make)(std::vector<T>)) {
        const auto numeric = [](const Tag& item) -> std::optional<T> {
            if (item.type() >= TagType::byte_ && item.type() <= TagType::long_)
                return static_cast<T>(item.integer());
            if (item.type() != TagType::float_ && item.type() != TagType::double_) return {};
            const auto n = std::floor(item.real());
            if (!std::isfinite(n) || n < -0x1p63 || n >= 0x1p63) return {};
            return static_cast<T>(static_cast<std::int64_t>(n));
        };
        const auto length = value.array().size();
        const auto at = edit.index < 0 ? static_cast<int>(length) + 1 + edit.index : edit.index;
        if (!step && (at < 0 || std::cmp_greater(at, length)))
            return std::unexpected(CommandError{numeric_arguments("commands.data.modify.invalid_index", {at}, modern)});
        std::vector<T> result;
        result.reserve(length);
        for (std::size_t i = 0; i <= length; ++i) {
            if (!step && std::cmp_equal(at, i)) {
                for (const auto& item : edit.values) {
                    if (const auto n = numeric(item)) {
                        if (!reserve(item)) return unsupported();
                        result.push_back(*n);
                        changed = true;
                    }
                }
            }
            if (i == length) break;
            auto n = static_cast<T>(value.array()[i]);
            if (step && selected(*step, Tag{}, i, length)) {
                if (edit.action == Operation::remove) {
                    changed = true;
                    continue;
                }
                if (edit.action != Operation::set) return unsupported();
                if (const auto replacement = numeric(edit.values.back()); replacement && *replacement != n) {
                    n = *replacement;
                    changed = true;
                }
            }
            result.push_back(n);
        }
        return make(std::move(result));
    }

    Result<Tag> array_change(const Tag& value, const Step* step) {
        if (value.type() == TagType::byte_array) return edit_array<std::int8_t>(value, step, Tag::byte_array);
        if (value.type() == TagType::int_array) return edit_array<std::int32_t>(value, step, Tag::int_array);
        return edit_array<std::int64_t>(value, step, Tag::long_array);
    }

    Result<Tag> apply(const Tag& original, bool compact) {
        using enum Operation;
        if (edit.action == set) {
            const auto& last = edit.values.back();
            if (!reserve(last)) return unsupported();
            if (protocol::nbt::canonical(original) == protocol::nbt::canonical(last)) return original;
            changed = true;
            return storage_order(last, !modern);
        }
        if (edit.action == merge) {
            if (original.type() != TagType::compound)
                return wrong_type("commands.data.modify.expected_object", original);
            auto result = original;
            for (const auto& value : edit.values) {
                if (value.type() != TagType::compound)
                    return wrong_type("commands.data.modify.expected_object", value);
                if (!reserve(value)) return unsupported();
                result = combine(std::move(result), value, !modern);
            }
            if (protocol::nbt::canonical(result) == protocol::nbt::canonical(original)) return original;
            changed = true;
            return storage_order(result, compact, false);
        }
        if (edit.action != insert) return unsupported();
        if (array(original)) return array_change(original, nullptr);
        if (original.type() != TagType::list) return wrong_type("commands.data.modify.expected_list", original);
        const auto length = original.items().size();
        const auto at = edit.index < 0 ? static_cast<int>(length) + 1 + edit.index : edit.index;
        if (at < 0 || std::cmp_greater(at, length))
            return std::unexpected(CommandError{numeric_arguments("commands.data.modify.invalid_index", {at}, modern)});
        Values result;
        auto type = length ? original.element() : TagType::end;
        for (std::size_t i = 0; i <= length; ++i) {
            if (std::cmp_equal(i, at)) {
                for (const auto& item : edit.values) {
                    if (!modern && type != TagType::end && type != item.type()) continue;
                    if (!reserve(item)) return unsupported();
                    type = item.type();
                    result.push_back(storage_order(item, !modern));
                    changed = true;
                }
            }
            if (i < length) result.push_back(server::storage_element(original.items()[i]));
        }
        return server::storage_list(std::move(result));
    }

    Result<Tag> visit(const Tag& value, std::span<const Step> path, bool compact = false) {
        if (path.empty()) return apply(value, compact);
        const auto& step = path.front();
        path = path.subspan(1);
        const bool erase = edit.action == Operation::remove;
        if (step.kind == Step::field) {
            if (value.type() != TagType::compound) return value;
            const auto* item = value.find(step.key);
            if (!item && erase) return value;
            if (path.empty() && erase) {
                auto result = Tag::compound();
                for (std::size_t i = 0; i < value.keys().size(); ++i)
                    if (value.keys()[i] != step.key) result.set(value.keys()[i], value.items()[i]);
                changed = true;
                return result;
            }
            const bool list = path.empty() ? edit.action == Operation::insert : path.front().kind != Step::field;
            const auto empty = list ? Tag::list(TagType::end) : Tag::compound();
            auto modified = visit(item ? *item : empty, path, !modern && item);
            if (!modified) return modified;
            if (!item && path.empty() && edit.action == Operation::set) changed = true;
            auto result = value;
            result.set(step.key, std::move(*modified));
            return item ? result : storage_order(result, compact, false);
        }
        if (array(value) && path.empty()) return array_change(value, &step);
        if (value.type() != TagType::list) return value;
        Values result;
        const auto& items = value.items();
        bool matched{};
        for (std::size_t i = 0; i < items.size(); ++i) {
            const auto& child = server::storage_element(items[i]);
            if (!selected(step, child, i, items.size())) {
                result.push_back(child);
                continue;
            }
            matched = true;
            if (path.empty() && erase) {
                changed = true;
                continue;
            }
            if (!modern && path.empty() && edit.action == Operation::set && step.kind != Step::all &&
                child.type() != edit.values.back().type()) {
                result.push_back(child);
                continue;
            }
            auto modified = visit(child, path, !modern);
            if (!modified) return modified;
            result.push_back(std::move(*modified));
        }
        if (!matched && !erase && step.kind != Step::index &&
            (items.empty() || (step.kind == Step::filter && value.element() == TagType::compound))) {
            auto seed = step.kind == Step::filter ? step.pattern : Tag::compound();
            auto created = visit(seed, path);
            if (!created) return created;
            if (modern || result.empty() || result.front().type() == created->type()) {
                result.push_back(std::move(*created));
                changed = true;
            }
        }
        if (!matched && !erase && !path.empty() && step.kind == Step::index) missing = step.prefix;
        return server::storage_list(std::move(result));
    }
};
} // namespace

Result<Values> select(Tag root, std::span<const Step> path) {
    Values selected_values;
    selected_values.push_back(std::move(root));
    for (const auto& step : path) {
        Values next;
        for (const auto& parent : selected_values) {
            if (step.kind == Step::field) {
                if (const auto* value = parent.find(step.key)) next.push_back(*value);
            } else if (parent.type() == TagType::list) {
                const auto& items = parent.items();
                for (std::size_t i = 0; i < items.size(); ++i) {
                    const auto& child = server::storage_element(items[i]);
                    if (selected(step, child, i, items.size())) next.push_back(child);
                }
            } else if (array(parent)) {
                const auto length = parent.array().size();
                for (std::size_t i = 0; i < length; ++i) {
                    if (!selected(step, Tag{}, i, length)) continue;
                    if (next.size() >= StorageValue::max_tags) return unsupported();
                    next.push_back(number(parent, i));
                }
            }
            if (next.size() > StorageValue::max_tags) return unsupported();
        }
        if (next.empty()) return std::unexpected(CommandError{
            translated("arguments.nbtpath.nothing_found", strings({step.prefix}))});
        selected_values = std::move(next);
    }
    return selected_values;
}

Result<StorageAnswer> change(const Tag& root, std::string id, std::span<const Step> path,
                              const Edit& edit, bool modern) {
    if (edit.action != Operation::remove && edit.values.empty()) return unsupported();
    Mutation op{edit, modern};
    auto result = op.visit(root, path);
    if (!result) return std::unexpected(result.error());
    const CommandError failed{op.missing.empty() ? translated("commands.data.merge.failed")
                                                  : translated("arguments.nbtpath.nothing_found", strings({op.missing}))};
    if (*result == root || (!op.changed && root.keys().empty())) return std::unexpected(failed);
    protocol::Writer writer;
    protocol::nbt::write_network(writer, *result);
    auto next = StorageValue::read(writer.bytes());
    if (!next) return unsupported();
    // The older save path makes a compact copy. Keep the active order
    // for later queries in this session while recording the disk order
    // in replay. An imported entry stays byte-identical until modified.
    std::optional<StorageValue> live;
    if (!modern) {
        protocol::Writer copy;
        protocol::nbt::write_network(copy, storage_order(*result, true));
        if (copy.bytes() != writer.bytes()) {
            live = *next;
            next = StorageValue::read(copy.bytes());
            if (!next) return unsupported();
        }
    }

    // A missing list can be created on the way to an out-of-range
    // assignment. An existing storage entry keeps that intermediate
    // list even though the last selector reports no changed element.
    auto reply = Tag::compound();
    if (!op.changed) reply = diagnostic({}, failed, modern).message;
    else {
        reply.set("with", strings({id}));
        reply.set("translate", Tag::string("commands.data.storage.modified"));
    }
    return StorageAnswer{std::move(reply), contracts::CommandStorage{std::move(id), std::move(*next)}, std::move(live)};
}
} // namespace circuit::view::storage
