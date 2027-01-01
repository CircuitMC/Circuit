// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/recovery.hpp"
#include "avatar_fixture.hpp"
#include <circuit/gameplay/items.hpp>

// The age of every column near a player grows in each tick. That alone is
// no reason to read a column for its clients.
namespace circuit::test::avatar {
namespace {
struct Counted final : view::recovery::Reads {
    using Reads::Reads;
    std::optional<runtime::ColumnSnapshot> column(ChunkKey key) const override {
        ++columns;
        return Reads::column(key);
    }
    mutable int columns{};
};

CIRCUIT_TEST("a client at rest costs no column reads and still sees light at the margin of its view") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        const auto tick = [&](std::vector<CommandBody> extra = {}) {
            const Counted world(*h.engine);
            h.sessions.process(h.network, h.out, world);
            for (auto& body : extra) h.queue.admit(std::move(body)).value();
            h.sessions.prepare_tick(world);
            h.engine->advance(h.queue.drain());
            h.sessions.publish(world, h.out);
            h.out.flush();
            return world.columns;
        };
        const std::vector<int> light{h.packet("light_update")};
        require(tick({SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}}) > 0, "chunks are sent");
        for (int i = 0; i < 40; ++i) tick();
        std::size_t read = 0;
        (void)h.selected(h.id, read, light);
        for (int i = 0; i < 20; ++i) {
            require(tick() == 0, "nothing to look at");
            require(!h.engine->persistence().columns.empty() && h.engine->changes().chunks.empty(), "the columns grow older");
        }
        require(h.selected(h.id, read, light).empty(), "and nothing to send");
        // Beside the last columns of the view, whose light the client cannot work out.
        tick({place({47, 4, 8}, BlockState::registered(gameplay::registry::block(
            gameplay::registry::find_block(h.bundle.schema.content_release, "minecraft:glowstone").value()).default_state))});
        tick();
        const auto lit = h.selected(h.id, read, light);
        require(lit.size() == 3, "light of the last columns");
        require(tick() == 0 && h.selected(h.id, read, light).empty(), "at rest again");
    }
}
} // namespace
} // namespace circuit::test::avatar
