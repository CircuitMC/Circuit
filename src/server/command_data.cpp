// SPDX-License-Identifier: AGPL-3.0-only
#include "command_data.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/protocol/nbt_text.hpp>
#include <algorithm>
#include <stdexcept>

namespace circuit::server {
namespace {
using protocol::nbt::Tag;
using Type = protocol::nbt::TagType;

bool text(const Tag& component, int version) {
    if (!protocol::nbt::encodable(component)) return false;
    if (version == 769) return component.type() == Type::string && auth::Json::parse(component.text()).has_value();
    return component.type() == Type::string || component.type() == Type::compound || component.type() == Type::list;
}

Tag component(const contracts::Blob& blob, int version) {
    protocol::Reader r(blob.bytes());
    auto value = protocol::nbt::read_network(r);
    if (!value || r.remaining() || !text(*value, version)) throw std::invalid_argument("command block text");
    return std::move(*value);
}
} // namespace

contracts::Blob command_text(const Tag& value) {
    protocol::Writer bytes;
    protocol::nbt::write_network(bytes, value);
    return contracts::Blob(bytes.take());
}

Tag command_block_data(const contracts::CommandMemory& m, int version, std::optional<contracts::BlockPos> pos) {
    if ((version != 769 && version != 772) || !m.valid()) throw std::invalid_argument("command block memory");
    auto result = Tag::compound();
    // Only a world saved before the limit below can hold a longer text.
    result.set("Command", Tag::string(std::string(protocol::nbt::encodable_prefix(m.command))));
    result.set("SuccessCount", Tag::int_(m.success));
    result.set("TrackOutput", Tag::boolean(m.track));
    result.set("UpdateLastExecution", Tag::boolean(m.remember));
    if (m.remember && m.last > 0) result.set("LastExecution", Tag::long_(m.last));
    if (!m.name.empty()) result.set("CustomName", component(m.name, version));
    if (m.track && !m.output.empty()) result.set("LastOutput", component(m.output, version));
    result.set("auto", Tag::boolean(m.automatic));
    result.set("powered", Tag::boolean(m.powered));
    result.set("conditionMet", Tag::boolean(m.condition));
    if (pos) {
        result.set("id", Tag::string("minecraft:command_block"));
        result.set("x", Tag::int_(pos->x));
        result.set("y", Tag::int_(pos->y));
        result.set("z", Tag::int_(pos->z));
        if (version == 772) result.set("components", Tag::compound());
    }
    return result;
}

std::optional<contracts::CommandMemory> read_command_data(const Tag& src, int version, bool placing, bool chain) {
    if ((version != 769 && version != 772) || src.type() != Type::compound) return {};
    static constexpr std::string_view fields[]{
        "id","x","y","z","keepPacked","components","Command","SuccessCount","CustomName","TrackOutput",
        "UpdateLastExecution","LastOutput","LastExecution","auto","powered","conditionMet"
    };
    for (const auto& key : src.keys()) if (std::ranges::find(fields, key) == std::end(fields)) return {};
    const auto* id = src.find("id");
    if ((!id && !placing) || (id && (id->type() != Type::string || id->text() != "minecraft:command_block"))) return {};
    if (const auto* tags = src.find("components"); tags && (tags->type() != Type::compound || !tags->keys().empty())) return {};
    if (const auto* packed = src.find("keepPacked"); packed && (packed->type() != Type::byte_ || packed->integer())) return {};
    contracts::CommandMemory m;
    m.automatic = placing && chain;
    const auto flag = [&](std::string_view key, bool& target) {
        const auto* value = src.find(key);
        if (!value) return true;
        if (value->type() != Type::byte_ || (value->integer() != 0 && value->integer() != 1)) return false;
        target = value->integer() != 0;
        return true;
    };
    if (!flag("auto", m.automatic) || !flag("powered", m.powered) || !flag("conditionMet", m.condition) ||
        !flag("TrackOutput", m.track) || !flag("UpdateLastExecution", m.remember)) return {};
    if (const auto* cmd = src.find("Command")) {
        if (cmd->type() != Type::string) return {};
        m.command = cmd->text();
    }
    if (const auto* count = src.find("SuccessCount")) {
        if (count->type() != Type::int_) return {};
        m.success = static_cast<std::int32_t>(count->integer());
    }
    if (const auto* last = src.find("LastExecution"); m.remember && last) {
        if (last->type() != Type::long_) return {};
        m.last = last->integer();
    }
    if (const auto* name = src.find("CustomName")) {
        if (!text(*name, version)) return {};
        m.name = command_text(*name);
    }
    if (const auto* line = src.find("LastOutput"); m.track && line) {
        if (!text(*line, version)) return {};
        m.output = command_text(*line);
    }
    if (!m.valid() || !protocol::nbt::encodable(m.command)) return {};
    return m;
}
std::optional<contracts::CommandMemory> changed_command_data(const Tag& root, int version) {
    if (root.type() != Type::compound) return {};
    auto normalized = Tag::compound();
    normalized.set("id", Tag::string("minecraft:command_block"));
    for (auto key : {"auto", "powered", "conditionMet", "TrackOutput", "UpdateLastExecution"}) {
        const auto* value = root.find(key);
        if (!value) continue;
        if (value->type() < Type::byte_ || value->type() > Type::long_) return {};
        normalized.set(key, Tag::boolean(static_cast<std::uint8_t>(value->integer()) != 0));
    }
    for (auto key : {"Command", "CustomName", "LastOutput", "components"})
        if (const auto* value = root.find(key)) normalized.set(key, *value);
    for (auto key : {std::string_view{"SuccessCount"}, std::string_view{"LastExecution"}}) {
        const auto* value = root.find(key);
        if (!value) continue;
        if (value->type() < Type::byte_ || value->type() > Type::long_) return {};
        normalized.set(std::string(key), key == "SuccessCount" ? Tag::int_(static_cast<std::int32_t>(value->integer()))
                                                               : Tag::long_(value->integer()));
    }
    return read_command_data(normalized, version);
}

} // namespace circuit::server
