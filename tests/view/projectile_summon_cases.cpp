// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/contracts/replay.hpp>
#include "../../src/view/projectile_summon.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <array>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("summon reads the two official numeric list formats and gives a throw exactly one carried item") {
    constexpr std::array<std::string_view, 3> at{"2", "~2", "~-.5"};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const bool legacy = bundle.protocol == 769;
        const server::Wire wire(bundle.protocol);
        const auto parse = [&](std::string_view name, std::string_view data) {
            return view::projectile_summon(bundle, wire, summoned_throw(name, bundle.protocol).value(),
                                           level, spawn, at, data);
        };
        require(!summoned_throw("egg", 771) && !summoned_throw("x:egg", bundle.protocol) &&
                !summoned_throw(legacy ? "splash_potion" : "potion", bundle.protocol), "only matching official names");
        const auto blank = view::projectile_summon(bundle, wire, summoned_throw("snowball", bundle.protocol).value(),
                                                   level, spawn, {}, {});
        require(blank && blank->position == spawn && blank->projectile->item == ItemStack{items::snowball, 1},
                "no position means the original command source");
        const auto skull = parse("wither_skull", "{dangerous:1b}");
        const auto missile = parse("shulker_bullet", "{Target:[I;0,1,0,2],Steps:11,Dir:2,TXD:-0.15d}");
        require(skull && skull->projectile && skull->projectile->directional &&
                skull->projectile->directional->power == 1 && !parse("wither_skull", "{Steps:1}"), "skull flag");
        require(missile && missile->projectile && missile->projectile->directional &&
                missile->projectile->directional->guidance.target.lo == 2 &&
                missile->projectile->directional->guidance.delta.x == -.15 &&
                !parse("shulker_bullet", "{Dir:6}") && !parse("shulker_bullet", "{dangerous:1b}"),
                "bullet course and target");
        const auto spit = parse("llama_spit", "{Owner:[I;1,2,3,4],NoGravity:1b}");
        require(spit && spit->projectile && spit->projectile->item.empty() && spit->projectile->directional &&
                spit->projectile->directional->no_gravity && !spit->projectile->directional->acceleration &&
                spit->projectile->directional->owner_low == UINT64_C(0x300000004) &&
                !parse("llama_spit", "{ExplosionPower:1b}") && !parse("llama_spit", "{acceleration_power:1d}"),
                "spit ownership and gravity");
        for (auto id : {"wind_charge", "breeze_wind_charge"}) {
            const auto bare = parse(id, "");
            const auto explicit_tag = parse(id, "{}");
            require(bare && explicit_tag && bare->projectile && bare->projectile->directional &&
                    bare->projectile->directional->acceleration == (legacy ? 0. : .1) &&
                    explicit_tag->projectile == bare->projectile, "missing acceleration");
            const auto zero = parse(id, "{acceleration_power:0d}");
            require(zero && zero->projectile && zero->projectile->directional &&
                    zero->projectile->directional->acceleration == 0. && !parse(id, "{ExplosionPower:1b}") &&
                    !parse(id, R"({Item:{id:"minecraft:wind_charge"}})"), "explicit zero and no fireball fields");
        }
        const auto dragon = parse("dragon_fireball", "{Owner:[I;1,-1,-2,5],acceleration_power:-.1d,Silent:1b}");
        require(dragon && dragon->projectile->item.empty() && dragon->projectile->directional &&
                dragon->projectile->directional->owner_high == UINT64_C(0x1ffffffff) &&
                dragon->projectile->directional->owner_low == UINT64_C(0xfffffffe00000005) &&
                dragon->projectile->directional->silent && dragon->projectile->directional->acceleration == -.1,
                "preserve owner words and reversed acceleration");
        const auto small = parse("small_fireball", R"({Item:{id:"minecraft:diamond",count:3},Fire:30s})");
        const auto large = parse("fireball", "{ExplosionPower:8b,Glowing:1b,LeftOwner:1b}");
        require(small && small->projectile->item == ItemStack{items::diamond, 1} &&
                small->projectile->directional->fire == 30 && large && large->projectile->directional->glowing &&
                large->projectile->directional->power == 8 && large->projectile->left_owner,
                "fire charge item and damage fields");
        require(!parse("dragon_fireball", R"({Item:{id:"minecraft:diamond"}})") &&
                !parse("small_fireball", "{ExplosionPower:1b}") && !parse("fireball", "{ExplosionPower:-1b}") &&
                !parse("fireball", "{ExplosionPower:9b}") && !parse("fireball", "{acceleration_power:3.1d}") &&
                !parse("fireball", "{Owner:[I;0,0,0,0]}"), "ambiguous owner, unrelated item or unsafe power");
        const auto plain = parse("minecraft:egg", "{Motion:[1,2,3],Rotation:[40,60]}");
        require(plain && plain->position == Vec3{2.5, 2., 0.} && plain->velocity == (legacy ? Vec3{} : Vec3{1, 2, 3}) &&
                plain->projectile->yaw == (legacy ? 0.f : 40.f) && plain->projectile->pitch == (legacy ? 0.f : 60.f),
                "769 ignores the wrong element type, 772 converts numeric elements");
        const auto short_list = parse("egg", "{Motion:[.2d,.3d]}");
        require(short_list && short_list->velocity == (legacy ? Vec3{.2, .3, 0} : Vec3{}),
                "missing components are defaulted individually only in the older release");
        const auto mixed = parse("egg", "{Motion:[1,2f,3d],Rotation:[12,-7.25f]}");
        require(legacy ? !mixed : mixed && mixed->velocity == Vec3{1, 2, 3} && mixed->projectile->yaw == 12 &&
                                  mixed->projectile->pitch == -7.25f, "mixed numeric list elements");
        const auto fast = parse("experience_bottle", "{Motion:[10.001d,-11d,64d],Rotation:[721f,-140f]}");
        require(fast && fast->velocity == Vec3{} && fast->projectile->yaw == 1.f && fast->projectile->pitch == -90.f,
                "velocity bound and angles match the saved bottle");
        const auto edge = parse("ender_pearl", "{Motion:[10d,-10d,9.875d],Rotation:[-270f,88f],LeftOwner:1b}");
        require(edge && edge->velocity == Vec3{10, -10, 9.875} && edge->projectile->yaw == -270 &&
                edge->projectile->left_owner && !edge->projectile->launched, "pre-launch departure is explicit");
        const auto labeled = parse("egg", R"({OnGround:1,LeftOwner:1,HasBeenShot:1,Tags:["z-last","a first","abc","甲","repeat","repeat","x:cmd"]})");
        require(labeled && labeled->projectile->on_ground && labeled->projectile->left_owner &&
                labeled->projectile->launched && labeled->projectile->tags ==
                    std::vector<std::string>{"z-last", "甲", "abc", "a first", "repeat", "x:cmd"},
                "official duplicate suppression and tag iteration order");
        for (const auto n : {"0", "-1", "1b", "1s", "3", "17", "99", "100", "3.5f"}) {
            const auto item = parse("egg", std::string(R"({Item:{id:"minecraft:egg",count:)") + n +
                                           R"(,components:{"minecraft:custom_data":{probe:1b}}}})");
            require(item && item->projectile->item.item == items::egg && item->projectile->item.count == 1 &&
                    !item->projectile->item.components.empty(), "the count is normalized before inventory validation");
        }
        const auto long_lived = parse(legacy ? "potion" : "lingering_potion",
            R"({Item:{id:"minecraft:lingering_potion",components:{"minecraft:potion_contents":{potion:"minecraft:harming"}}}})");
        require(long_lived && long_lived->projectile && long_lived->projectile->lingering &&
                long_lived->projectile->item.item == items::lingering_potion &&
                summoned_throw("lingering_potion", bundle.protocol).has_value() == !legacy, "release-specific cloud bottle");
        const TickInput mist{1, {Command{1, *long_lived, level}}};
        auto encoded = encode_tick_input(mist);
        require(encoded.at(20) == std::byte{201} && decode_tick_input(encoded) == mist &&
                !supports_extensions(mist.commands, player_rules), "explicit lingering summon form");
        for (std::size_t n = 0; n < encoded.size(); ++n)
            require(!decode_tick_input(std::span(encoded).first(n)), "truncated lingering summon");
        if (!legacy) {
            encoded.at(20) = std::byte{110};
            require(!decode_tick_input(encoded), "a new entity type cannot enter through an old summon tag");
            const auto carried = parse("lingering_potion", "{Item:{id:splash_potion}}");
            const auto other = parse("splash_potion", "{Item:{id:lingering_potion}}");
            require(carried && carried->projectile->lingering && carried->projectile->item.item == items::splash_potion &&
                    other && other->projectile->lingering && other->projectile->item.item == items::lingering_potion,
                    "modern entity class and potion item may differ");
        }
        const auto blue = parse("egg", "{Item:{id:blue_egg,count:3}}");
        require(legacy ? !blue : blue && blue->projectile->item == ItemStack{items::blue_egg, 1}, "modern blue egg");
        const auto potion = parse(legacy ? "potion" : "splash_potion",
            R"({Item:{id:"minecraft:splash_potion",count:3,components:{"minecraft:potion_contents":{potion:"minecraft:harming"},"minecraft:custom_data":{probe:1b}}}})");
        require(potion && potion->projectile->item.item == items::splash_potion && potion->projectile->item.count == 1 &&
                potion->projectile->item.components.added().size() == 2, "both releases preserve the potion and custom data");
        for (auto bad : {"{Item:{}}", "{Item:{id:stone}}", "{Item:{id:egg,unknown:1}}", "{Tags:[1,2]}", "{NoGravity:1b}",
                         "{Owner:[I;1,2,3,4]}", "{HasBeenShot:2b}", "{Motion:3d}", "{Item:{id:egg,count:bad}}"})
            require(!parse("egg", bad), "unsupported active state must not become a plain projectile");
    }
}

