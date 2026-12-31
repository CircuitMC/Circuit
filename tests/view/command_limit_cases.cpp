// SPDX-License-Identifier: AGPL-3.0-only
// What a command admits stays inside the bounds of a saved world while the
// world runs on.
#include "command_machine.hpp"
#include "../../src/server/snbt.hpp"
#include <circuit/server/anvil.hpp>
#include <set>

namespace {
using namespace circuit::test;
using namespace circuit::test::machine;
using circuit::protocol::nbt::Tag;
using circuit::protocol::nbt::TagType;

struct World : Machine {
    explicit World(std::string_view version, const Pack& pack) : Machine(version, pack) {
        step({run("difficulty hard")});
        step({ticket(13, {}, 1)}, DimensionId::the_nether);
        step({ticket(14, {}, 1)}, DimensionId::the_end);
        for (int i = 0; i < 5; ++i) step();
    }
    WorldDump operator()(std::string_view line, int ticks = 3) {
        step({run(line)});
        kept(line, ticks);
        return strict->dump();
    }
    bool newer() const { return bundle.protocol == 772; }
    std::string fall(double height) const {
        return newer() ? std::format("fall_distance:{:.1f}d", height) : std::format("FallDistance:{:.1f}f", height);
    }
};

// CIRCUIT_MATRIX=full takes every kind of entity.
const bool everything = [] {
    const auto* wanted = std::getenv("CIRCUIT_MATRIX");
    return wanted && std::string_view(wanted) == "full";
}();

template <class Check> void on_both(Check check) {
    Pack pack;
    pack.add("line", "say x");
    std::string failures;
    for (const auto version : versions) {
        try {
            World world(version, pack);
            check(world);
        } catch (const std::exception& error) {
            failures += std::string(error.what()) + "\n";
        }
    }
    require(failures.empty(), failures);
}

CIRCUIT_TEST("a vehicle and its rider can both be targets of one move") {
    for (const std::string_view first : {"minecart", "pig"})
        for (const std::string_view level : {"overworld", "the_nether", "the_end"})
            for (const std::string_view turn : {"", " 0 0", " facing 0 0 0", " facing entity @e[type=minecart,limit=1]"})
                on_both([&](World& w) {
                    w("setblock 8 69 8 stone");
                    if (first == "minecart") w("summon minecart 8.5 70 8.5 {Tags:[p],Passengers:[{id:'minecraft:pig',NoAI:1b,Tags:[p]}]}");
                    else {
                        // The rider has the smaller id.
                        w("summon pig 8.5 70 8.5 {NoAI:1b,Tags:[p]}");
                        w("summon minecart 8.5 70 8.5 {Tags:[p]}");
                        w("ride @e[type=pig,limit=1] mount @e[type=minecart,limit=1]");
                    }
                    w(std::format("execute in minecraft:{} run tp @e[tag=p] 5 70 5{}", level, turn));
                    const auto state = w.strict->dump();
                    std::size_t there = 0;
                    for (const auto dimension : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end})
                        there += state.level(dimension).entities.size();
                    require(there == 2, "nobody is lost");
                    w("execute as @e[tag=p] at @s run rotate @s 20 10");
                    w("execute as @e[tag=p] in minecraft:overworld run tp @s @a[limit=1]");
                });
}

CIRCUIT_TEST("a fall that a summon begins can go on without leaving what a world can save") {
    on_both([](World& w) {
        std::string failures;
        const auto clean = w.strict->dump();
        std::size_t summoned = 0;
        for (const std::string_view kind : {"zombie", "cow", "pig", "cod", "horse", "item", "skeleton_horse", "villager", "minecart", "oak_boat",
                                            "tnt", "falling_block", "arrow", "endermite", "tropical_fish", "slime", "trident"})
            for (const double height : {0., 1000., 131072., 135423., 135424., 135425., 135551.9, 135552., 135553., 1e30}) {
                try {
                    w.step({w.run(std::format("summon {} 8.5 110 8.5 {{{}}}", kind, w.fall(height)))});
                    if (w.strict->dump().overworld().entities.size() > clean.overworld().entities.size()) ++summoned;
                    w.kept(std::format("{} fell {}", kind, height), 2);
                    for (int i = 0; i < 6; ++i) w.step();
                    w.kept(std::format("{} fell {} and more", kind, height), 1);
                } catch (const std::exception& error) {
                    failures += std::string(error.what()) + "\n";
                }
                w.restore(clean);
            }
        require(failures.empty(), failures);
        require(summoned > 0, std::format("{}: no successful falling summons", w.bundle.id));
    });
}

