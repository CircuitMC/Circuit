// SPDX-License-Identifier: AGPL-3.0-only
#include "storage_path.hpp"
#include "command_feedback.hpp"
#include "operation_feedback.hpp"
#include "data_command.hpp"
#include "../server/storage_order.hpp"
#include <circuit/contracts/text.hpp>

namespace circuit::view {

gameplay::StorageResult StorageView::restore(const gameplay::CommandStore::Image& image) {
    if (auto result = values_.restore(image); !result) return result;
    restored_.clear();
    follows_ = false;
    for (const auto& entry : image) restored_.insert(entry.id);
    return {};
}

void StorageView::follow(const gameplay::CommandStore& live) {
    values_ = gameplay::CommandStore::over(live);
    restored_.clear();
    follows_ = true;
}

gameplay::StorageResult StorageView::apply(const contracts::CommandStorage& write,
                                           const std::optional<contracts::StorageValue>& live) {
    auto result = live ? values_.apply({write.id, *live}) : values_.apply(write);
    if (result) restored_.erase(write.id);
    return result;
}

std::vector<std::string> StorageView::names() const {
    std::vector<std::string> out;
    for (const auto& entry : values_.image()) out.push_back(entry.id);
    return out;
}

std::optional<protocol::nbt::Tag> StorageView::read(std::string_view id) const {
    const auto value = values_.get(id);
    if (value.empty()) return protocol::nbt::Tag::compound();
    protocol::Reader reader(value.bytes());
    auto tag = protocol::nbt::read_network(reader);
    if (!tag) return {};
    if (follows_ ? !values_.owns(id) : restored_.contains(id)) return server::storage_order(*tag, false);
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

} // namespace

// A compiled command supplies its execution frame's projection. A
// direct command supplies the same projection through its own lookup.
storage::Result<StorageAnswer> storage::evaluate(
    const server::storage_syntax::Instruction& command, bool modern,
    const StorageView& current, std::optional<Tag> input) {
    auto root = open(current, command.id);
    if (!root) return std::unexpected(root.error());
    const Path target{command.target.token, command.target.steps};
    if (command.query) {
        if (target.steps.empty()) return StorageAnswer{storage_data_query(*root, command.id, {}, {}, modern)};
        auto values = select(std::move(*root), target);
        if (!values) return std::unexpected(values.error());
        if (values->size() != 1) return std::unexpected(CommandError{translated("commands.data.get.multiple")});
        return StorageAnswer{storage_data_query(values->front(), command.id, target.text, command.scale, modern)};
    }
    if (!input && command.source && !command.source->id.empty()) input = current.read(command.source->id);
    auto resolved = resolved_edit(command, modern, std::move(input));
    if (!resolved) return std::unexpected(resolved.error());
    return change(*root, command.id, target, *resolved, modern);
}

storage::Result<storage::Edit> storage::resolved_edit(
    const server::storage_syntax::Instruction& command, bool modern, std::optional<Tag> input) {
    if (!command.source) return command.edit;
    const auto& src = *command.source;
    if (!input) return unsupported();
    auto values = select(std::move(*input), {src.path.token, src.path.steps});
    if (!values) return std::unexpected(values.error());
    if (src.string) {
        for (auto& field : *values) {
            auto value = substring(field, src.begin, src.end, modern);
            if (!value) return std::unexpected(value.error());
            field = std::move(*value);
        }
    }
    return Edit{command.edit.action, command.edit.index, std::move(*values)};
}

std::expected<StorageAnswer, command_feedback::CommandError> storage_command(
    std::string_view text, Words words, bool modern, const StorageView& current,
    const StorageLookup& lookup) {
    const auto command = server::storage_syntax::parse(text, words, modern);
    if (!command) {
        const auto& error = command.error();
        if (error.failure) return std::unexpected(command_feedback::command_failure(*error.failure, modern));
        if (error.key.empty()) return storage::unsupported();
        Tag args;
        if (!error.expected.empty()) args = strings({error.detail, error.expected});
        else if (!error.detail.empty()) args = strings({error.detail});
        return std::unexpected(CommandError{translated(std::string(error.key), std::move(args)), error.offset});
    }
    std::optional<Tag> input;
    if (const auto& src = command->source; src && src->id.empty()) {
        if (!lookup) return storage::unsupported();
        const auto field = src->path.steps.empty() ? std::string_view{} : std::string_view(src->path.steps.front().key);
        auto projected = lookup(words.subspan(src->first, src->count), field);
        if (!projected) return std::unexpected(projected.error());
        input = std::move(*projected);
    }
    return storage::evaluate(*command, modern, current, std::move(input));
}
} // namespace circuit::view