std::string normalized_reply(Bytes message, protocol::Uuid actual, bool legacy) {
    // Normalize only the fresh UUID, once as the text insertion and once
    // in the binary hover event. The hashes cover the full official packets.
    const auto recorded = legacy ? protocol::Uuid{0xed72e49bb55c4641ULL, 0x88cf081af676fcceULL} :
                                   protocol::Uuid{0x707dcb494db041e9ULL, 0xb7f7406b5e0d40aeULL};
    const auto replace = [&](auto value, auto pattern) {
        const auto where = std::ranges::search(message, value);
        require(!where.empty() && where.size() == pattern.size(), "launch UUID in the command reply");
        std::ranges::copy(pattern, where.begin());
    };
    replace(protocol::as_bytes(actual.text()), protocol::as_bytes(recorded.text()));
    replace(protocol::Writer{}.uuid(actual).take(), protocol::Writer{}.uuid(recorded).take());
    return storage::sha256_hex(message);
}

void official_reply(Bytes message, protocol::Uuid actual, bool legacy) {
    require(normalized_reply(std::move(message), actual, legacy) == (legacy ?
        "ae140cc38c620cd39f506d3b87575f44cf5bcf80f362cf7bb52415a2dbe0f94b" :
        "5e99c983adcc481f6632906c7495e46a297dc9986f45344524a8d9efafbd001a"), "official egg summon reply");
}

