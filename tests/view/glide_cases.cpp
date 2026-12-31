// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/data_command.hpp"
#include <array>
#include "../support/engine_under_test.hpp"
#include <circuit/protocol/components.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("glide feedback encodes a local attachment and rejects an angled attachment") {
    for (int protocol : {769, 772}) {
        const server::Wire wire(protocol);
        const auto* codec = circuit::protocol::ComponentCodec::for_protocol(protocol);
        require(codec && codec->type_id("glider") == 30, "the unit glider marker is unchanged");
        const auto item = protocol == 769 ? 1163 : 1192;
        const auto metadata = protocol == 769 ? 0x5d : 0x5c;
        const auto packet = circuit::protocol::Writer{}.varint(metadata).varint(8).u8(8).varint(7).varint(5)
            .varint(item).varint(0).varint(0).u8(9).varint(20).varint(2).u8(255).take();
        require(wire.firework_metadata(8, {item, 5}, false, 1) == packet, "optional shooter uses id plus one");
        for (auto target : {-1, 1, INT32_MAX}) {
            bool refused = false;
            try { (void)wire.firework_metadata(8, {item, 5}, target == 1, target); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "incompatible flags or an unencodable id");
        }
    }
}

CIRCUIT_TEST("glide feedback exposes the last settled flag and exact velocity for player data paths") {
    using protocol::nbt::Tag;
    for (int version : {769, 772}) {
        const auto& tables = *protocol::ContentTables::for_protocol(version);
        const server::Wire wire(version);
        PlayerInventory wearer{};
        wearer.player = player;
        auto& state = wearer.avatar.emplace();
        const auto source = [&](std::string_view key, bool settled = true) {
            return view::player_data_source(wearer, 0, settled, key, tables, wire);
        };
        const auto scaled = [&](std::string_view path) {
            const std::array args{path, std::string_view{"10"}};
            const auto response = view::player_data_query(args, wearer, 0, true,
                protocol::nbt::colored_text("Alice", "green"), tables, wire);
            const auto* values = response.find("with");
            require(response.find("translate") && response.find("translate")->text() == "commands.data.entity.get" &&
                    values && values->items().size() == 4 && values->items().back().find(""), "scaled player data result");
            return *values->items().back().find("");
        };
        state.recent_motion = {1., 0., -1.};
        require(!source("Motion") && !source("FallFlying", false) && scaled("FallFlying") == Tag::int_(0),
                "idle flag exists without synthesizing a velocity");
        state.glide.emplace().motion = {.25, -.125, 1.5};
        const auto flag = source("FallFlying");
        const auto velocity = source("Motion");
        const auto* motion = velocity ? velocity->find("Motion") : nullptr;
        require(flag && flag->find("FallFlying") && *flag->find("FallFlying") == Tag::byte(1) && !source("Motion", false) &&
                motion && motion->items().size() == 3 && motion->items().at(1) == Tag::double_(-.125),
                "exact byte flag and list of doubles at the settled boundary");
        require(scaled("Motion[1]") == Tag::int_(-2) && scaled("Motion[-1]") == Tag::int_(15),
                "scaled components floor negative motion and allow a signed index");
        state.glide.reset();
        require(*source("FallFlying")->find("FallFlying") == Tag::byte(0) && !source("Motion"),
                "landing cannot expose the previous turn's motion");
    }
}

struct Glider : Host {
    net::ConnId peer{};
    std::size_t cursor{};
    std::shared_ptr<server::ServerData> definitions;

