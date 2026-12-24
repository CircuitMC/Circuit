// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/server/item_argument.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("dispenser action broadcasts bottle splashes and target effects once in outlet order") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto camera : {view::ChunkProjection::current, view::ChunkProjection::first_generation}) {
            Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test(),
                   std::numeric_limits<std::size_t>::max(), camera);
            h.join();
            const auto peer = h.network.connect(h.bundle.protocol);
            const auto bob = peer->id();
            h.network.admit({peer, {protocol::Uuid{7, 8}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
            h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
            h.tick();
            const auto block = [&](std::string_view name) {
                const auto id = registry::find_block(h.bundle.schema.content_release, name).value();
                return BlockState::registered(registry::block(id).default_state);
            };
            const auto water = h.wire.components().with_potion({}, 0, {}).value();
            constexpr auto face = Direction::east;
            const auto pos = [](int z) { return BlockPos{3, 3, z}; };
            std::vector<CommandBody> setup, power;
            const auto outlet = [&](int z, ItemStack item, BlockState target) {
                const auto p = pos(z);
                append(setup, {place(p, blocks::dispenser(face)), InsertItem{p, 0, item}});
                if (!target.is_air()) setup.push_back(place(p.relative(face), target));
                power.push_back(place(p.relative(Direction::west), blocks::redstone_block()));
            };
            outlet(1, {items::potion, 1, 0, water}, block("dirt"));
            outlet(3, {items::glowstone, 1}, block("respawn_anchor"));
            outlet(5, {items::honeycomb, 1}, block("copper_block"));
            outlet(7, {items::bucket, 1}, block("powder_snow"));
            outlet(9, {items::powder_snow_bucket, 1}, blocks::air());
            outlet(11, {items::water_bucket, 1}, blocks::air());
            outlet(13, {items::lava_bucket, 1}, blocks::air());
            h.tick(std::move(setup));
            h.tick(std::move(power));
            h.tick();
            h.tick();
            h.selected({});
            std::size_t offset{};
            h.selected(bob, offset, {});
            h.tick();
            const auto ids = std::vector{h.packet("level_event"), h.packet("level_particles"), h.packet("sound")};
            const auto frames = h.selected(ids);
            require(frames == h.selected(bob, offset, ids), "both observers see the same server samples and sound seeds");
            const bool old = h.bundle.protocol == 769;
            std::size_t at{};
            const auto sound = [&](BlockPos p, int holder) {
                const auto prefix = protocol::Writer{}.varint(h.packet("sound")).varint(holder).varint(4)
                    .i32(p.x * 8 + 4).i32(p.y * 8 + 4).i32(p.z * 8 + 4).f32(1).f32(1).take();
                const auto& actual = frames.at(at++);
                require(actual.size() == prefix.size() + 8 && std::equal(prefix.begin(), prefix.end(), actual.begin()),
                        "centered block sound followed by a seed");
            };
            const auto event = [&](int id, BlockPos p, int data = 0) {
                require(frames.at(at++) == h.wire.level_event(id, {p.x, p.y, p.z}, data), "dispenser effect order");
            };
            int count{};
            for (const auto& e : h.engine->trace()) {
                if (e.kind != TraceKind::level_event || e.a != 1000) continue;
                const auto p = e.pos;
                const auto target = p.relative(face);
                require(p == pos(p.z), "dispenser center");
                switch (p.z) {
                case 1:
                    for (int i = 0; i < 5; ++i) {
                        const auto& frame = frames.at(at++);
                        auto r = protocol::open_packet(frame)->fields;
                        require(!r.boolean().value() && !r.boolean().value(), "ordinary particle range");
                        const Vec3 point{r.f64().value(), r.f64().value(), r.f64().value()};
                        require(point.x >= p.x && point.x < p.x + 1 && point.y == p.y + 1 &&
                                point.z >= p.z && point.z < p.z + 1 &&
                                frame == h.wire.particles(server::Wire::Particle::splash, point, {}, 1, 1),
                                "single splash above the dispenser");
                    }
                    sound(p, 184);
                    break;
                case 3: sound(target, old ? 1200 : 1239); break;
                case 5: event(3003, target); break;
                case 7: event(2001, target, old ? 23331 : 23378); break;
                case 9: sound(target, 216); break;
                case 11: sound(target, 212); break;
                case 13: sound(target, 215); break;
                default: throw std::logic_error("unexpected outlet");
                }
                event(1000, p);
                event(2000, p, 5);
                ++count;
            }
            require(count == 7 && at == frames.size(), "each pulse has one effect group");
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            require(h.selected(ids).empty() && h.selected(bob, offset, ids).empty(), "repeated publish has no effects");
        }
    }
}

