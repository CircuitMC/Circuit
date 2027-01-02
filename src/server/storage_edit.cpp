// SPDX-License-Identifier: AGPL-3.0-only
#include "storage_edit.hpp"
#include "item_argument.hpp"
#include "storage_order.hpp"
#include <circuit/protocol/nbt_text.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::server::storage_edit {
using contracts::StorageValue;
using protocol::nbt::TagType;

namespace {
using nbt_path::array;
using nbt_path::selected;
template<class T> using Result = std::expected<T, Fault>;

std::unexpected<Fault> unsupported() { return std::unexpected(Fault{}); }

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
    std::int32_t changed{};
    std::optional<std::int32_t> invalid_index{};
    std::size_t missing{};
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
            return std::unexpected(Fault{Fault::invalid_index, at});
        std::vector<T> result;
        result.reserve(length);
        for (std::size_t i = 0; i <= length; ++i) {
            if (!step && std::cmp_equal(at, i)) {
                for (const auto& item : edit.values) {
                    if (const auto n = numeric(item)) {
                        if (!reserve(item)) return unsupported();
                        result.push_back(*n);
                    }
                }
            }
            if (i == length) break;
            auto n = static_cast<T>(value.array()[i]);
            if (step && selected(*step, Tag{}, i, length)) {
                if (edit.action == Operation::remove) {
                    ++changed;
                    continue;
                }
                if (edit.action != Operation::set) return unsupported();
                const auto& source = edit.values.back();
                const auto replacement = numeric(source);
                if (!replacement) {
                    if (source.type() >= TagType::byte_ && source.type() <= TagType::double_) return unsupported();
                    // A wildcard clears the old array before trying to
                    // repopulate it. A rejected element gives count zero.
                    if (step->kind == Step::all) return make({});
                } else {
                    constexpr auto element = sizeof(T) == 1 ? TagType::byte_
                        : sizeof(T) == 4 ? TagType::int_ : TagType::long_;
                    // Compare tags before narrowing to the array width.
                    if (source.type() != element || *replacement != n) ++changed;
                    n = *replacement;
                }
            }
            result.push_back(n);
        }
        if (!step && result.size() != length) ++changed;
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
            ++changed;
            return storage_order(last, !modern);
        }
        if (edit.action == merge) {
            // Recorded: the values are looked at before the place for them.
            for (const auto& value : edit.values)
                if (value.type() != TagType::compound)
                    return std::unexpected(Fault{Fault::expected_object, 0, value});
            if (original.type() != TagType::compound)
                return std::unexpected(Fault{Fault::expected_object, 0, original});
            auto result = original;
            for (const auto& value : edit.values) {
                if (!reserve(value)) return unsupported();
                result = combine(std::move(result), value, !modern);
            }
            if (protocol::nbt::canonical(result) == protocol::nbt::canonical(original)) return original;
            ++changed;
            return storage_order(result, compact, false);
        }
        if (edit.action != insert) return unsupported();
        if (array(original)) return array_change(original, nullptr);
        if (original.type() != TagType::list) return std::unexpected(Fault{Fault::expected_list, 0, original});
        const auto length = original.items().size();
        const auto at = edit.index < 0 ? static_cast<int>(length) + 1 + edit.index : edit.index;
        if (at < 0 || std::cmp_greater(at, length))
            return std::unexpected(Fault{Fault::invalid_index, at});
        Values result;
        auto type = length ? original.element() : TagType::end;
        for (std::size_t i = 0; i <= length; ++i) {
            if (std::cmp_equal(i, at)) {
                for (const auto& item : edit.values) {
                    if (!modern && type != TagType::end && type != item.type()) continue;
                    if (!reserve(item)) return unsupported();
                    type = item.type();
                    result.push_back(storage_order(item, !modern));
                }
            }
            if (i < length) result.push_back(server::storage_element(original.items()[i]));
        }
        // Insert counts destination lists, regardless of the number of
        // values copied into each list.
        if (result.size() != length) ++changed;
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
                ++changed;
                return result;
            }
            const bool list = path.empty() ? edit.action == Operation::insert : path.front().kind != Step::field;
            const auto empty = list ? Tag::list(TagType::end) : Tag::compound();
            const auto prior = changed;
            auto modified = visit(item ? *item : empty, path, !modern && item);
            if (!modified) {
                // A new list already exists when its insertion index is
                // checked. Keep it while reporting the failed command.
                if (item || !path.empty() || modified.error().kind != Fault::invalid_index) return modified;
                invalid_index = modified.error().index;
                modified = empty;
            }
            if (!item && path.empty() && edit.action == Operation::set) changed = prior + 1;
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
                ++changed;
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
            // A predicate at the last step only updates matches. An
            // intermediate predicate can create a matching element even
            // when the remaining path then reports no changes.
            if (step.kind == Step::filter && path.empty() && edit.action == Operation::set) return value;
            const auto prior = changed;
            auto seed = step.kind == Step::filter ? step.pattern : Tag::compound();
            auto created = visit(seed, path);
            if (!created) return created;
            if (modern || result.empty() || result.front().type() == created->type()) {
                result.push_back(std::move(*created));
                if (path.empty() && edit.action == Operation::set) changed = prior + 1;
            }
        }
        if (!matched && !erase && !path.empty() && step.kind == Step::index) missing = step.prefix;
        return server::storage_list(std::move(result));
    }
};
} // namespace

