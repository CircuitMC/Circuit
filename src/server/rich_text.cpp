// SPDX-License-Identifier: AGPL-3.0-only
#include "rich_text.hpp"
#include "snbt.hpp"
#include "wire.hpp"
#include <circuit/protocol/nbt_list.hpp>
#include <format>

namespace circuit::server::rich {
using contracts::BossTitle;
using protocol::nbt::TagType;
namespace {
void quote(std::string& out, std::string_view text) {
    out += '"';
    for (const char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    out += '"';
}

void write(std::string& out, const Tag& tag, bool json) {
    const auto array = [&](const char* head, const char* unit) {
        out += json ? "[" : head;
        for (std::size_t i = 0; i < tag.array().size(); ++i) out += std::format("{}{}{}", i ? "," : "", tag.array()[i], json ? "" : unit);
        out += ']';
    };
    switch (tag.type()) {
    case TagType::byte_:
        if (json) out += tag.integer() ? "true" : "false";
        else out += std::format("{}b", tag.integer());
        return;
    case TagType::short_: out += std::format("{}{}", tag.integer(), json ? "" : "s"); return;
    case TagType::int_: out += std::format("{}", tag.integer()); return;
    case TagType::long_: out += std::format("{}{}", tag.integer(), json ? "" : "L"); return;
    case TagType::float_: out += std::format("{}{}", static_cast<float>(tag.real()), json ? "" : "f"); return;
    case TagType::double_: out += std::format("{}{}", tag.real(), json ? "" : "d"); return;
    case TagType::byte_array: return array("[B;", "b");
    case TagType::int_array: return array("[I;", "");
    case TagType::long_array: return array("[L;", "L");
    case TagType::string:
        if (json) out += '"' + json_escape(tag.text()) + '"';
        else quote(out, tag.text());
        return;
    case TagType::list:
        out += '[';
        for (std::size_t i = 0; i < tag.items().size(); ++i) {
            if (i) out += ',';
            write(out, json ? protocol::nbt::list_element(tag.items()[i]) : tag.items()[i], json);
        }
        out += ']';
        return;
    case TagType::compound:
        out += '{';
        for (std::size_t i = 0; i < tag.keys().size(); ++i) {
            if (i) out += ',';
            if (json) out += '"' + json_escape(tag.keys()[i]) + '"';
            else quote(out, tag.keys()[i]);
            out += ':';
            write(out, tag.items()[i], json);
        }
        out += '}';
        return;
    default: return;
    }
}
} // namespace

std::string snbt(const Tag& tag) {
    std::string out;
    write(out, tag, false);
    return out;
}

std::string json(const Tag& tag) {
    std::string out;
    write(out, tag, true);
    return out;
}

std::optional<BossTitle> title(const Tag& tag) {
    BossTitle out{snbt(tag), std::string(BossTitle::whole)};
    if (!out.valid()) return {};
    const auto back = snbt::read(out.text, 0, true);
    if (!back || back->end != out.text.size() || back->tag != tag) return {};
    return out;
}

Tag component(const BossTitle& title) {
    auto read = snbt::read(title.text, 0, true);
    return read ? std::move(read->tag) : Tag::string("");
}
} // namespace circuit::server::rich
