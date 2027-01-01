// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/entity_data.hpp"
#include "../../src/server/nbt_path.hpp"
#include "../../src/server/snbt.hpp"
#include "../../src/view/data_command.hpp"
#include "command_exchange.hpp"
#include <circuit/evidence/fixture_runner.hpp>
#include <fstream>

// The tags that `summon` and `data merge entity` keep, for every type of entity. The recording froze the world, so a body is
// read here as the command leaves it, before its first tick.
namespace circuit::test::exchange {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

std::string plain(const Tag& line) {
    if (line.type() == TagType::string) return line.text();
    if (line.type() == TagType::list) {
        std::string out;
        for (const auto& item : line.items()) out += plain(item);
        return out;
    }
    if (line.type() != TagType::compound) return {};
    if (const auto* only = line.find("")) return plain(*only);
    std::string out;
    if (const auto* text = line.find("text")) out += text->text();
    if (const auto* rest = line.find("extra")) out += plain(*rest);
    return out;
}

std::string network(const Tag& tag) {
    protocol::Writer out;
    protocol::nbt::write_network(out, tag);
    const auto bytes = std::as_bytes(std::span(out.bytes()));
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

void bodies(const std::string& name, bool modern) {
    const auto data = content(modern);
    if (!data) return;
    const auto& bundle = **contracts::BundleRegistry::select_for_replay(modern ? "java-1.21.8" : "java-1.21.4", contracts::portal_rules);
    const server::Wire wire(bundle.protocol);
    const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
    const server::BlockPalette palette(tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release));
    const auto loader = server::entity_loader(*data);
    const gameplay::EntityOrigin origin{contracts::DimensionId::overworld, 100, [](std::int32_t) { return 0; },
                                        [](entity::Uuid) { return std::optional<bool>{}; }, [](std::int32_t) { return false; }};
    const auto value = [&](std::string_view text, bool mixed = false) {
        auto read = server::snbt::read(text, 0, modern || mixed);
        require(read.has_value(), "recorded value " + std::string(text));
        return std::move(read->tag);
    };
    std::map<std::string, gameplay::Entity, std::less<>> known;
    std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/commands/" + name + ".txt");
    require(bool(file), "missing " + name);
    std::string failures, line, command, stored;
    int compared{}, failed{}, number{};
    bool gap{};
    for (; std::getline(file, line); ++number) {
        if (line.starts_with("> ") || line.starts_with("- ")) {
            command = line.substr(2);
            gap = line.front() == '-';
            continue;
        }
        if (line.starts_with("= ")) stored = line.substr(2);
        if (!line.starts_with("< ") || command.empty() || command.starts_with("tick")) continue;
        const auto words = server::command_words(command);
        const auto tagged = [&](std::string_view selector) -> gameplay::Entity* {
            const auto from = selector.find("tag=") + 4;
            const auto found = known.find(selector.substr(from, selector.find_first_of(",]", from) - from));
            return found == known.end() ? nullptr : &found->second;
        };
        const auto read = [&](const gameplay::Entity& body, std::string_view field) {
            return server::entity_data(body, field, bundle, data->components,
                [&](const gameplay::Entity& e, std::string_view key) { return view::entity_data_source(e, key, bundle, tables, wire, palette); },
                [](contracts::EntityId) { return std::optional<gameplay::Entity>{}; });
        };
        std::string got;
        if (words[0] == "summon") {
            const auto given = words.size() > 5 ? value(std::string_view(command).substr(static_cast<std::size_t>(words[5].data() - command.data())))
                                                : Tag::compound();
            auto made = loader.summon(bundle, {"minecraft:" + std::string(words[1]), {8, -60, 8}, network(given)}, origin);
            if (!made) got = "refused";
            else if (const auto* tags = given.find("Tags"); tags && !tags->items().empty() && !made->empty()) {
                auto& body = known[tags->items().front().text()] = std::move(made->front().body);
                body.id = {7};
                body.uuid = {3, 4};
            }
        } else if (words[0] == "execute") {
            const auto* body = tagged(words[4]);
            const auto root = body ? read(*body, {}) : std::nullopt;
            const auto pattern = value(std::string_view(command).substr(static_cast<std::size_t>(words[5].data() - command.data())));
            const bool holds = root && server::nbt_path::matches(*root, pattern);
            if (holds != stored.starts_with('1')) got = holds ? "matches" : "does not match";
        } else if (words[1] == "merge") {
            auto* body = tagged(words[3]);
            const auto given = value(std::string_view(command).substr(static_cast<std::size_t>(words[4].data() - command.data())));
            auto next = body ? loader.edit(bundle, {{{7}, 3, 4, contracts::DimensionId::overworld}, network(given)}, *body, origin)
                             : std::unexpected(gameplay::OperationFault::missing);
            if (next) *body = std::move(next->body);
            else got = "refused";
        } else if (words[1] == "get") {
            const auto* body = tagged(words[3]);
            const auto root = body ? read(*body, words[4]) : std::nullopt;
            const auto* field = root ? root->find(words[4]) : nullptr;
            // The recorder writes lists of mixed kinds and the empty names of the network form.
            auto said = line.substr(2);
            for (std::size_t from = 0; (from = said.find("{\"\":", from)) != said.npos;) said.replace(from, 4, "{text:");
            const auto official = value(said, true);
            const bool there = stored.starts_with('1');
            std::optional<Tag> wanted;
            if (there) wanted = value(plain(official.find("with")->items().at(1)));
            if (bool(field) != there || (field && protocol::nbt::canonical(*field) != protocol::nbt::canonical(*wanted)))
                got = field ? snbt(*field) : body ? "nothing" : "no body";
        } else continue;
        ++compared;
        if (got.empty() != gap) continue;
        ++failed;
        failures += std::format("\n{}: {}\n  official {}\n  circuit  {}", number, command.substr(0, 90), line.substr(2), gap ? "no longer a gap" : got);
    }
    require(compared && !failed, std::format("{}: {} of {} tags differ{}", name, failed, compared, failures));
}

CIRCUIT_TEST("a summon and a merge keep the tags of every type of entity (1.21.4)") { bodies("talk_bodies-1.21.4", false); }
CIRCUIT_TEST("a summon and a merge keep the tags of every type of entity (1.21.8)") { bodies("talk_bodies-1.21.8", true); }
} // namespace
} // namespace circuit::test::exchange