CIRCUIT_TEST("player projectile summons select their command world and acknowledge only the applied launch") {
    constexpr auto other = DimensionId::the_nether;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.queue.admit(ticket(903, {}, 0), other).value();
        h.tick();
        h.tick();
        h.selected({});
        for (auto text : {"summon egg 1 1", "summon egg 0 -140000 0", "summon egg 100000 1 0",
                          "summon egg 2 3 4 {NoGravity:1b}", "summon snowball 3 4 5 {Item:{id:stone}}",
                          "execute in missing run summon egg 2 2 2", "execute in the_nether run summon egg 2 -140000 3"})
            h.command(text);
        h.tick();
        const auto empty = h.engine->dump();
        require(empty.overworld().entities.empty() && empty.level(other).entities.empty(), "invalid summons do not fall back");
        h.selected({});
        h.command(R"(summon minecraft:egg 2 ~8 3 {Tags:["two words","two words"],Item:{id:egg,count:3}})");
        h.tick();
        const auto first = h.engine->dump();
        const auto& eggs = first.overworld().entities;
        require(eggs.size() == 1 && eggs.front().kind == EntityKind::egg && eggs.front().egg().thrown->ownerless &&
                eggs.front().projectile_tags().values().size() == 1 && eggs.front().projectile_tags().values()[0] == "two words",
                "one unowned, tagged egg");
        const auto chat = h.selected({h.packet("system_chat")});
        require(chat.size() == 1, "one confirmation for the initiating player");
        const auto id = eggs.front().uuid;
        official_reply(chat.front(), {id.high, id.low}, h.bundle.protocol == 769);
        h.command("gamerule sendCommandFeedback false");
        h.tick();
        h.selected({});
        h.command("execute in minecraft:the_nether run summon ender_pearl ~ ~60 ~");
        h.tick();
        const auto next = h.engine->dump();
        const auto& remote = next.level(other).entities;
        require(remote.size() == 1 && remote.front().kind == EntityKind::ender_pearl &&
                remote.front().position.x == .0625 && remote.front().position.z == .0625 &&
                !remote.front().ender_pearl().ticket_delay && h.selected({h.packet("system_chat")}).empty(),
                "scaled relative coordinates, no player ticket and no suppressed confirmation");
    }
}

