// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/items.hpp>

namespace circuit::test {
namespace {

CIRCUIT_TEST("the server distinguishes empty shulker contents from a failed projection in both item registries") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto loaded = server::load_server_data(bundle, {jar, {}});
        require(loaded && loaded->game && loaded->game->container_of && loaded->game->with_container, "loaded callbacks");
        const auto& game = *loaded->game;
        const auto empty = game.container_of({});
        require(empty && empty->empty(), "ordinary empty box");
        const auto other = bundle.protocol == 769 ? 772 : 769;
        const auto type = protocol::ComponentCodec::for_protocol(other)->type_id("container").value();
        require(!game.container_of(contracts::ComponentPatch::make(other, {}, {type}, {})), "foreign registry rejected");
        std::vector<contracts::ItemStack> slots(28);
        slots.back() = {gameplay::items::stone, 64};
        const auto encoded = game.with_container({}, slots).value();
        const auto back = game.container_of(encoded);
        require(back && *back == slots, "the caller can inspect the complete contents beyond a box of 27 slots");
        slots.back().count = 65;
        const auto over = game.with_container({}, slots);
        require(over && !game.container_of(*over), "a detached item above its own stack limit cannot become an empty box");
    }
}
} // namespace
} // namespace circuit::test
