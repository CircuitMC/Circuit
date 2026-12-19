// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/entities.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <map>

namespace circuit::test::avatar {
namespace {
using view::EntityView;

// The two wire releases use the same sheep fields, including the byte
// after the optional baby flag. A newly tracking viewer needs a full image.
Bytes fleece(int protocol, int id, bool full, bool sheared) {
    circuit::protocol::Writer out;
    out.varint(protocol == 769 ? 0x5d : 0x5c).varint(id);
    if (full) out.u8(5).u8(8).u8(1).u8(9).u8(3).f32(8).u8(15).u8(0).u8(1);
    if (!full || sheared) out.u8(17).u8(0).u8(sheared ? 16 : 0);
    return out.u8(255).take();
}

CIRCUIT_TEST("a sheep publishes its fleece once per change and restores the current state for each observer") {
    using enum view::ChunkProjection;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules})
        for (auto projection : {current, first_generation}) {
            Host h(version, rules);
            h.tick({ticket(7, {}, 0)});
            EntityView view(h.bundle, 128, std::numeric_limits<std::size_t>::max(), nullptr, projection);
            const auto join = [&](double x) {
                const auto peer = h.network.connect(h.bundle.protocol);
                net::JoinRequest request;
                request.peer = peer;
                h.network.admit(std::move(request));
                require(view.join(peer, {level, {x, 0, 1.5}, 0, 4}), "join a sheep camera");
                return peer->id();
            };
            std::map<net::ConnId, std::size_t> offsets;
            const auto take = [&](net::ConnId peer) {
                h.out.flush();
                return h.selected(peer, offsets[peer], {h.packet("set_entity_data")});
            };
            const auto a = join(0.5), b = join(2.5), far = join(12.5);
            view.publish(*h.engine, h.out);
            require(view.allocate(b) == 128, "independent observer numbers");
            Entity animal(EntityKind::sheep);
            animal.assign_spawn_id({15});
            animal.uuid = {1, 17};
            animal.position = {2.5, 0, 1.5};
            animal.animal().timers.no_ai = true;
            animal.animal().no_gravity = true;
            const auto publish = [&](bool sheared) {
                animal.animal().sheared = sheared;
                view.announce(level, animal, h.out, false);
            };
            const auto metadata = [&](int id, bool full, bool sheared) {
                return std::vector<Bytes>{fleece(h.bundle.protocol, id, full, sheared)};
            };
            const bool enabled = rules == portal_rules && projection == current;
            const std::vector<Bytes> none;
            publish(false);
            require(take(a) == metadata(128, true, false) && take(b) == metadata(129, true, false),
                    "ordinary white adults have no fleece override");
            publish(true);
            require(take(a) == (enabled ? metadata(128, false, true) : none) &&
                    take(b) == (enabled ? metadata(129, false, true) : none), "each visible sheep gets one update");
            publish(true);
            require(take(a).empty() && take(b).empty(), "an unchanged sheep is silent");
            view.leave(b);
            const auto next = join(2.5);
            view.publish(*h.engine, h.out);
            publish(true);
            require(take(next) == metadata(128, true, enabled) && take(a).empty(), "a new viewer sees the complete image");
            // A synthetic reset exercises the false edge without requiring a grazing rule.
            publish(false);
            require(take(a) == (enabled ? metadata(128, false, false) : none) &&
                    take(next) == (enabled ? metadata(128, false, false) : none), "clear an existing flag explicitly");
            require(take(far).empty() && take(b).empty(), "no leakage to distant or retired viewers");
        }
}

CIRCUIT_TEST("a sheep restored from a checkpoint publishes shorn fleece without replaying the shears") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host start(version, portal_rules);
        start.tick({ticket(7, {}, 1)});
        start.tick({SpawnAnimal{AnimalSpecies::sheep, {0.5, 0, 2.5}}});
        storage::Checkpoint state{version, std::string(portal_rules), 7, start.engine->dump(), {}};
        auto& entities = state.state.level(level).entities;
        require(entities.size() == 1 && entities.front().kind == EntityKind::sheep, "a stationary white sheep");
        entities.front().animal().sheared = true;
        const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(state)).value();
        Host h(version, portal_rules, &saved.state);
        h.join();
        h.tick();
        h.tick();
        const auto packets = h.selected({h.packet("add_entity"), h.packet("set_entity_data"), h.packet("sound_entity")});
        int number = 0;
        for (const auto& bytes : packets) {
            auto packet = protocol::open_packet(bytes).value();
            require(packet.id != h.packet("sound_entity"), "joining does not play an old sound");
            if (packet.id == h.packet("add_entity")) {
                require(!number, "one restored target");
                number = packet.fields.varint().value();
            }
        }
        require(number > 0, "the restored sheep is visible");
        const auto expected = fleece(h.bundle.protocol, number, true, true);
        require(std::ranges::count(packets, expected) == 1, "one complete shorn image");
        require(std::ranges::find(packets, fleece(h.bundle.protocol, number, false, true)) == packets.end(),
                "no stale change after the initial image");
    }
}
} // namespace
} // namespace circuit::test::avatar