CIRCUIT_TEST("summon parses arrow, trident and firework actor keys without inventing an item owner") {
    constexpr std::array<std::string_view, 3> at{"194", "-41", "13"};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const server::Wire wire(bundle.protocol);
        const auto parse = [&](std::string_view name, std::string_view text) {
            return view::projectile_summon(bundle, wire, summoned_throw(name, bundle.protocol).value(), level, spawn, at, text);
        };
        for (auto name : {"arrow", "spectral_arrow", "firework_rocket", "trident"}) {
            const auto blank = parse(name, "{}");
            require(blank && blank->projectile->flight && !blank->projectile->flight->lifetime &&
                    !blank->projectile->flight->pickup && !blank->projectile->launched &&
                    !blank->projectile->left_owner && blank->projectile->flight->damage == 2., "fresh launch");
            const auto field = std::string_view(name) == "firework_rocket" ? "FireworksItem" : "item";
            for (int n : {-1, 0, 1, 3, 99, 100}) {
                const auto literal = std::string("{") + field + R"(:{id:"minecraft:)" + name +
                    R"(",count:)" + std::to_string(n) + R"(,components:{"minecraft:custom_data":{probe:1b}}}})";
                const auto result = parse(name, literal);
                require(result && result->projectile->item.count == (n > 0 && n < 100 ? n : 1) &&
                        result->projectile->item.components.added().size() == 1, "official count and component");
            }
            require(!parse(name, "{Item:{id:stone}}") && !parse(name, "{Owner:[I;1,2,3,4]}") &&
                    !parse(name, "{Fire:32768}") && !parse(name, "{Fire:-2s}"), "unsupported state");
            require(bool(parse(name, "{Fire:-1s}")) == (bundle.protocol == 769), "legacy fire sentinel");
        }
        const auto normal = parse("arrow", R"({weapon:{id:bow,count:1,components:{"minecraft:damage":7}},damage:3.1d,crit:1b})");
        require(normal && normal->projectile->flight->damage == 3.1 && normal->projectile->flight->critical &&
                normal->projectile->flight->weapon == ItemStack{items::bow, 1, 7}, "weapon and custom damage");
        const auto spectral = parse("spectral_arrow", "{Duration:-1,pickup:2b,Fire:3s,HasBeenShot:1b}");
        require(spectral && spectral->projectile->flight->duration == -1 && spectral->projectile->flight->pickup == 2 &&
                spectral->projectile->flight->fire == 3 && spectral->projectile->launched, "infinite spectral effect");
        const auto spear = parse("trident", R"({item:{id:trident,components:{"minecraft:damage":11}},pickup:1b,DealtDamage:1b})");
        require(spear && spear->projectile->item.damage == 11 && spear->projectile->flight->dealt_damage,
                "retained trident wear and spent flag");
        const auto rocket = parse("firework_rocket", R"({Life:7,LifeTime:31,ShotAtAngle:1b,FireworksItem:{id:firework_rocket,count:3}})");
        require(rocket && !rocket->projectile->launched && rocket->projectile->item.count == 3 &&
                rocket->projectile->flight->life == 7 && rocket->projectile->flight->lifetime == 31 &&
                rocket->projectile->flight->angled, "fuse independent of HasBeenShot");
        for (auto bad : {"{item:{id:arrow,count:99},pickup:1b}", "{item:{id:stone}}", "{weapon:{id:stone}}",
                         "{damage:-1d}", "{damage:1025d}", "{shake:8b}", "{pickup:3b}", "{life:1s}",
                         "{DealtDamage:1b}", "{PierceLevel:1b}", "{Duration:10}", "{LifeTime:5}"})
            require(!parse("arrow", bad), "invalid arrow state");
        require(!parse("trident", "{pickup:1b,item:{id:trident,count:2}}") &&
                !parse("trident", "{damage:3.25d}") && !parse("trident", "{crit:1b}") &&
                !parse("spectral_arrow", "{Duration:-2}") && !parse("firework_rocket", "{LifeTime:2572}") &&
                !parse("firework_rocket", "{item:{id:firework_rocket}}"), "invalid or unrepresented fields");
    }
}

