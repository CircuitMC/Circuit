// SPDX-License-Identifier: AGPL-3.0-only
#include "block_argument.hpp"
#include "snbt.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/evidence/trace_format.hpp>
#include <algorithm>

namespace circuit::server {
namespace {
struct Cursor {
    CommandReader& in;

    [[nodiscard]] char next() const { return in.cursor() < in.text().size() ? in.text()[in.cursor()] : '\0'; }
    void blank() { while (next() == ' ') in.skip(1); }
    bool take(char c) {
        if (next() != c) return false;
        in.skip(1);
        return true;
    }
    std::string word() {
        std::string out;
        if (const char quote = next(); quote == '"' || quote == '\'') {
            const auto start = in.cursor();
            in.skip(1);
            while (next() && next() != quote) {
                if (next() == '\\') in.skip(1);
                out += next();
                in.skip(1);
            }
            if (!take(quote)) in.fail("parsing.quote.expected.end", {}, start);
            return out;
        }
        while (word_character(next())) {
            out += next();
            in.skip(1);
        }
        return out;
    }
};
} // namespace

std::optional<BlockArgument> read_block(CommandReader& in, const protocol::ContentTables& tables, const data::DataPacks* packs, bool tags) {
    if (!in.ok()) return {};
    BlockArgument result;
    Cursor at{in};
    const auto start = in.cursor();
    if (at.next() == '#') {
        if (!tags) return in.fail("argument.block.tag.disallowed", {}, start), std::nullopt;
        in.skip(1);
        result.tag = true;
    }
    const auto from = in.cursor();
    while (identifier_character(at.next())) in.skip(1);
    CommandReader name(in.text().substr(from, in.cursor() - from));
    auto id = name.identifier();
    if (!id) return in.fail("argument.id.invalid", {}, from), std::nullopt;
    result.id = std::move(*id);
    if (result.tag) {
        const auto* members = packs ? packs->tag("block", result.id) : nullptr;
        if (!members) return in.fail("arguments.block.tag.unknown", {result.id}, start), std::nullopt;
        result.blocks = *members;
        std::ranges::sort(result.blocks);
    } else {
        if (!tables.block_id(result.id)) return in.fail("argument.block.id.invalid", {result.id}, start), std::nullopt;
        result.blocks.push_back(result.id);
    }
    if (at.take('[')) {
        std::vector<protocol::Property> known;
        if (!result.tag)
            if (const auto state = tables.state_id(result.id, {}))
                if (const auto full = tables.notation(*state))
                    if (auto parts = protocol::parse_notation(*full)) known = std::move(parts->second);
        at.blank();
        while (at.next() && at.next() != ']') {
            const auto key_at = in.cursor();
            auto key = at.word();
            if (!in.ok()) return {};
            const auto named = [&](const protocol::Property& p) { return p.first == key; };
            if (!result.tag && std::ranges::none_of(known, named))
                return in.fail("argument.block.property.unknown", {result.id, key}, key_at), std::nullopt;
            if (std::ranges::any_of(result.properties, named))
                return in.fail("argument.block.property.duplicate", {key, result.id}, key_at), std::nullopt;
            at.blank();
            // A tag has no block to name, and its faults point at the start of the key and of the value.
            if (!at.take('='))
                return in.fail("argument.block.property.novalue", {result.tag ? "minecraft:" : result.id, key},
                               result.tag ? std::optional(key_at) : std::nullopt), std::nullopt;
            at.blank();
            const auto value_at = in.cursor();
            auto value = at.word();
            if (!in.ok()) return {};
            if (!result.tag && !tables.state_id(result.id, {{key, value}}))
                return in.fail("argument.block.property.invalid", {result.id, value, key}, value_at), std::nullopt;
            result.properties.emplace_back(std::move(key), std::move(value));
            at.blank();
            if (result.tag && !at.next()) return in.fail("argument.block.property.unclosed", {}, value_at), std::nullopt;
            if (!at.next() || at.next() == ']') continue;
            if (!at.take(',')) return in.fail("argument.block.property.unclosed"), std::nullopt;
            at.blank();
        }
        if (!at.take(']')) return in.fail("argument.block.property.unclosed"), std::nullopt;
    }
    if (at.next() == '{') {
        auto value = snbt::read(in.text(), in.cursor(), tables.protocol() == 772);
        if (!value) return in.fail(value.error().key, value.error().arguments, value.error().cursor), std::nullopt;
        in.skip(value->end - in.cursor());
        result.data = std::move(value->tag);
    }
    return result;
}
} // namespace circuit::server
