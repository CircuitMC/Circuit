// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "avatar_fixture.hpp"
#include <circuit/gameplay/rng.hpp>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <map>
#include <string>
#include <vector>

// No packet of a joined player may end the world loop. Everything here goes
// through the same calls as the server's loop, and an exception that leaves
// them would have stopped the server.
namespace circuit::test {
namespace {
using namespace avatar;
constexpr const char* releases[]{"java-1.21.4", "java-1.21.8"};

// A custom_data component of about `bytes` bytes that does not compress.
ComponentPatch bulky(std::int32_t protocol, std::size_t bytes, std::uint64_t seed = 1) {
    const auto& codec = *protocol::ComponentCodec::for_protocol(protocol);
    gameplay::Rng random(seed);
    protocol::Writer w;
    const auto count = static_cast<std::int32_t>(bytes / 8);
    w.u8(10).u8(12).u16(1).u8('x').i32(count);
    for (std::int32_t i = 0; i < count; ++i) w.i64(static_cast<std::int64_t>(random.next()));
    w.u8(0);
    return ComponentPatch::make(protocol, {{codec.type_id("custom_data").value(), w.take()}}, {}, {});
}

Bytes creative(const Host& h, int slot, std::uint16_t kind, const ComponentPatch& patch) {
    auto w = h.play("set_creative_mode_slot");
    w.i16(static_cast<std::int16_t>(slot)).varint(1).varint(h.item(kind)).varint(1).varint(0);
    const auto& added = patch.added()[0];
    w.varint(added.type);
    if (h.bundle.protocol >= 770) w.varint(static_cast<std::int32_t>(added.value.size()));
    return w.raw(added.value).take();
}

Bytes use_on(const Host& h, BlockPos at, int sequence) {
    return h.play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(1).f32(.5f).f32(.5f).f32(.5f)
        .boolean(false).boolean(false).varint(sequence).take();
}

// The stacks a client holds in one window after the packets it received.
struct Shown {
    std::map<int, server::WireStack> slots;
    std::size_t largest{};
    void read(const Host& h, const std::vector<Bytes>& packets, int window) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        const auto* tables = protocol::ContentTables::for_protocol(h.bundle.protocol);
        const protocol::ComponentContext ctx{.items = static_cast<std::uint32_t>(tables->item_count()),
                                             .blocks = static_cast<std::uint32_t>(tables->block_count())};
        for (const auto& bytes : packets) {
            largest = std::max(largest, bytes.size());
            auto packet = protocol::open_packet(bytes).value();
            auto& r = packet.fields;
            const auto stack = [&] {
                server::WireStack s;
                s.count = r.varint().value();
                if (!s.count) return s;
                s.item = r.varint().value();
                auto patch = codec.read(r, ctx).value();
                s.damage = patch.damage.value_or(0);
                s.components = std::move(patch.rest);
                return s;
            };
            if (r.varint() != window) continue;
            (void)r.varint();
            if (packet.id == h.packet("container_set_content")) {
                const auto n = r.varint().value();
                for (int i = 0; i < n; ++i) slots[i] = stack();
            } else {
                const auto slot = r.i16().value();
                slots[slot] = stack();
            }
        }
    }
};

// Recorded with join/inputs, "beacon effect 999".
CIRCUIT_TEST("a beacon packet with an unknown effect ends the connection") {
    for (auto version : releases) for (int effect : {-1, 40, 1000, INT32_MAX, INT32_MIN}) {
        Host h(version, portal_rules, nullptr, 1);
        h.join();
        h.tick({SetGameRule{"randomTickSpeed", 0}});
        constexpr BlockPos at{1, 0, 0};
        h.tick({place(at, blocks::beacon())});
        h.input(use_on(h, at, 1));
        h.tick();
        require(h.selected({h.packet("open_screen")}).size() == 1, "the beacon's menu is open");
        h.input(h.play("set_beacon").boolean(false).boolean(false).take());
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.size() == 1, "a valid choice reaches the rules");
        h.tick();
        const auto second = effect % 2 == 0;
        auto wrong = h.play("set_beacon");
        if (second) wrong.boolean(false);
        wrong.boolean(true).varint(effect);
        if (!second) wrong.boolean(false);
        h.input(wrong.take());
        h.tick();
        require(h.network.delivered(h.id).kicked && !h.sessions.find(h.id), "the player leaves and the server goes on");
    }
}