std::expected<Change, Fault> apply(const Tag& root, std::span<const Step> path, const Edit& edit, bool modern) {
    if (edit.action != Operation::remove && edit.values.empty()) return unsupported();
    Mutation op{edit, modern};
    auto result = op.visit(root, path);
    if (!result) return std::unexpected(std::move(result.error()));
    if (op.invalid_index) op.changed = 0;
    if (*result == root || (!op.changed && root.keys().empty()))
        return Change{{}, op.changed, op.missing, op.invalid_index};
    if (!protocol::nbt::encodable(*result)) return unsupported();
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

    return Change{gameplay::NumberWrite{std::move(*next), std::move(live)}, op.changed, op.missing, op.invalid_index};
}

// Command stores truncate, unlike the floor used by data get. Narrow
// byte and short only after the saturated conversion to a signed int.
std::optional<Tag> number(const contracts::StorePath& path, std::int32_t result) {
    using contracts::StoreNumber;
    const auto v = result * path.scale;
    if (!std::isfinite(v)) return {};
    const auto i = std::int32_t(std::clamp(v, double(INT32_MIN), double(INT32_MAX)));
    switch (path.type) {
    case StoreNumber::byte_: return Tag::byte(static_cast<std::int8_t>(i));
    case StoreNumber::short_: return Tag::short_(static_cast<std::int16_t>(i));
    case StoreNumber::int_: return Tag::int_(i);
    case StoreNumber::long_:
        return Tag::long_(v >= 0x1p63 ? INT64_MAX : v <= -0x1p63 ? INT64_MIN : std::int64_t(v));
    case StoreNumber::float_:
        if (std::abs(v) > std::numeric_limits<float>::max()) return {};
        return Tag::float_(static_cast<float>(v));
    case StoreNumber::double_: return Tag::double_(v);
    default: return {};
    }
}

std::optional<gameplay::NumberWrite> assign(const contracts::StorePath& path,
    const StorageValue& current, std::int32_t result, bool modern) {
    if (!path.valid()) return {};
    nbt_path::Path steps;
    if (!path.path.empty()) {
        auto parsed = nbt_path::parse(path.path);
        if (!parsed || parsed->empty() || parsed->back().prefix != path.path.size()) return {};
        steps = std::move(*parsed);
    }
    Edit edit{Operation::set};
    if (path.edit) {
        using Kind = contracts::StoreEdit::Kind;
        switch (path.edit->kind) {
        case Kind::set: break;
        case Kind::merge: edit.action = Operation::merge; break;
        case Kind::insert: edit.action = Operation::insert; edit.index = path.edit->index; break;
        case Kind::remove: edit.action = Operation::remove; break;
        }
        if (edit.action != Operation::remove) {
            protocol::Reader reader(path.edit->literal.bytes());
            auto literal = protocol::nbt::read_network(reader, {.reject_duplicate_keys = true});
            if (!literal || reader.remaining()) return {};
            edit.values.push_back(std::move(*literal));
        }
    } else {
        auto value = number(path, result);
        if (!value) return {};
        edit.values.push_back(std::move(*value));
    }
    auto root = Tag::compound();
    if (!current.empty()) {
        protocol::Reader reader(current.bytes());
        auto decoded = protocol::nbt::read_network(reader);
        if (!decoded || reader.remaining() || decoded->type() != TagType::compound) return {};
        root = storage_order(*decoded, false);
    }
    auto changed = apply(root, steps, edit, modern);
    if (!changed) return {};
    if (!changed->write) return gameplay::NumberWrite{current};
    return std::move(*changed->write);
}
} // namespace circuit::server::storage_edit