CIRCUIT_TEST("dispenser action sends the complete release and placed box sound to both viewers") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const bool legacy = bundle.protocol == 769;
        const auto jar = official_jar(legacy ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host h(version, portal_rules, nullptr, 0, false, data, false, 2, false, engine_under_test());
        h.join();
        const auto peer = h.network.connect(bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{7, 8}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();

        const auto item = [&](std::string_view text) {
            return server::item_argument(text, *protocol::ContentTables::for_protocol(bundle.protocol), h.wire.components(),
                                         server::component_context(bundle, data->registries)).value().stack;
        };
        const auto packed = item("yellow_shulker_box[container=[{slot:7,item:{id:diamond,count:9}},{slot:0,item:{id:stone,count:2}}]]");
        const auto silent = item("salmon_bucket[bucket_entity_data={Health:1.5f,NoAI:1b,Silent:1b}]");
        const auto event = h.packet("level_event"), sound = h.packet("sound"), add = h.packet("add_entity");
        const std::vector ids{event, sound, add};
        std::size_t offset{};
        const auto fire = [&](BlockPos p, ItemStack stack, bool blocked = false) {
            constexpr auto face = Direction::east;
            std::vector<CommandBody> setup{place(p, blocks::dispenser(face)), InsertItem{p, 0, stack}};
            const auto dst = p.relative(face);
            if (blocked) setup.push_back(place(dst, blocks::stone()));
            h.tick(std::move(setup));
            h.tick({place(p.relative(Direction::west), blocks::redstone_block())});
            h.tick();
            h.tick();
            h.selected({});
            h.selected(bob, offset, {});
            h.tick();
            const auto frames = h.selected(ids);
            require(frames == h.selected(bob, offset, ids), "the dispenser omits no actor from the audience");
            std::size_t at{};
            const auto hear = [&](int holder, int category, float pitch, bool center) {
                auto packet = protocol::open_packet(frames.at(at++)).value();
                auto& r = packet.fields;
                require(packet.id == sound && r.varint() == holder && r.varint() == category &&
                        r.i32() == dst.x * 8 + 4 && r.i32() == dst.y * 8 + (center ? 4 : 0) &&
                        r.i32() == dst.z * 8 + 4 && r.f32() == 1.f, "sound holder, category and outlet coordinates");
                const auto actual = r.f32().value();
                require(pitch ? actual == pitch : actual >= .8f && actual <= 1.2f, "observed pitch");
            };
            if (!blocked && stack.item == packed.item) hear(legacy ? 1407 : 1448, 4, .8f, true);
            if (stack.item == items::cod_bucket || stack.item == items::salmon_bucket) {
                hear(214, 6, 1.f, true);
                auto packet = protocol::open_packet(frames.at(at++)).value();
                auto& r = packet.fields;
                require(packet.id == add && r.varint().value() > 0 && r.uuid().has_value() &&
                        r.varint() == (stack.item == items::cod_bucket ? 26 : legacy ? 103 : 105),
                        "one matching fish between bucket and ambient cues");
                if (stack.item == items::cod_bucket) hear(legacy ? 328 : 330, 6, 0, false);
            }
            require(frames.at(at++) == h.wire.level_event(blocked ? 1001 : 1000, {p.x, p.y, p.z}, 0) &&
                    frames.at(at++) == h.wire.level_event(2000, {p.x, p.y, p.z}, 5) && at == frames.size(),
                    "one pair at the dispenser after its effects");
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            require(h.selected(ids).empty() && h.selected(bob, offset, ids).empty(), "no repeated machine feedback");
        };
        fire({3, 3, 2}, packed);
        const auto world = h.engine->dump();
        const auto* box = block_entity_at(world, {4, 3, 2});
        require(box && box->slots.at(0) == ItemStack{items::stone, 2} &&
                box->slots.at(7) == ItemStack{items::diamond, 9}, "real nested components become a placed inventory");
        fire({3, 3, 5}, packed, true);
        fire({3, 3, 8}, silent);
        fire({3, 3, 11}, {items::cod_bucket, 1});
    }
}
} // namespace
} // namespace circuit::test::avatar
