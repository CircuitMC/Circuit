// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_losses.hpp"
#include <circuit/auth/json.hpp>
#include <cmath>
#include <cstdint>
#include <format>

namespace circuit::server::anvil {
namespace {
using auth::Json;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

constexpr std::size_t longest = 200; // characters of a name in a report line
constexpr int deepest = 32;

void collect(const Json& value, std::string& out, int depth) {
    if (depth > deepest || out.size() > longest) return;
    if (value.kind() == Json::Kind::string) out += value.as_string();
    else if (value.kind() == Json::Kind::array)
        for (const auto& part : value.items()) collect(part, out, depth + 1);
    else if (value.kind() == Json::Kind::object)
        for (const auto* key : {"text", "translate", "extra"})
            for (const auto& [name, part] : value.members())
                if (name == key) collect(part, out, depth + 1);
}
void collect(const Tag& value, std::string& out, int depth) {
    if (depth > deepest || out.size() > longest) return;
    if (value.type() == TagType::string) out += value.text();
    else if (value.type() == TagType::list)
        for (const auto& part : value.items()) collect(part, out, depth + 1);
    else if (value.type() == TagType::compound)
        for (const auto* key : {"", "text", "translate", "extra"})
            if (const auto* part = value.find(key)) collect(*part, out, depth + 1);
}

std::optional<std::string> identity(const Tag* value) {
    if (!value || value->type() != TagType::int_array || value->array().size() != 4) return {};
    const auto part = [&](std::size_t i) { return static_cast<std::uint32_t>(value->array()[i]); };
    return std::format("{:08x}-{:04x}-{:04x}-{:04x}-{:04x}{:08x}", part(0), part(1) >> 16, part(1) & 0xffff,
                       part(2) >> 16, part(2) & 0xffff, part(3));
}
} // namespace

std::string plain_text(const Tag& component) {
    std::string out;
    // A 1.21.4 save holds JSON in a string. Anything else is the text itself.
    if (component.type() == TagType::string)
        if (const auto json = Json::parse(component.text())) collect(*json, out, 0);
    if (out.empty()) collect(component, out, 0);
    // One line of the report, whatever the name holds. Cut between characters.
    if (out.size() > longest) {
        auto end = longest;
        while (end && (static_cast<unsigned char>(out[end]) & 0xc0) == 0x80) --end;
        out.resize(end);
        out += "...";
    }
    for (auto& c : out)
        if (static_cast<unsigned char>(c) < 32 || c == 127) c = ' ';
    return out;
}

std::string subject(const Tag& record) {
    if (record.type() != TagType::compound) return {};
    std::string out;
    const auto* name = record.find("CustomName");
    if (const auto* parts = record.find("components"); !name && parts && parts->type() == TagType::compound)
        name = parts->find("minecraft:custom_name");
    if (name) {
        const auto words = plain_text(*name);
        if (!words.empty()) out = std::format("\"{}\"", words);
    }
    if (const auto owner = identity(record.find("Owner"))) out += (out.empty() ? "owner " : ", owner ") + *owner;
    return out;
}

std::string standing(const Tag& actor) {
    const auto* pos = actor.type() == TagType::compound ? actor.find("Pos") : nullptr;
    if (!pos || pos->type() != TagType::list || pos->element() != TagType::double_ || pos->items().size() != 3) return "an unknown position";
    std::string out;
    for (const auto& n : pos->items()) out += std::format("{}{:.1f}", out.empty() ? "" : " ", n.real());
    return out;
}

} // namespace circuit::server::anvil