CIRCUIT_TEST("every summoned body has its own random stream") {
    on_both([](World& w) {
        const auto clean = w.strict->dump();
        for (const std::string_view kind : {"cow", "zombie", "cod", "horse", "villager", "trident", "arrow", "snowball", "item_frame", "tnt"}) {
            w.step({w.run(std::format("summon {} 5.5 100 5.5 {{Tags:[a]}}", kind)), w.run(std::format("summon {} 9.5 100 9.5 {{Tags:[a]}}", kind)),
                    w.run("summon minecart 3.5 100 12.5 {Passengers:[{id:'minecraft:pig',NoAI:1b}]}"), w.run(std::format("summon {} 12.5 100 12.5", kind))});
            std::multiset<std::uint64_t> streams;
            const auto state = w.strict->dump();
            for (const auto& e : state.overworld().entities)
                if (e.seeded) streams.insert(static_cast<std::uint64_t>(e.own_random));
            require(state.overworld().entities.size() == 5, std::format("{} appears", kind));
            for (const auto stream : streams) require(streams.count(stream) == 1, std::format("{} shares a stream", kind));
            w.kept(kind);
            w.restore(clean);
        }
    });
}

CIRCUIT_TEST("a player can join although a summoned entity has the same identity") {
    // The official servers warn about the double identity and drop the player.
    on_both([](World& w) {
        constexpr PlayerKey late{0x6ca3be1e7b8d3220, 0xb91bb1c4d45fc336};
        for (const std::string_view kind : {"pig", "minecart", "item", "trident"}) {
            const auto clean = w.strict->dump();
            w(std::format("summon {} 8 100 8 {{UUID:[I;1822670366,2072850976,-1189367356,-731921610]{}}}", kind,
                          kind == "item" ? ",Item:{id:'minecraft:dirt',count:1}" : ""));
            require(w.strict->dump().overworld().entities.size() == 1, std::format("{} appears", kind));
            w.step({PlayerPresence{late, {8.5, 100., 8.5}}});
            w.kept(std::format("{} and a player", kind));
            w("tp @a 5 100 5");
            w(std::format("damage @e[type={},limit=1] 1", kind));
            w("damage @p 1 minecraft:player_attack by @e[type=!player,limit=1]");
            w("kill @e[type=!player]");
            w.restore(clean);
        }
    });
}

CIRCUIT_TEST("what a region holds in the Overworld it holds in the other dimensions") {
    namespace anvil = circuit::server::anvil;
    on_both([](World& w) {
        const auto clean = w.strict->dump();
        const Pack directory;
        int number = 0;
        std::string failures;
        // The bodies that come back, or why there are none.
        const auto round = [&](DimensionId level) -> std::expected<std::vector<Entity>, std::string> {
            const auto state = w.strict->dump();
            if (state.level(level).entities.empty()) return std::unexpected("no entity");
            const auto path = directory.root / std::format("world{}", ++number);
            const auto saved = anvil::export_world(state, w.bundle, path, {.expected_entity_namespace = state.entity_namespace, .write_dimensions = true});
            if (!saved) return std::unexpected(saved.error());
            const auto back = anvil::import_world(path, w.bundle, {.entity_namespace = state.entity_namespace, .read_dimensions = true});
            if (!back) return std::unexpected(back.error());
            const auto opened = circuit::storage::decode_checkpoint(Machine::image(back->state, w.bundle.id));
            if (!opened) return std::unexpected("opened: " + opened.error());
            return back->state.level(level).entities;
        };
        for (const auto& [place, level] : {std::pair{"overworld", DimensionId::overworld}, {"the_nether", DimensionId::the_nether},
                                           {"the_end", DimensionId::the_end}}) {
            std::vector<CommandBody> input;
            // A crowd of fish begins to school, which no region can hold.
            int x = 0;
            for (const std::string_view kind : {"cow", "pig", "sheep", "chicken", "endermite", "cod", "salmon", "tropical_fish", "pufferfish"})
                for (const std::string_view data : {"{NoAI:1b}", "{}"})
                    if (data == "{NoAI:1b}" || input.size() < 10)
                        input.push_back(w.run(std::format("execute in minecraft:{} run summon {} {}.5 100 8.5 {}", place, kind, ++x, data)));
            const auto given = input.size();
            w.restore(clean);
            w.step(std::move(input));
            const auto there = round(level);
            require(there.has_value(), there ? "" : std::format("{}: {}", place, there.error()));
            require(there->size() == given, std::format("{} of {} entities return in {}", there->size(), given, place));
        }
        if (!everything) return;
        std::size_t returned = 0;
        for (std::uint8_t i = 1; i < circuit::gameplay::entity_kind_count; ++i) {
            const auto kind = static_cast<EntityKind>(i);
            const std::string name(circuit::gameplay::entity_kind_name(kind));
            for (const std::string_view data : {"", " {}", " {NoAI:1b}"}) {
                std::expected<std::vector<Entity>, std::string> home;
                for (const auto& [place, level] : {std::pair{"overworld", DimensionId::overworld}, {"the_nether", DimensionId::the_nether},
                                                   {"the_end", DimensionId::the_end}}) {
                    w.restore(clean);
                    w.step({w.run(std::format("execute in minecraft:{} run summon {} 8.5 100 8.5{}", place, name, data))});
                    const auto label = std::format("{}{} in {}", name, data, place);
                    try {
                        const auto there = round(level);
                        if (level == DimensionId::overworld) {
                            home = there;
                            if (!home) break;
                            ++returned;
                            continue;
                        }
                        if (!there) failures += std::format("{}: {}\n", label, there.error());
                        else if (there->size() != home->size() || there->front().kind != kind || there->front().uuid == circuit::entity::Uuid{})
                            failures += label + ": another entity\n";
                    } catch (const std::exception& error) {
                        failures += std::format("{}: {}\n", label, error.what());
                    }
                }
            }
        }
        require(failures.empty(), failures);
        require(returned > 0, std::format("{}: no summoned entity returned from its region", w.bundle.id));
    });
}

