// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/server_data.hpp"

namespace circuit::test {
namespace {

CIRCUIT_TEST("block placement reads only an exact property map from the current component registry") {
    using Patch = contracts::ComponentPatch;
    using Properties = gameplay::GameData::BlockProperties;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto version = bundle.protocol;
        const auto jar = official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto loaded = server::load_server_data(bundle, {jar, {}});
        require(loaded && loaded->game && loaded->game->block_state_of, "loaded state callback");
        const auto& read = loaded->game->block_state_of;
        const auto type = protocol::ComponentCodec::for_protocol(version)->type_id("block_state").value();
        const auto patch = [&](protocol::Bytes bytes) {
            return Patch::make(version, {{type, std::move(bytes)}}, {}, {});
        };
        require(read({}) == Properties{} && read(Patch::make(version, {}, {type}, {})) == Properties{} &&
                read(patch({std::byte{0}})) == Properties{}, "no properties, removed or explicitly empty");
        auto bytes = protocol::Writer{}.varint(2).string("age").string("3").string("waterlogged").string("true").take();
        require(read(patch(bytes)) == Properties{{"age", "3"}, {"waterlogged", "true"}},
                "the callback owns the keys and values after destruction of the patch");
        const int other = version == 769 ? 772 : 769;
        const auto foreign = protocol::ComponentCodec::for_protocol(other)->type_id("block_state").value();
        require(!read(Patch::make(other, {{foreign, bytes}}, {}, {})), "foreign registry");
        bytes.push_back(std::byte{0});
        require(!read(patch(bytes)), "trailing bytes cannot mean an absent property");
        require(!read(patch(protocol::Writer{}.varint(2).string("age").string("1").string("age").string("2").take())),
                "a duplicate would lose information");
        require(!read(patch(protocol::Writer{}.varint(2).string("y").string("1").string("x").string("2").take())),
                "unordered property bytes are not a canonical patch");
    }
}

} // namespace
} // namespace circuit::test