CIRCUIT_TEST("creative components too large to log are refused before admission") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 1);
        h.join();
        h.tick();
        constexpr std::size_t limit = 1u << 20;
        const auto fits = bulky(h.bundle.protocol, limit - 64), over = bulky(h.bundle.protocol, limit + 8);
        require(fits.value_bytes() <= limit && over.value_bytes() > limit, "either side of the record limit");
        h.input(creative(h, 36, items::stone, over));
        h.input(creative(h, 37, items::stone, fits));
        h.sessions.process(h.network, h.out, *h.engine);
        h.sessions.prepare_tick(*h.engine);
        const TickInput input{h.engine->time() + 1, h.queue.drain()};
        require(contracts::encode_tick_input(input, ReplayLimits{}).has_value(), "every admitted command can be logged");
        h.engine->advance(input.commands);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto slots = h.engine->player(player)->slots;
        require(slots[36].empty() && slots[37].components == fits, "only the smaller stack was placed");
        require(!h.network.delivered(h.id).kicked, "the client is corrected and stays");
    }
}

CIRCUIT_TEST("components that are costly to decode are limited per turn") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 1);
        h.join();
        h.tick();
        const auto& codec = *protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        const auto tags = [&](int count) {
            protocol::Writer w;
            // A list of empty compounds: one byte and one tag each.
            w.u8(10).u8(9).u16(1).u8('x').u8(10).i32(count);
            for (int i = 0; i <= count; ++i) w.u8(0);
            return ComponentPatch::make(h.bundle.protocol, {{codec.type_id("custom_data").value(), w.take()}}, {}, {});
        };
        const auto rich = tags(50'000);
        for (int i = 0; i < 4; ++i) h.input(creative(h, 36 + i, items::stone, rich));
        h.input(creative(h, 40, items::stone, tags(1'000'000)));
        h.give(41, items::stone);
        h.tick();
        const auto slots = h.engine->player(player)->slots;
        require(slots[36].components == rich && slots[37].components == rich, "ordinary use fits into the allowance");
        require(slots[38].empty() && slots[39].empty() && slots[40].empty(), "the rest is refused");
        require(slots[41].item == items::stone, "plain items need no allowance");
        h.input(creative(h, 38, items::stone, rich));
        h.tick();
        require(h.engine->player(player)->slots[38].components == rich && h.sessions.find(h.id),
                "the next turn has a new allowance");
    }
}

CIRCUIT_TEST("the names of a compound count towards the decoding limit of a turn") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 1);
        h.join();
        h.tick();
        const auto& codec = *protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        const auto type = codec.type_id("custom_data").value();
        // Names are allocated, compared and sorted: each costs more than a tag.
        protocol::Writer w;
        w.u8(10);
        for (int i = 0; i < 30'000; ++i) {
            const auto key = std::format("{:05}", i);
            w.u8(1).u16(static_cast<std::uint16_t>(key.size())).raw(protocol::as_bytes(key)).u8(1);
        }
        w.u8(0);
        const auto named = ComponentPatch::make(h.bundle.protocol, {{type, w.take()}}, {}, {});
        for (int i = 0; i < 4; ++i) h.input(creative(h, 36 + i, items::stone, named));
        h.tick();
        const auto slots = h.engine->player(player)->slots;
        require(slots[36].components == named, "one large compound fits into the allowance");
        require(slots[37].empty() && slots[38].empty() && slots[39].empty(), "the rest is refused");
        h.input(creative(h, 37, items::stone, named));
        h.tick();
        require(h.engine->player(player)->slots[37].components == named && h.sessions.find(h.id),
                "the next turn has a new allowance");
    }
}

