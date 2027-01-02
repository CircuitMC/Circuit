// SPDX-License-Identifier: AGPL-3.0-only
// Recordings of packs/registries: what clients are told of a pack's own
// chat types, trims, variants, enchantments, damage types, songs and dialogs.
#include "../../src/server/server_data.hpp"
#include "../view/probe.hpp"
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/nbt.hpp>
#include <cmath>
#include <map>

namespace circuit::test {
namespace {
using auth::Json;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// Numbers without their width, as the recording keeps them.
std::string plain(const Tag& tag) {
    if (tag.type() == TagType::string) return '"' + tag.text() + '"';
    if (tag.type() == TagType::compound) {
        std::map<std::string, std::string> fields;
        for (const auto& key : tag.keys()) fields[key] = plain(*tag.find(key));
        std::string out = "{";
        for (const auto& [key, value] : fields) out += key + ":" + value + ",";
        return out + "}";
    }
    if (tag.type() == TagType::list) {
        std::string out = "[";
        for (const auto& item : tag.items()) out += plain(item) + ",";
        return out + "]";
    }
    const auto number = tag.type() == TagType::float_ || tag.type() == TagType::double_ ? tag.real() : double(tag.integer());
    return std::format("{:.5g}", number);
}
std::string plain(const Json& json) {
    switch (json.kind()) {
    case Json::Kind::string: return '"' + json.as_string() + '"';
    case Json::Kind::number: return std::format("{:.5g}", json.as_number());
    case Json::Kind::boolean: return json.as_bool() ? "1" : "0";
    case Json::Kind::array: {
        std::string out = "[";
        for (const auto& item : json.items()) out += plain(item) + ",";
        return out + "]";
    }
    case Json::Kind::object: {
        std::map<std::string, std::string> fields;
        for (const auto& [key, value] : json.members()) fields[key] = plain(value);
        std::string out = "{";
        for (const auto& [key, value] : fields) out += key + ":" + value + ",";
        return out + "}";
    }
    case Json::Kind::null: break;
    }
    return "null";
}

std::string compare(const server::ServerData& data, bool core, const Json& recorded) {
    std::string errors;
    const auto& packets = core ? data.pack_registries->shared : data.pack_registries->full;
    const auto& registries = recorded.find("registries")->items();
    if (packets.size() != registries.size()) return std::format("{} registries instead of {}", packets.size(), registries.size());
    std::map<std::string, std::vector<std::string>> numbers[2];
    for (std::size_t i = 0; i < packets.size(); ++i) {
        protocol::Reader r(packets[i]);
        const auto& row = registries[i];
        const auto& id = *row.string("id");
        if (r.u8() != 7 || r.string() != id) return "another registry than " + id;
        std::vector<std::string> names, expected;
        for (const auto& name : row.find("names")->items()) expected.push_back(name.as_string());
        numbers[1][id] = expected;
        std::size_t sent = 0;
        const auto& definitions = *row.find("data");
        const auto count = r.varint().value();
        for (int k = 0; k < count; ++k) {
            names.push_back(r.string().value());
            if (!r.boolean().value()) continue;
            ++sent;
            const auto value = protocol::nbt::read_network(r);
            if (!value) return "unreadable definition " + names.back();
            if (const auto* wanted = definitions.find(names.back()); wanted && plain(*value) != plain(*wanted))
                errors += std::format("\n{} {}:\n  {}\n  {} expected", id, names.back(), plain(*value), plain(*wanted));
        }
        numbers[0][id] = names;
        if (sent != static_cast<std::size_t>(row.find("sent")->as_number()))
            errors += std::format("\n{}: {} definitions instead of {}", id, sent, row.find("sent")->as_number());
        // The order is Circuit's own: added entries follow the game's.
        std::ranges::sort(names);
        std::ranges::sort(expected);
        if (names != expected) errors += std::format("\n{}: other entries", id);
    }
    for (const auto& [id, tags] : recorded.find("tags")->members()) {
        const auto own = std::ranges::find(data.tags, id, &server::NumberedTags::registry);
        for (const auto& [name, members] : tags.members()) {
            std::vector<std::string> wanted, found;
            for (const auto& n : members.items()) wanted.push_back(numbers[1][id].at(static_cast<std::size_t>(n.as_number())));
            if (own != data.tags.end())
                for (const auto& [tag, ids] : own->tags)
                    if (tag == name) for (const auto n : ids) found.push_back(numbers[0][id].at(static_cast<std::size_t>(n)));
            if (wanted != found) errors += std::format("\n{} tag {}: {} members instead of {}", id, name, found.size(), wanted.size());
        }
    }
    return errors;
}

CIRCUIT_TEST("packs with their own registry entries configure clients like the official servers") {
    for (const bool modern : {false, true}) {
        const auto* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::find(modern ? "java-1.21.8" : "java-1.21.4");
        const auto data = server::load_server_data(bundle, {jar, {CIRCUIT_SOURCE_DIR "/tests/fixtures/commands/talk_custom/lab"}});
        require(data.has_value(), data ? "" : data.error());
        require(data->pack_registries != nullptr, "prepared definitions");
        replay_probe("packs/registries", modern ? "1.21.8" : "1.21.4", [&](const std::string& scene, const Json& value) {
            return compare(*data, scene == "knows the pack", value);
        });
    }
}
} // namespace
} // namespace circuit::test
