// SPDX-License-Identifier: AGPL-3.0-only
#include "dialog_pack.hpp"
#include "item_argument.hpp"
#include "registry_projection.hpp"
#include "wire.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/protocol/framing.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>
#include <set>

namespace circuit::server::dialog {
namespace {
constexpr std::string_view key = "minecraft:dialog";
using auth::Json;
using protocol::nbt::TagType;
constexpr auto max_source = protocol::FrameLimits{}.max_uncompressed;
constexpr auto max_packet = protocol::FrameLimits{}.max_frame / 2;

Tag json_value(const Json& value, std::size_t& remaining) {
    if (!remaining) throw Failure{"Too many values"};
    --remaining;
    switch (value.kind()) {
    case Json::Kind::boolean: return Tag::boolean(value.as_bool());
    case Json::Kind::string:
        if (protocol::nbt::to_modified_utf8(value.as_string()).size() > 65535) throw Failure{"String too long"};
        return Tag::string(value.as_string());
    case Json::Kind::number: {
        const auto n = value.as_number();
        if (!std::isfinite(n)) throw Failure{"Non-finite number"};
        if (std::trunc(n) == n && n >= INT32_MIN && n <= INT32_MAX) return Tag::int_(static_cast<std::int32_t>(n));
        if (std::trunc(n) == n && n >= -0x1p63 && n < 0x1p63) return Tag::long_(static_cast<std::int64_t>(n));
        return Tag::double_(n);
    }
    case Json::Kind::array: {
        std::vector<Tag> items;
        for (const auto& item : value.items()) items.push_back(json_value(item, remaining));
        return storage_list(std::move(items));
    }
    case Json::Kind::object: {
        if (value.members().size() > 1024) throw Failure{"Too many object members"};
        auto result = Tag::compound();
        std::set<std::string_view> keys;
        for (const auto& [name, member] : value.members()) {
            if (!keys.insert(name).second) throw Failure{"Duplicate field: " + name};
            if (protocol::nbt::to_modified_utf8(name).size() > 65535) throw Failure{"Field name too long"};
            if (member.kind() != Json::Kind::null) result.set(name, json_value(member, remaining));
        }
        return result;
    }
    case Json::Kind::null: break;
    }
    throw Failure{"Expected a value"};
}

std::expected<Tag, std::string> project(const Registry& registry, std::string_view source, std::size_t& budget) {
    auto parsed = Json::parse(source);
    if (!parsed) return std::unexpected(parsed.error());
    try {
        auto out = definition(registry, json_value(*parsed, budget));
        if (!out) return std::unexpected(std::move(out.error().reason));
        return std::move(*out);
    } catch (const Failure& failure) {
        return std::unexpected(failure.reason);
    }
}
} // namespace

std::expected<void, std::string> Pack::compile(const data::DataPacks& packs, const Registry& registry) {
    fingerprint = packs.fingerprint();
    for (const auto& tags : registry.tags)
        if (tags.registry == key) group = tags;
    const auto* source = packs.resources("dialog");
    if (!source || names.size() != source->size() || core.size() != names.size())
        return std::unexpected("incomplete dialog registry");
    RegistryData data{key, {}};
    std::vector<std::pair<std::string_view, std::optional<protocol::nbt::Tag>>> known;
    std::size_t input = 0, nodes = 1u << 16;
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto& name = names[i];
        const auto& json = source->at(name);
        if (json.size() > max_source - input) return std::unexpected("dialog source budget exceeded");
        input += json.size();
        // Core definitions retain their observed encoding even when a pack
        // filters out an optional menu tag. Extensions resolve all references.
        auto tag = core[i] ? project_registry_entry(772, key, name, json) : project(registry, json, nodes);
        if (!tag) return std::unexpected(std::format("{}: {}: {}", key, name, tag.error()));
        known.emplace_back(name, core[i] ? std::nullopt : std::optional(*tag));
        data.entries.emplace_back(name, std::move(*tag));
    }
    try {
        const Wire wire(772);
        packet = wire.registry_data(key, data.entries);
        shared = wire.registry_data(key, known);
        if (packet.size() > max_packet || (group && wire.update_tags({*group}).size() > max_packet))
            return std::unexpected("dialog configuration budget exceeded");
    } catch (const std::length_error& error) {
        return std::unexpected(std::format("{}: {}", key, error.what()));
    }
    return {};
}

bool Pack::matches(std::string_view source, const Registry& registry) const {
    const auto entries = std::ranges::find(registry.entries, key, &RegistryEntries::registry);
    if (fingerprint != source || packet.empty() || entries == registry.entries.end() ||
        !std::ranges::equal(names, entries->entries)) return false;
    const auto tags = std::ranges::find(registry.tags, key, &NumberedTags::registry);
    return tags == registry.tags.end() ? !group : (group && group->tags == tags->tags);
}
} // namespace circuit::server::dialog