CIRCUIT_TEST("the component bytes decoded in a turn are limited across connections") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 1, false, {}, false, 3);
        h.join();
        std::vector<net::ConnId> peers{h.id};
        for (std::uint64_t i = 0; i < 2; ++i) {
            const auto peer = h.network.connect(h.bundle.protocol);
            h.network.admit({peer, {protocol::Uuid{2, 6 + i}.text(), std::format("Bob{}", i), false, {}}, "en_us", 2, 127, 1});
            h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
            peers.push_back(peer->id());
        }
        h.tick();
        const auto large = bulky(h.bundle.protocol, (1u << 20) - 64);
        for (const auto peer : peers)
            for (int i = 0; i < 8; ++i) h.network.receive(peer, creative(h, 36 + i, items::stone, large));
        h.tick();
        const auto held = [&] {
            std::size_t n = 0;
            for (const auto key : {player, PlayerKey{2, 6}, PlayerKey{2, 7}})
                for (int i = 36; i < 44; ++i) n += h.engine->player(key)->slots[static_cast<std::size_t>(i)].components == large;
            return n;
        };
        require(held() == 16, std::format("16 MiB are decoded, not {}", held()));
        for (const auto peer : peers) require(h.sessions.find(peer), "every player stays");
        for (int i = 0; i < 8; ++i) h.network.receive(peers.back(), creative(h, 36 + i, items::stone, large));
        h.tick();
        require(held() == 24, "the next turn has a new allowance");
    }
}

