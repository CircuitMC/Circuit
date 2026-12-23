// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/fish_summon.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {

// Both encodings include the identity twice. Normalize the two fields
// to zero before comparing the whole frame with the observed reply.
void summon_reply(Bytes frame, entity::Uuid actual, std::string_view reference) {
    const protocol::Uuid id{actual.high, actual.low};
    const protocol::Uuid zero{};
    const auto clear = [&](auto from, auto to) {
        auto here = std::ranges::search(frame, from);
        require(!here.empty() && here.size() == to.size(), "the summon reply identifies this actor");
        std::ranges::copy(to, here.begin());
    };
    clear(protocol::as_bytes(id.text()), protocol::as_bytes(zero.text()));
    clear(protocol::Writer{}.uuid(id).take(), protocol::Writer{}.uuid(zero).take());
    require(storage::sha256_hex(frame) == reference, "the reply matches the official hover and insertion fields");
}

CIRCUIT_TEST("living summon replies follow the local spawn and confirm remote identity only to the sender") {
    constexpr auto other = DimensionId::the_nether;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        const bool legacy = h.bundle.protocol == 769;
        h.join();
        auto bob = h.network.connect(h.bundle.protocol);
        h.network.admit({bob, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob->id(), h.play("accept_teleportation").varint(1).take());
        h.queue.admit(ticket(903, {}, 0), other).value();
        h.tick({SetDifficulty{2}, SetDayTime{18000}});
        h.tick();
        const int chat = h.packet("system_chat"), add = h.packet("add_entity");
        std::size_t read{};
        h.selected({});
        h.selected(bob->id(), read, {});
        h.command("summon zombie 2 ~ 3 {NoAI:1b}");
        h.command("execute in the_nether run summon drowned 2 60 3 {NoAI:1b,NoGravity:1b}");
        h.command("summon chicken 6 0 4 {NoAI:0b,NoGravity:0b,PersistenceRequired:1b,EggLayTime:6800}");
        h.tick();
        const auto state = h.engine->dump();
        const auto& local = state.overworld().entities;
        const auto& remote = state.level(other).entities;
        require(local.size() == 2 && remote.size() == 1, "three subjects in two dimensions");
        const auto frames = h.selected({add, chat});
        require(frames.size() == 5 && protocol::open_packet(frames[0])->id == add && protocol::open_packet(frames[3])->id == add,
                "one reply per accepted command after the local announcement");
        summon_reply(frames[1], local[0].uuid, legacy ? "ddf6923f2070112368c9343e60250473f8735c495848bb73a96a982331e4e4d0" :
                                                       "b7e6bf57fabadbcde811715d870453dc0bda9dc600b1b77228e081be0da78f2e");
        summon_reply(frames[2], remote[0].uuid, legacy ? "e5bf22d84feefb1e96d48aeac10a1d2d6cf68e5b9ccc1524c50f6042e360092c" :
                                                        "ba780e170449e2d60000ff807eb42fc315cce37cc137de986094cee70cd8665e");
        summon_reply(frames[4], local[1].uuid, legacy ? "cb9f4a40f97866bafe70e8c3f1b675a1d4ab89f7ec7ab99987c9600d59934745" :
                                                       "4c038a7ef29c3126124d43453b3bd182106f53d82b4f54b6ce63b3dd0528134d");
        require(h.selected(bob->id(), read, {chat}).empty(), "observers do not receive private confirmations");
        h.command("gamerule sendCommandFeedback false");
        h.tick();
        h.selected({});
        h.command("summon skeleton ~ ~ ~4 {NoAI:1b}");
        h.command("summon pig 7 0 4 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}");
        h.tick();
        const auto quiet = h.selected({add, chat});
        require(quiet.size() == 2 && std::ranges::all_of(quiet, [&](const auto& f) {
            return protocol::open_packet(f)->id == add;
        }), "disabling feedback preserves both spawns");
    }
}

CIRCUIT_TEST("living summon replies keep the UUID of a skeleton removed on its first turn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick({SetDifficulty{0}});
        h.tick();
        h.selected({});
        const EntityId next{h.engine->dump().next_entity_id};
        h.command("summon skeleton 3 0 3 {NoAI:1b}");
        h.tick();
        const auto born = h.engine->appearance(level, next);
        require(born && !h.engine->entity(level, next), "peaceful mode retires the newborn");
        const auto chat = h.selected({h.packet("system_chat")});
        require(chat.size() == 1, "one confirmation even on immediate retirement");
        summon_reply(chat.front(), born->uuid, h.bundle.protocol == 769 ?
            "717e34fd1aab31ad606a9ce62980a6f34bff02c1e65d7d1aa8cfde191fa63db5" :
            "b72c77ad61dfbf3cf22c5253ee926c7de6a8b876658828e7e520c21c4799ffa3");
    }
}