CIRCUIT_TEST("summon success uses each flight entity's registry name in the hover event") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.tick();
        h.selected({});
        struct Case { const char* command; const char* legacy; const char* modern; };
        constexpr Case samples[]{
            {"summon arrow 2 12 4",
             "2f2a767ff869e253ba33468c4864737e6469263e34ae40f8a70964e20690b631",
             "8807f762aeccedd5bf8cc1c203ffa376f7781224ba2773a2f33724356e968c9b"},
            {"summon spectral_arrow 5 12 4",
             "c2241678e4137d91fe3fe5ecbd32139715fd805c224038a1e60a2c1349894cae",
             "dec663617b36f71f740b6e4177baaa3c3ef2291a084a53a4a89b626fd4084139"},
            {"summon trident 8 12 4",
             "f37ad02fcc7bc12e059dad3fde475887e84aec7827dda1227393cc02ead2a9e6",
             "80b5a204c66bd1624a09882037a784f580f8e75901b8389c97e1fe7e6143f350"},
            {"summon firework_rocket 11 12 4 {LifeTime:23}",
             "b43d6d08294e9f85097708f804228064b7c0bdaae70a1e043654175ff6c80b3e",
             "9725fd8349e7041cfee5106f2f14258eda6ba267f3c853b1e04bf58ab652c60a"},
        };
        for (const auto& example : samples) h.command(example.command);
        h.tick();
        const auto state = h.engine->dump();
        const auto& actors = state.overworld().entities;
        const auto replies = h.selected({h.packet("system_chat")});
        require(actors.size() == std::size(samples) && actors.size() == replies.size(), "one confirmation per admission");
        const bool legacy = h.bundle.protocol == 769;
        for (std::size_t i = 0; i < replies.size(); ++i) {
            const auto& uuid = actors[i].uuid;
            const auto actual = normalized_reply(replies[i], {uuid.high, uuid.low}, legacy);
            require(actual == (legacy ? samples[i].legacy : samples[i].modern), "official system chat bytes");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