CIRCUIT_TEST("an inventory larger than one frame is delivered in parts") {
    for (auto version : releases) {
        for (bool window : {false, true}) {
            Host h(version, portal_rules);
            h.join();
            h.tick();
            constexpr BlockPos at{1, 0, 0};
            const auto protocol = h.bundle.protocol;
            std::vector<CommandBody> fill{SetGameRule{"randomTickSpeed", 0}};
            if (window) fill.push_back(place(at, blocks::chest()));
            std::map<int, ComponentPatch> expected;
            for (int i = 0; i < 6; ++i) {
                const auto patch = bulky(protocol, 900'000, static_cast<std::uint64_t>(i) + 1);
                if (window) fill.push_back(InsertItem{at, static_cast<std::uint8_t>(4 * i), {items::stone, 1, 0, patch}, true});
                else fill.push_back(SetPlayerSlot{player, static_cast<std::uint8_t>(9 + 6 * i), {items::stone, 1, 0, patch}});
                expected[window ? 4 * i : 9 + 6 * i] = patch;
            }
            h.tick(std::move(fill));
            const std::vector<int> kinds{h.packet("container_set_content"), h.packet("container_set_slot")};
            if (window) h.input(use_on(h, at, 1));
            else h.input(h.play("container_click").varint(0).varint(0).i16(500).i8(0).varint(0).varint(0)
                             .varint(0).take()); // an impossible slot: everything is sent again
            Shown shown;
            const int number = window ? 1 : 0;
            const auto complete = [&] {
                return std::ranges::all_of(expected, [&](const auto& e) {
                    return shown.slots.contains(e.first) && shown.slots.at(e.first).components == e.second;
                });
            };
            int ticks = 0;
            // 5.4 MB at 64 KiB a turn, after the first MiB.
            for (; ticks < 100 && !(ticks && complete()); ++ticks) {
                h.tick();
                const auto packets = h.selected(kinds);
                std::size_t bytes{};
                for (const auto& p : packets) bytes += p.size();
                require(bytes < 3u << 20, "one turn sends a bounded amount");
                shown.read(h, packets, number);
            }
            require(complete() && shown.largest < protocol::FrameLimits{}.max_frame, "every stack arrives");
            h.tick();
            require(h.selected(kinds).empty(), "and is not repeated");
        }
    }
}

CIRCUIT_TEST("large stacks that are asked for again and again are sent at a steady rate") {
    for (auto version : releases) {
        Host h(version, portal_rules);
        h.join();
        h.tick();
        const auto large = bulky(h.bundle.protocol, 900'000);
        h.tick({SetPlayerSlot{player, 20, {items::stone, 1, 0, large}}});
        const std::vector<int> kinds{h.packet("container_set_content"), h.packet("container_set_slot")};
        Shown shown;
        std::size_t bytes{};
        const auto turn = [&] {
            h.tick();
            const auto packets = h.selected(kinds);
            for (const auto& p : packets) bytes += p.size();
            shown.read(h, packets, 0);
        };
        for (int i = 0; i < 60; ++i) {
            // An impossible slot: everything is sent again.
            h.input(h.play("container_click").varint(0).varint(0).i16(500).i8(0).varint(0).varint(0).varint(0).take());
            turn();
        }
        require(bytes < (1u << 20) + 60 * (64u << 10) + 900'000, std::format("{} bytes in 60 turns", bytes));
        for (int i = 0; i < 20; ++i) turn();
        require(shown.slots.at(20).components == large, "the stack still arrives");
        bytes = 0;
        for (int i = 0; i < 20; ++i) turn();
        require(!bytes && h.sessions.find(h.id), "and is not repeated");
    }
}

CIRCUIT_TEST("entities with large items appear at a steady rate and others at once") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 1);
        h.join();
        h.tick();
        const auto drop = [&](int i, ComponentPatch patch) -> CommandBody {
            return SpawnItem{{2. + i % 14, 1., 2. + i / 14}, {}, {items::stone, 1, 0, std::move(patch)}, 32767, 0};
        };
        const auto data = h.packet("set_entity_data"), birth = h.packet("add_entity");
        struct Seen { std::size_t bytes{}, births{}; };
        const auto seen = [&](net::ConnId id, std::size_t& read) {
            Seen sum;
            for (const auto& p : h.selected(id, read, {data, birth})) {
                if (protocol::open_packet(p)->id == birth) ++sum.births;
                else sum.bytes += p.size();
            }
            return sum;
        };
        constexpr std::size_t large = 60'000, room = 4u << 20, refill = 64u << 10;
        std::vector<CommandBody> heap;
        for (int i = 0; i < 120; ++i) heap.push_back(drop(i, bulky(h.bundle.protocol, large, static_cast<std::uint64_t>(i) + 1)));
        h.tick(std::move(heap));
        auto sum = seen(h.id, h.read);
        require(sum.births > 60 && sum.births < 120 && sum.bytes < 2 * room + refill,
                std::format("{} births, {} bytes at once", sum.births, sum.bytes));
        auto births = sum.births;
        h.tick({drop(125, {})});
        sum = seen(h.id, h.read);
        require(sum.births >= 1 && sum.births <= 3 && sum.bytes < 4 * refill, "a plain item does not wait");
        births += sum.births;
        // A player who comes near has room of their own.
        const auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        std::size_t read{}, bytes{}, others{};
        int turns = 0;
        constexpr std::size_t all = 121 + 1; // and the other player
        for (; turns < 80 && (births < all || others < all); ++turns) {
            h.tick();
            births += seen(h.id, h.read).births;
            const auto now = seen(peer->id(), read);
            others += now.births;
            bytes += now.bytes;
            require(bytes < room + (static_cast<std::size_t>(turns) + 1) * refill + large + (64u << 10),
                    std::format("{} bytes in {} turns", bytes, turns + 1));
        }
        require(births == all && others == all, std::format("each one appears: {} and {}", births, others));
        require(h.sessions.find(h.id) && h.sessions.find(peer->id()), "both stay");
    }
}