CIRCUIT_TEST("fish summon form parsing separates default random selection and explicit names") {
    using enum FishSpecies;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const bool early = h.bundle.protocol == 769;
        const std::array<std::string_view, 3> coordinates{"~1", "1", "3"};
        const auto parse = [&](FishSpecies species, std::string_view data) {
            return view::fish_summon(h.bundle, h.wire, species, level, spawn, coordinates, data);
        };
        require(view::fish_type("cod") == cod && view::fish_type("minecraft:salmon") == salmon &&
                view::fish_type("pufferfish") == pufferfish && view::fish_type("tropical_fish") == tropical_fish &&
                !view::fish_type("ex:cod"), "only the supported resource locations");
        const auto labelled = parse(cod, R"({Tags:["pond","blue","pond"]})");
        require(labelled && labelled->tags.size() == 2 && std::ranges::count(labelled->tags, "pond") == 1 &&
                std::ranges::count(labelled->tags, "blue") == 1 && !parse(cod, "{Tags:[1,2]}") &&
                !parse(cod, "{Tags:pond}"), "string tags form a set and reject scalar or numeric input");
        const auto natural = parse(salmon, "");
        const auto standard = parse(salmon, "{}");
        const auto small = parse(salmon, "{type:small}");
        require(natural && natural->natural && standard && !standard->natural && standard->variant == 1 &&
                small && small->variant == 0, "an explicit empty compound means medium");
        const auto pattern = parse(tropical_fish, "{Variant:16777730}");
        require(pattern && pattern->variant == (early ? 16777730 : 16777216),
                "the release controls normalization of a malformed pattern");
        const auto puffer = parse(pufferfish, "{PuffState:7b}");
        require(puffer && puffer->puff == 2, "the largest puff stage is two");
        const auto named = parse(cod, early ?
            R"({CustomName:'{"text":"Bubble","color":"green","italic":true}',CustomNameVisible:1b,Health:1.75f})" :
            R"({CustomName:{text:"Bubble",color:"green",italic:true},CustomNameVisible:1b,Health:1.75f})");
        require(named && named->name_visible && !named->name.empty() &&
                named->name.protocol() == h.bundle.protocol && named->health == 1.75f,
                "version-specific names keep their complete component");
        require(!parse(cod, "{PuffState:1}") && !parse(cod, "{type:large}") &&
                !parse(cod, "{Variant:17}") && !parse(cod, "{Health:4f}") &&
                !parse(cod, "{CustomName:[]}") && !parse(cod, "{NoAI:2b}") &&
                !parse(pufferfish, "{PuffState:-1}") && !parse(salmon, "{type:big}") &&
                !parse(tropical_fish, "{Variant:5.4d}"), "unsupported fields fail closed");
    }
}

CIRCUIT_TEST("fish summon commands preserve versioned forms, bounded metadata and per-entity replies") {
    struct Case {
        std::string_view kind, extra, early, later;
        int id4, id8, variant;
    };
    const Case forms[]{
        {"cod", "", "17e53ccd6f111d82f5bafc066b36fe4c951a32a98969612f6f8940884c6c1ab3",
         "05ef7444fda0b8f0ffcc9665926d155cddac6e6b9147c71f60e4bdb2c626cf7d", 26, 26, 0},
        {"salmon", ",type:large", "d5a9a6fb8b50b7800658b2ab27c0c696e01941092686dd3c31d850ce5047a62c",
         "d507e5c871a9e55773e531183070ad22f3a0afabc56eaceb5f54aa56bb17cf43", 103, 105, 2},
        {"tropical_fish", ",Variant:65537", "73861f43454945dc8c47ecd6dfbdfcef2a5a8ddbc9711818b9702545b4b7aeba",
         "012bff3bc0bd2f5160751db0b620eba44d3d0e11fa13582b4609ecac6f166353", 129, 131, 65537},
        {"pufferfish", ",PuffState:2", "23629fbc63b809bfe6f1e49ee02aac4f9b97ffdf6fe3848681238b26f78e2fbf",
         "3971c14aa333551406ad58635c955324e931b606e2375a872c60088235be452e", 100, 102, 2}
    };
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.tick();
        h.selected({});
        const bool early = h.bundle.protocol == 769;
        for (const auto& test : forms) {
            const auto next = h.engine->dump().next_entity_id;
            h.command("summon minecraft:" + std::string(test.kind) +
                      " 1.5 0 3.5 {NoAI:1b,NoGravity:1b,Silent:1b,FromBucket:1b,Glowing:1b,Health:2.5f" +
                      std::string(test.extra) + "}");
            h.tick();
            const auto body = h.engine->appearance(level, {next});
            require(body && body->fish_family(), "a new fish occupies the next identity");
            const int spawn = h.packet("add_entity"), metadata = h.packet("set_entity_data");
            const int chat = h.packet("system_chat");
            const auto frames = h.selected({spawn, metadata, chat});
            auto birth = std::ranges::find_if(frames, [&](const auto& f) { return protocol::open_packet(f)->id == spawn; });
            require(birth != frames.end() && frames.end() - birth >= 3, "tracked bundle and reply");
            auto fields = protocol::open_packet(*birth)->fields;
            const auto id = fields.varint().value();
            require(fields.uuid() == protocol::Uuid{body->uuid.high, body->uuid.low} &&
                    fields.varint() == (early ? test.id4 : test.id8), "registry and UUID");
            protocol::Writer packet;
            packet.varint(metadata).varint(id).u8(0).varint(0).u8(64)
                .u8(4).varint(8).boolean(true).u8(5).varint(8).boolean(true)
                .u8(9).varint(3).f32(2.5f).u8(15).varint(0).u8(1).u8(16).varint(8).boolean(true);
            if (test.variant) packet.u8(17).varint(1).varint(test.variant);
            require(*(birth + 1) == packet.u8(255).take(), "health, glow, silence, bucket and variant metadata");
            const auto reply = std::ranges::find_if(frames, [&](const auto& f) { return protocol::open_packet(f)->id == chat; });
            require(reply > birth && reply != frames.end(), "the reply follows the local spawn");
            summon_reply(*reply, body->uuid, early ? test.early : test.later);
        }
    }
}

} // namespace
} // namespace circuit::test::avatar