    static std::shared_ptr<server::ServerData> definitions_for(const char* version) {
        const auto protocol = (*BundleRegistry::select_for_replay(version, portal_rules))->protocol;
        auto data = std::make_shared<server::ServerData>();
        data->registries = *server::synced_registries(protocol);
        data->game = std::make_shared<GameData>();
        return data;
    }
    explicit Glider(const char* version, int mode = 0) : Glider(version, mode, definitions_for(version)) {}
    Glider(const char* version, int mode, std::shared_ptr<server::ServerData> data)
        : Host(version, portal_rules, nullptr, mode, false, data, false, 2, false, engine_under_test()),
          definitions(std::move(data)) {
        join();
        auto connection = network.connect(bundle.protocol);
        peer = connection->id();
        network.admit({connection, {protocol::Uuid{4, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(peer, play("accept_teleportation").varint(1).take());
        tick();
        tick({SetPlayerSlot{player, 6, {items::elytra, 1}},
              SetPlayerSlot{player, 36, {items::firework_rocket, 5}},
              SetPlayerSlot{player, 45, {items::firework_rocket, 5}}});
        selected({});
        selected(peer, cursor, {});
    }
    int number() const { return sessions.find(id)->number; }
    void request() {
        input(play("player_command").varint(number()).varint(bundle.protocol == 769 ? 8 : 6).varint(0).take());
    }
    void airborne() {
        input(play("move_player_pos_rot").f64(.5).f64(.42).f64(.5).f32(0).f32(0).u8(0).take());
    }
    void launch(bool offhand) {
        input(play("use_item").varint(offhand).varint(1).f32(0).f32(0).take());
    }
    void observed(bool remote, bool survival) {
        const auto birth = packet("add_entity"), meta = packet("set_entity_data"), debit = packet("container_set_content");
        const auto frames = selected(remote ? peer : id, remote ? cursor : read, {birth, meta, debit, packet("container_set_slot")});
        server::Wire::PlayerData flag;
        flag.flags = 0x80;
        server::Wire::PlayerData pose;
        pose.pose = 1;
        int rocket{}, copies{}, flags{}, poses{}, slots{};
        for (const auto& frame : frames) {
            auto opened = protocol::open_packet(frame).value();
            if (opened.id == birth) {
                require(!rocket && !slots, "birth before hand debit");
                rocket = opened.fields.varint().value();
                opened.fields.uuid().value();
                require(opened.fields.varint().value() == 51, "one firework rocket");
            } else if (opened.id == debit) {
                require(copies == 1 && opened.fields.varint() == 0, "one private menu between rocket metadata packets");
                ++slots;
            } else if (opened.id == packet("container_set_slot")) {
                require(false, "the direct hand use already sent its complete inventory");
            } else if (rocket && frame == wire.firework_metadata(rocket, {item(items::firework_rocket), 5}, false, number()))
                ++copies;
            else if (frame == wire.player_data(number(), flag)) {
                require(!poses && copies == 2, "rocket data precedes the glide flag");
                ++flags;
            } else if (frame == wire.player_data(number(), pose)) {
                require(flags == 1, "pose follows the glide flag");
                ++poses;
            }
        }
        require(rocket && copies == 2 && flags == 1 && poses == 1 && slots == (!remote && survival),
                "the wearer and observer agree on launch, pose and owner");
    }
};

CIRCUIT_TEST("glide feedback takes off and boosts within one input batch") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool creative : {false, true}) {
            Glider h(version, creative);
            h.airborne();
            h.request();
            h.launch(creative);
            h.tick();
            const auto body = h.engine->player(player);
            require(body && body->avatar->glide && body->slots[creative ? 45 : 36].count == (creative ? 5 : 4),
                    "hand and survival state resolved at execution");
            h.observed(false, !creative);
            h.observed(true, !creative);
            h.request();
            h.tick();
            require(!h.engine->player(player)->avatar->glide, "the next press closes the wings");
            h.request();
            h.request();
            h.tick();
            require(!h.engine->player(player)->avatar->glide, "a pair of requests closes the wings again");
        }
    }
}

CIRCUIT_TEST("glide movement accepts a burst through a one-block gap in a single turn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Glider h(version);
        h.airborne();
        h.request();
        h.tick({place({1, 1, 0}, blocks::stone())});
        require(h.engine->player(player)->avatar->glide.has_value(), "airborne before the low ceiling");
        for (double x : {1.5, 2.5})
            h.input(h.play("move_player_pos").f64(x).f64(.25).f64(.5).u8(0).take());
        h.tick();
        require(h.engine->player(player)->avatar->position == Vec3{2.5, .25, .5} &&
                h.selected({h.packet("player_position")}).empty(), "both moves fit the gliding body");
    }
}