CIRCUIT_TEST("a frame or a display shows a stack with very large data as the plain item") {
    for (auto version : releases) {
        const Host h(version, portal_rules);
        const auto patch = bulky(h.bundle.protocol, 900'000);
        const server::WireStack stack{h.item(items::stone), 1, 0, patch};
        require(h.wire.wall_metadata(5, {}, false, false, {}, {}, stack, {}).size() < 100, "a frame");
        Exhibit shown;
        shown.item = {items::stone, 1, 0, patch};
        require(h.wire.exhibit_metadata(5, ExhibitType::item, shown, stack, 0).size() < 100, "a display");
    }
}

CIRCUIT_TEST("reading the components of a used item again counts towards the limit of a turn") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 0);
        h.join();
        h.tick();
        const auto protocol = h.bundle.protocol;
        const auto thrown = [&] { return 16 - h.engine->player(player)->slots[36].count; };
        const auto hold = [&](std::size_t bytes) {
            h.tick({SetPlayerSlot{player, 36, {items::snowball, 16, 0, bytes ? bulky(protocol, bytes) : ComponentPatch{}}}});
            h.tick();
        };
        const auto use = [&](int times) {
            for (int i = 0; i < times; ++i) h.input(h.play("use_item").varint(0).varint(i).f32(90).f32(0).take());
            h.tick();
        };
        for (const std::size_t bytes : {std::size_t{0}, std::size_t{1000}, std::size_t{16'000}}) {
            hold(bytes);
            use(12);
            require(thrown() == 12, std::format("{} bytes, {} uses", bytes, thrown()));
        }
        hold(900'000);
        const auto acknowledgements = h.packet("block_changed_ack");
        (void)h.selected({acknowledgements});
        use(12);
        require(thrown() == 1, std::format("the largest stacks once per turn, not {}", thrown()));
        require(!h.selected({acknowledgements}).empty(), "the others are answered");
        use(12);
        require(thrown() == 2 && h.sessions.find(h.id), "and once more in the next turn");
    }
}

CIRCUIT_TEST("names typed for an item with large components count towards the limit of a turn") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 0);
        h.join();
        h.tick();
        constexpr BlockPos at{1, 0, 0};
        h.tick({place(at, BlockState::registered(registry::block(
            registry::find_block(h.bundle.schema.content_release, "anvil").value()).default_state))});
        h.input(use_on(h, at, 1));
        h.tick();
        const auto type = [&](char letter) {
            std::string name;
            for (int i = 0; i < 20; ++i) h.input(h.play("rename_item").string(name += letter).take());
            h.tick();
            return h.engine->player(player)->anvil_name;
        };
        require(type('a') == std::string(20, 'a'), "a plain item takes every letter");
        const auto large = bulky(h.bundle.protocol, 900'000);
        h.tick({SetPlayerSlot{player, 36, {items::stone, 1, 0, large}}});
        // A quick move puts it into the anvil.
        h.input(h.play("container_click").varint(1).varint(0).i16(30).i8(0).varint(1).varint(0).varint(0).take());
        h.tick();
        require(h.engine->player(player)->anvil[0].components == large, "in the anvil");
        require(type('b') == "b" && type('c') == "c", "one letter per turn");
        require(h.sessions.find(h.id) && !h.network.delivered(h.id).kicked, "the player stays connected");
    }
}