// Every number of every saved form at the ends of its type and at the values
// that a turn can still raise.
CIRCUIT_TEST("a number of a summon that turns can still raise stays savable") {
    on_both([&](World& w) {
        w("fill 0 99 0 15 99 15 stone");
        const auto clean = w.strict->dump();
        std::set<std::string> failures;
        std::size_t taken = 0, given = 0;
        for (std::uint8_t i = 1; i < circuit::gameplay::entity_kind_count; ++i) {
            std::string_view name = circuit::gameplay::entity_kind_name(static_cast<EntityKind>(i));
            if (name.starts_with("minecraft:")) name.remove_prefix(10);
            if (!everything && !std::ranges::contains(std::array<std::string_view, 5>{"cow", "villager", "horse", "cod", "item"}, name)) continue;
            const auto form = host::saved_entity(std::format("minecraft:{}", name), Tag::compound(), w.bundle.protocol);
            if (!form) continue;
            std::vector<std::string> fields;
            for (const auto& key : form->keys()) {
                const auto type = form->find(key)->type();
                const auto put = [&](std::string value) { fields.push_back(std::format("{}:{}", key, value)); };
                if (type == TagType::byte_) for (const int v : {-128, -1, 1, 127}) put(std::format("{}b", v));
                if (type == TagType::short_) for (const int v : {-32768, -1, 1, 19, 20, 32766, 32767}) put(std::format("{}s", v));
                if (type == TagType::int_)
                    for (const std::int64_t v : {-2147483648ll, -2147483647ll, -1ll, 1ll, 299ll, 2399ll, 5999ll, 6000ll, 2147483646ll, 2147483647ll}) put(std::format("{}", v));
                if (type == TagType::long_) for (const std::string_view v : {"-9223372036854775807L", "-1L", "1L", "9223372036854775807L"}) put(std::string(v));
                if (type == TagType::float_) for (const std::string_view v : {"-1f", "0f", "0.5f", "1024f", "3.4e38f"}) put(std::string(v));
                if (type == TagType::double_) for (const std::string_view v : {"-1d", "0d", "0.5d", "1024d", "1.7e308d"}) put(std::string(v));
            }
            const auto attempt = [&](const std::vector<std::string>& some) -> std::string {
                w.restore(clean);
                try {
                    std::vector<CommandBody> input;
                    for (const auto& field : some) input.push_back(w.run(std::format("summon {} 8.5 100 8.5 {{{}}}", name, field)));
                    w.step(std::move(input));
                    if (some.size() > 1) taken += w.strict->dump().overworld().entities.size(), given += some.size();
                    w.kept("at once", 1);
                    for (int n = 0; n < 24; ++n) w.step();
                    w.kept("later", 1);
                } catch (const std::exception& error) {
                    return error.what();
                }
                return {};
            };
            if (attempt(fields).empty()) continue;
            const auto known = failures.size();
            for (const auto& field : fields)
                if (const auto why = attempt({field}); !why.empty()) failures.insert(std::format("{} {{{}}}: {}", name, field, why));
            if (failures.size() == known) failures.insert(std::string(name) + " with all fields together");
        }
        w.restore(clean);
        std::string all;
        for (const auto& line : failures) (all += line) += '\n';
        require(failures.empty(), all);
        require(taken * 4 > given, std::format("only {} of {} summons are taken", taken, given));
    });
}
} // namespace
