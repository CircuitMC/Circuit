// SPDX-License-Identifier: AGPL-3.0-only
#include "storage_path.hpp"
#include "command_feedback.hpp"
#include "data_command.hpp"

namespace circuit::view::storage {
using namespace command_feedback;

std::unexpected<CommandError> unsupported() {
    return std::unexpected(CommandError{Tag::string("Invalid or unsupported storage operation.")});
}

Result<Path> parse_path(std::string_view token) {
    auto steps = server::nbt_path::parse(token);
    if (!steps || steps->back().prefix != token.size()) return unsupported();
    return Path{token, std::move(*steps)};
}

Result<Values> select(Tag root, const Path& path) {
    auto values = server::nbt_path::select(std::move(root), path.steps);
    if (values) return std::move(*values);
    if (!values.error()) return unsupported();
    return std::unexpected(CommandError{
        translated("arguments.nbtpath.nothing_found", strings({path.text.substr(0, values.error())}))});
}

namespace {
// `kept`: nothing is left of an edit that fails.
Result<StorageAnswer> changed(const Tag& root, std::string id, const Path& path, const Edit& edit, bool modern, bool silent, bool kept) {
    auto outcome = server::storage_edit::apply(root, path.steps, edit, modern);
    if (!outcome) {
        using Fault = server::storage_edit::Fault;
        const auto& fault = outcome.error();
        if (fault.kind == Fault::unsupported) return unsupported();
        if (fault.kind == Fault::invalid_index)
            return std::unexpected(CommandError{numeric_arguments("commands.data.modify.invalid_index", {fault.index}, modern)});
        const auto text = storage_text(fault.actual);
        if (!text) return unsupported();
        const auto key = fault.kind == Fault::expected_list ? "commands.data.modify.expected_list"
                                                          : "commands.data.modify.expected_object";
        return std::unexpected(CommandError{translated(key, strings({*text}))});
    }
    const CommandError failed{outcome->invalid_index
        ? numeric_arguments("commands.data.modify.invalid_index", {*outcome->invalid_index}, modern)
        : !outcome->missing ? translated("commands.data.merge.failed")
        : translated("arguments.nbtpath.nothing_found", strings({path.text.substr(0, outcome->missing)}))};
    if (kept && !outcome->modified) return std::unexpected(failed);
    if (!outcome->write && !outcome->modified) {
        if (silent) return StorageAnswer{Tag::compound()};
        return std::unexpected(failed);
    }
    // A missing list can be created on the way to an out-of-range
    // assignment. An existing storage entry keeps that intermediate
    // list even though the last selector reports no changed element.
    auto reply = Tag::compound();
    if (!outcome->modified) reply = diagnostic({}, failed, modern).message;
    else {
        reply.set("with", strings({id}));
        reply.set("translate", Tag::string("commands.data.storage.modified"));
    }
    StorageAnswer answer{std::move(reply), {}, {}, outcome->modified};
    if (auto& write = outcome->write) {
        answer.write = contracts::CommandStorage{std::move(id), std::move(write->saved)};
        answer.live = std::move(write->live);
    }
    return answer;
}
} // namespace

Result<StorageAnswer> change(const Tag& root, std::string id, const Path& path, const Edit& edit, bool modern, bool silent) {
    return changed(root, std::move(id), path, edit, modern, silent, false);
}

Result<EditedRoot> edited_root(const Tag& root, const Path& path, const Edit& edit, bool modern) {
    auto answer = changed(root, {}, path, edit, modern, false, true);
    if (!answer) return std::unexpected(std::move(answer.error()));
    if (!answer->write) return EditedRoot{root, answer->modified};
    protocol::Reader reader(answer->live ? answer->live->bytes() : answer->write->value.bytes());
    auto next = protocol::nbt::read_network(reader, {.reject_duplicate_keys = true});
    if (!next || reader.remaining()) return unsupported();
    return EditedRoot{std::move(*next), answer->modified};
}
} // namespace circuit::view::storage