CIRCUIT_TEST("equipment and dropped items with large components stay within a frame for observers") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 1);
        h.join();
        h.tick();
        const auto observer = h.network.connect(h.bundle.protocol);
        const auto peer = observer->id();
        h.network.admit({observer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer, h.play("accept_teleportation").varint(1).take());
        h.tick();
        std::vector<CommandBody> worn;
        std::uint64_t seed = 1;
        for (auto [slot, item] : {std::pair{36, "stone"}, {45, "stone"}, {5, "diamond_helmet"}, {6, "diamond_chestplate"},
                                  {7, "diamond_leggings"}, {8, "diamond_boots"}})
            worn.push_back(SetPlayerSlot{player, static_cast<std::uint8_t>(slot),
                {items::by_name(std::string("minecraft:") + item).value(), 1, 0, bulky(h.bundle.protocol, 700'000, seed++)}});
        worn.push_back(SpawnItem{{2, 0, 2}, {}, {items::stone, 1, 0, bulky(h.bundle.protocol, 900'000)}, 100});
        h.tick(std::move(worn));
        h.tick();
        std::size_t read{};
        const auto equipment = h.selected(peer, read, {h.packet("set_equipment")});
        require(!equipment.empty(), "the observer sees the equipment");
        for (const auto& p : equipment) require(p.size() < 512u << 10, "without the bulk of its components");
    }
}

CIRCUIT_TEST("a full command queue closes or ignores its connections and keeps the world loop") {
    for (auto version : releases) {
        for (std::size_t capacity = 0; capacity <= 12; ++capacity) {
            Host h(version, portal_rules);
            h.join();
            h.tick();
            h.give(36, items::stone);
            h.queue = CommandQueue(capacity, h.queue.next_admission());
            h.move(0.7);
            h.input(h.play("set_carried_item").i16(3).take());
            h.input(h.play("player_command").varint(1).varint(3).varint(0).take());
            h.input(use_on(h, {1, -1, 0}, 1));
            h.input(h.play("container_click").varint(0).varint(0).i16(36).i8(0).varint(0).varint(0).varint(0).take());
            const auto second = h.network.connect(h.bundle.protocol);
            h.network.admit({second, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
            h.sessions.process(h.network, h.out, *h.engine);
            h.network.leave(h.id);
            h.network.leave(second->id());
            h.sessions.process(h.network, h.out, *h.engine);
            h.sessions.prepare_tick(*h.engine);
            require(!h.sessions.find(h.id) && !h.sessions.find(second->id()), "a departure is never refused");
            h.engine->advance(h.queue.drain());
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            h.queue = CommandQueue(65536, h.queue.next_admission());
            for (int i = 0; i < 2; ++i) h.tick();
            require(std::ranges::none_of(h.engine->dump().tickets, [](const auto& t) {
                return t.type == TicketType::player_loading || t.type == TicketType::player_simulation;
            }), "its tickets are released once there is room");
            h.join();
            h.tick();
            h.tick();
            require(h.sessions.find(h.id) && !h.network.delivered(h.id).kicked, "the player can return");
        }
    }
}

struct Directory {
    std::filesystem::path path;
    Directory() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-hostile-XXXXXX").string();
        require(::mkdtemp(name.data()), "create world");
        path = name;
    }
    ~Directory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

CIRCUIT_TEST("a persistent world logs every tick of a flood of large creative stacks and books") {
    for (auto version : releases) {
        for (bool frozen : {false, true}) {
            Directory dir;
            auto config = app::parse_config("player-rules=v15\nentity-namespace=6514614b-38ea-4024-b27d-e4754881f540\n"
                                            "seed=41\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=1000\n");
            config.version = version;
            config.world = dir.path;
            config.omit_pristine_columns = true;
            const auto data = server::load_server_data(config.bundle(), {}).value();
            app::World world(config, data, app::World::Open::play);
            view::Sessions::Config options{2, 2, 1, 64, world.next_ticket(), start, 1};
            view::Sessions sessions(config.bundle(), options, world.commands());
            sessions.restore(world.session_state());
            Host h(version, portal_rules, nullptr, 1); // packet builder only
            MemoryNetwork network;
            MemoryOutbox out(network);
            const auto peer = network.connect(config.bundle().protocol);
            network.admit({peer, {protocol::Uuid{player.hi, player.lo}.text(), "Alice", false, {}}, "en_us", 2, 127, 1});
            network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
            const auto turn = [&](bool step) {
                sessions.process(network, out, world.read_engine(), {}, view::Sessions::Clock::time_point{});
                if (step) {
                    sessions.prepare_tick(world.read_engine());
                    world.advance();
                } else if (auto group = world.apply_frozen(sessions.next_ticket())) {
                    sessions.commit_prefix(group->admitted, group->receipt);
                }
                sessions.publish(world.read_engine(), out);
                out.flush();
            };
            turn(true);
            const auto packet = creative(h, 36, items::stone, bulky(config.bundle().protocol, (1u << 20) - 64));
            // The inbox passes eight of these per turn from one connection.
            // Several players, or one during a freeze, can queue more than a
            // tick's log record holds.
            for (int i = 0; i < 9; ++i) {
                for (int k = 0; k < 8; ++k) network.receive(peer->id(), packet);
                if (frozen) turn(false);
            }
            turn(true);
            require(sessions.find(peer->id()), "the player stays");
            network.receive(peer->id(), h.play("set_creative_mode_slot").i16(37).varint(1).varint(h.item(items::stone))
                                            .varint(0).varint(0).take());
            turn(true);
            require(world.read_engine().player(player)->slots[37].item == items::stone, "later input is accepted again");
        }
    }
}

CIRCUIT_TEST("command text of any script is echoed or ignored up to the packet's own limit") {
    for (auto version : releases) {
        for (const bool allowed : {false, true}) {
            Host h(version, portal_rules, nullptr, 1, allowed);
            h.join();
            h.tick();
            const auto chat = h.packet("system_chat");
            (void)h.selected({chat});
            std::size_t echoed = 0;
            // One, two and three bytes a unit, and a pair of units that takes
            // four bytes here and six in a tag, whose strings hold 65535.
            for (const std::string_view letter : {"a", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x90\x8D\x88"}) {
                const std::size_t units = letter.size() == 4 ? 2 : 1;
                for (const std::string_view root : {"", "say ", "me ", "msg Alice ", "tellraw @s ", "title @s title ", "data get entity ",
                        "data modify storage a:b c set value ", "data get storage a:b ", "scoreboard objectives add ", "bossbar add a:b ",
                        "item replace entity @s ", "give ", "gamerule ", "time ", "function ", "execute ", "forceload ", "tp ", "help ",
                        "gamemode ", "difficulty ", "seed ", "effect ", "attribute "}) {
                    for (const std::size_t limit : {std::size_t{1024}, std::size_t{98301}}) {
                        std::string text(root);
                        std::size_t used = root.size();
                        while (text.size() + letter.size() <= limit && used + units <= 32767) {
                            text += letter;
                            used += units;
                        }
                        h.command(text);
                        if (!allowed) h.calm();
                    }
                }
                h.tick();
                h.tick();
                echoed += h.selected({chat}).size();
                require(h.sessions.find(h.id) && !h.network.delivered(h.id).kicked,
                        "the connection stays open, not " + h.network.delivered(h.id).kicked.value_or("closed") + (allowed ? " with" : " without") + " commands");
            }
            require(echoed > 0, "errors quote the input");
            h.give(36, items::stone);
            h.tick();
            require(h.engine->player(player)->slots[36].item == items::stone, "later input is accepted");
        }
    }
}

CIRCUIT_TEST("a turn answers a limited number of suggestion requests and the next one starts anew") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto offers = h.packet("command_suggestions");
        (void)h.selected({offers});
        const auto ask = [&](std::size_t count, const std::string& text) {
            for (std::size_t i = 0; i < count; ++i)
                h.input(h.play("command_suggestion").varint(static_cast<std::int32_t>(i)).string(text, 32500).take());
        };
        const auto answered = [&] {
            std::size_t full = 0;
            for (const auto& bytes : h.selected({offers})) {
                auto packet = protocol::open_packet(bytes).value();
                for (int i = 0; i < 3; ++i) (void)packet.fields.varint().value();
                full += packet.fields.varint().value() != 0;
            }
            return full;
        };
        // A fast typist or a held key makes one or two in a tick.
        ask(8, "/gamemode ");
        h.tick();
        require(answered() == 8, "ordinary typing is answered");
        ask(200, "/gamemode ");
        h.give(36, items::stone);
        h.tick();
        const auto answers = answered();
        require(answers >= 16 && answers <= 32, std::format("{} answers in one turn", answers));
        h.tick();
        require(!answered(), "the others got an empty answer and nothing later");
        ask(1, "/gamemode ");
        h.tick();
        require(answered() == 1 && h.sessions.find(h.id), "the next turn answers again");
        h.give(36, items::stone);
        h.tick();
        require(h.engine->player(player)->slots[36].item == items::stone, "later input is accepted");
    }
}

CIRCUIT_TEST("suggestions follow nested parts of a command up to a fixed depth") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto offers = h.packet("command_suggestions");
        const auto matches = [&](int parts) {
            std::string text = "/execute ";
            for (int i = 0; i < parts; ++i) text += "as @s ";
            (void)h.selected({offers});
            h.input(h.play("command_suggestion").varint(1).string(text + "ru", 32500).take());
            h.tick();
            const auto replies = h.selected({offers});
            require(replies.size() == 1, "one answer");
            auto packet = protocol::open_packet(replies[0]).value();
            for (int i = 0; i < 3; ++i) (void)packet.fields.varint().value();
            return packet.fields.varint().value();
        };
        require(matches(0) == 1 && matches(100) == 1, "run");
        require(matches(5000) == 0, "too deep to follow");
    }
}

CIRCUIT_TEST("random play packets never leave the session loop as an exception") {
    for (auto version : releases) {
        for (std::uint64_t seed = 1; seed <= 6; ++seed) {
            Host h(version, portal_rules, nullptr, seed % 2 ? 1 : 0, true);
            gameplay::Rng random(seed);
            const auto pick = [&](std::uint64_t n) { return random.next() % n; };
            const auto number = [&]() -> std::int32_t {
                constexpr std::int32_t edges[]{0, 1, 2, -1, 5, 9, 36, 45, 46, 255, 256, 1000, INT32_MAX, INT32_MIN, -999, 99};
                return pick(3) ? edges[pick(std::size(edges))] : static_cast<std::int32_t>(random.next());
            };
            h.join();
            h.tick({place({1, 0, 0}, blocks::beacon()), SetPlayerSlot{player, 36, {items::stone, 64}}});
            for (int round = 0; round < 60; ++round) {
                if (!h.sessions.find(h.id)) {
                    const auto& reason = h.network.delivered(h.id).kicked;
                    require(!reason || !reason->contains("could not be processed"), "no handler fails unexpectedly");
                    h.join();
                    h.tick();
                }
                if (pick(4) == 0) h.input(use_on(h, {1, 0, 0}, round));
                for (int k = 0; k < 8; ++k) {
                    protocol::Writer w;
                    w.varint(static_cast<std::int32_t>(pick(70)));
                    const auto fields = pick(10);
                    for (std::uint64_t f = 0; f < fields; ++f) {
                        switch (pick(7)) {
                        case 0: w.u8(static_cast<std::uint8_t>(pick(3))); break;
                        case 1: w.i16(static_cast<std::int16_t>(number())); break;
                        case 2: w.f32(std::bit_cast<float>(static_cast<std::uint32_t>(random.next()))); break;
                        case 3: w.f64(static_cast<double>(number())); break;
                        case 4: w.position({static_cast<int>(pick(5)) - 2, static_cast<int>(pick(4)) - 2, static_cast<int>(pick(5)) - 2}); break;
                        case 5: w.string("a"); break;
                        default: w.varint(number()); break;
                        }
                    }
                    h.input(w.take());
                }
                h.tick();
            }
        }
    }
}

} // namespace
} // namespace circuit::test