CIRCUIT_TEST("glide movement loses the longer step on landing within a burst") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Glider h(version);
        h.airborne();
        h.request();
        h.tick();
        require(h.engine->player(player)->avatar->glide.has_value(), "airborne before the landing");
        h.input(h.play("move_player_pos").f64(.5).f64(0).f64(.5).u8(1).take());
        for (double x : {.75, 12.75, 1.5})
            h.input(h.play("move_player_pos").f64(x).f64(.25).f64(.5).u8(0).take());
        h.tick();
        const Vec3 last{.75, .25, .5};
        require(!h.engine->player(player)->avatar->glide && h.engine->player(player)->avatar->position == last &&
                h.selected({h.packet("player_position")}) == std::vector<Bytes>{h.wire.player_position(2, last, 0, 0)},
                "the twelve-block move stops the burst at the preceding jump");
    }
}

CIRCUIT_TEST("glide feedback rejects a grounded attempt with one flag refresh and no firework") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Glider h(version);
        h.input(h.play("move_player_pos").f64(.5).f64(0).f64(.5).u8(1).take());
        h.request();
        h.launch(false);
        h.tick();
        auto pilot = h.engine->player(player);
        require(pilot && !pilot->avatar->glide && pilot->slots[36].count == 5, "grounded request retained the item");
        server::Wire::PlayerData flags;
        flags.flags = 0;
        for (bool remote : {false, true}) {
            const auto frames = h.selected(remote ? h.peer : h.id, remote ? h.cursor : h.read,
                                           {h.packet("set_entity_data"), h.packet("add_entity")});
            require(std::ranges::count(frames, h.wire.player_data(h.number(), flags)) == 1 &&
                    std::ranges::none_of(frames, [&](const auto& frame) {
                        return protocol::open_packet(frame)->id == h.packet("add_entity");
                    }), "the observer sees the same denied takeoff");
        }
    }
}

CIRCUIT_TEST("glide feedback validates frozen takeoff and replays a boost only once") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Glider h(version);
        const auto state = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = h.definitions->game;
        auto closed = engine_under_test()(h.bundle, 7, options, &state);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.airborne();
        h.request();
        h.launch(true);
        h.sessions.process(h.network, h.out, *closed);
        h.sessions.prepare_frozen();
        h.sessions.prepare_frozen_players(*closed);
        const auto commands = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(receipt.hand_fireworks.size() == 1 && receipt.hand_fireworks.front().rocket().attached &&
                receipt.frozen_players.at(player).slots[45].count == 4 &&
                receipt.frozen_players.at(player).avatar->glide->wear_ticks == 1, "one personal turn with no flight");
        const auto refuse = [&](auto change) {
            auto copy = receipt;
            change(copy);
            bool rejected = false;
            try { h.sessions.commit_prefix(commands, copy); }
            catch (const std::logic_error&) { rejected = true; }
            require(rejected, "reject a malformed receipt before publishing the batch");
        };
        refuse([](auto& r) { r.hand_fireworks.front().rocket().attached = false; });
        refuse([](auto& r) { ++r.hand_fireworks.front().rocket().owner.lo; });
        refuse([](auto& r) {
            for (auto& event : r.events) if (event.kind == TraceKind::player_glide) event.c = 2;
        });
        h.sessions.commit_prefix(commands, receipt);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        h.observed(false, true);
        h.observed(true, true);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        require(h.selected({h.packet("add_entity"), h.packet("sound"), h.packet("container_set_slot")}).empty(),
                "frozen publication is idempotent");
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.sessions.prepare_tick(*closed);
        h.engine->advance(h.queue.drain());
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto effects = h.selected({h.packet("add_entity"), h.packet("sound"), h.packet("container_set_slot")});
        require(effects.size() == 1 && protocol::open_packet(effects.front())->id == h.packet("sound"),
                "thaw starts the launch sound without a second birth or debit");
    }
}
} // namespace
} // namespace circuit::test::avatar
