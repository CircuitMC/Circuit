// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/adventure.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/game_data.hpp>

namespace {
using namespace circuit;
using namespace circuit::gameplay;
using contracts::ComponentPatch;
using contracts::ItemStack;
using test::require;

std::vector<std::byte> bytes(std::initializer_list<unsigned> raw) {
    std::vector<std::byte> out;
    for (const auto value : raw) out.push_back(static_cast<std::byte>(value));
    return out;
}

ItemStack tool(int protocol, std::uint16_t type, std::vector<std::byte> data) {
    const auto item = type == 12 ? items::diamond_pickaxe : items::stone;
    return {item, 1, 0, ComponentPatch::make(protocol, {{type, std::move(data)}}, {}, {})};
}

template <class F>
void both(F run) {
    for (auto release : {"java-1.21.4", "java-1.21.8"})
        run(**contracts::BundleRegistry::select_for_replay(release, contracts::portal_rules));
}

CIRCUIT_TEST("adventure tool permissions match the clicked block and the selected action") {
    both([](const auto& v) {
        const bool old = v.protocol == 769;
        const auto dirt = BlockState::registered(registry::block(*registry::find_block(v.game_version, "dirt")).default_state);
        // The value of each item component in a set-slot packet.
        const auto pick = tool(v.protocol, 12, old ? bytes({1,1,2,1,0,0,1}) : bytes({1,1,2,1,0,0,0,0}));
        const auto place = tool(v.protocol, 11, old ? bytes({1,1,2,9,0,0,1}) : bytes({1,1,2,9,0,0,0,0}));
        const auto glass = tool(v.protocol, 11, old ? bytes({1,1,2,101,0,0,1}) : bytes({1,1,2,101,0,0,0,0}));
        require(adventure::can_break(v, pick, blocks::stone()) && !adventure::can_break(v, pick, dirt) &&
                !adventure::can_place_on(v, pick, blocks::stone()), "break only stone");
        require(adventure::can_place_on(v, place, dirt) && !adventure::can_break(v, place, dirt) &&
                !adventure::can_place_on(v, glass, dirt) && adventure::can_place_on(v, glass, blocks::glass()),
                "place on dirt or glass according to the held item");
    });
}

CIRCUIT_TEST("adventure alternatives join block sets and keep each releases block order") {
    both([](const auto& v) {
        const bool old = v.protocol == 769;
        const auto either = old ? bytes({2,1,3,9,1,0,0,1,2,242,1,0,0,0})
                                : bytes({2,1,3,9,1,0,0,0,0,1,2,245,1,0,0,0,0});
        const auto pick = tool(v.protocol, 12, either);
        require(adventure::can_break(v, pick, blocks::stone()) &&
                adventure::can_break(v, pick, blocks::lever()) && adventure::can_break(v, pick, blocks::lever(true)) &&
                !adventure::can_break(v, pick, blocks::glass()), "nested OR with a two-byte block ID");
        auto other = either;
        other.at(old ? 9 : 11) = old ? std::byte{245} : std::byte{242};
        require(!adventure::can_break(v, tool(v.protocol, 12, other), blocks::lever()), "foreign lever ID");
    });
}

CIRCUIT_TEST("adventure components must consume every clause without unknown restrictions") {
    both([](const auto& v) {
        const auto accepts = [&](const auto& data) {
            return adventure::can_break(v, tool(v.protocol, 12, data), blocks::stone());
        };
        const bool old = v.protocol == 769;
        const auto data = old ? bytes({2,1,2,1,0,0,1,2,9,0,0,1}) : bytes({2,1,2,1,0,0,0,0,1,2,9,0,0,0,0});
        require(accepts(data), "first match");
        auto prefix = data;
        do {
            prefix.pop_back();
            require(!accepts(prefix), "truncated component");
        } while (!prefix.empty());
        auto longer = data;
        longer.push_back(std::byte{0});
        require(!accepts(longer), "trailing byte");
        for (std::size_t i = old ? 6 : 8; i < data.size(); ++i) {
            auto bad = data;
            bad[i] = std::byte{255};
            require(!accepts(bad), "malformed or unsupported second predicate or tooltip");
        }
        for (auto bad : {bytes({1,1,0,1,'a',0,0}), bytes({1,2,0,0}), bytes({1,1,2,1,0,10,0}),
                         bytes({1,1,2,1,2,0,0}), bytes({1,1,3,1,255,127,0,0}), bytes({1,1,2,129,0,0,0}),
                         bytes({129,0,1,2,1,0,0}), bytes({128,128,128,1,1,2,1,0,0})}) {
            bad.insert(bad.end(), old ? 1 : 2, std::byte{0});
            require(!accepts(bad), "unbound tag, invalid flags, NBT, unknown IDs or oversized VarInts");
        }
    });
}

CIRCUIT_TEST("adventure checks deny absent or foreign patches and unavailable targets") {
    both([](const auto& v) {
        const auto data = v.protocol == 769 ? bytes({1,1,2,1,0,0,1}) : bytes({1,1,2,1,0,0,0,0});
        const auto held = tool(v.protocol, 12, data);
        auto missing = held;
        missing.count = 0;
        auto removed = held;
        removed.components = ComponentPatch::make(v.protocol, {}, {12}, {});
        for (const auto& stack : {missing, removed, ItemStack{items::stone, 1}, tool(v.protocol == 769 ? 772 : 769, 12, data)})
            require(!adventure::can_break(v, stack, blocks::stone()), "no matching active patch");
        for (const auto cell : {blocks::air(), BlockState::unloaded_sentinel(), blocks::stone().with_level(1)})
            require(!adventure::can_break(v, held, cell), "not a breakable target");
        auto foreign = v;
        foreign.schema.content_release = v.protocol == 769 ? "1.21.8" : "1.21.4";
        require(!adventure::can_break(foreign, held, blocks::stone()), "inconsistent version binding");
    });
}

CIRCUIT_TEST("adventure property clauses narrow only their own block alternatives") {
    both([](const auto& v) {
        const bool old = v.protocol == 769;
        const auto log = *registry::find_block(v.game_version, "oak_log");
        const auto axis = [=](std::string value) {
            const registry::Property p[]{{"axis", std::move(value)}};
            return BlockState::registered(*registry::state_of(log, p));
        };
        auto data = bytes({1,1,3,1,49,1,1,4,'a','x','i','s',1,1,'x',0});
        if (old) data.push_back(std::byte{1});
        else data.insert(data.end(), 2, std::byte{0});
        const auto held = tool(v.protocol, 11, data);
        require(adventure::can_place_on(v, held, axis("x")) && !adventure::can_place_on(v, held, axis("y")) &&
                !adventure::can_place_on(v, held, blocks::stone()), "exact property on a direct holder list");
        auto either = bytes({2,1,2,49,1,1,4,'a','x','i','s',1,1,'y',0});
        if (!old) either.insert(either.end(), 2, std::byte{0});
        either.insert(either.end(), data.begin() + 1, data.end());
        const auto pick = tool(v.protocol, 12, either);
        require(adventure::can_break(v, pick, axis("x")) && adventure::can_break(v, pick, axis("y")) &&
                !adventure::can_break(v, pick, axis("z")), "second alternative still applies after the first mismatch");
    });
}

CIRCUIT_TEST("adventure ranges use optional inclusive bounds in the property domain") {
    both([](const auto& v) {
        const bool old = v.protocol == 769;
        const auto range = [&](std::initializer_list<unsigned> raw) {
            auto data = bytes({1,1,2,old ? 222u : 229u,6,1,1,5,'l','e','v','e','l',0});
            for (const auto b : raw) data.push_back(static_cast<std::byte>(b));
            data.push_back(std::byte{0});
            if (old) data.push_back(std::byte{1});
            else data.insert(data.end(), 2, std::byte{0});
            return tool(v.protocol, 11, data);
        };
        require(adventure::can_place_on(v, range({0,0}), blocks::composter(4)), "both endpoints absent");
        const auto both_ends = range({1,1,'3',1,1,'5'});
        for (int n = 0; n <= 8; ++n) {
            const auto block = blocks::composter(n);
            require(adventure::can_place_on(v, both_ends, block) == (n >= 3 && n <= 5) &&
                    adventure::can_place_on(v, range({1,1,'4',0}), block) == (n >= 4) &&
                    adventure::can_place_on(v, range({0,1,1,'4'}), block) == (n <= 4), "composter level");
        }
        for (const auto& bad : {range({2,1,'3',0}), range({0,2}), range({1,1,'5',1,1,'3'}),
                                range({0,1,1,'9'}), range({1,2,'0','3',0}), range({1,1,'x',0})})
            require(!adventure::can_place_on(v, bad, blocks::composter(4)), "malformed, unsupported or impossible bounds");
        auto shortened = both_ends.components.added()[0].value;
        do {
            shortened.pop_back();
            require(!adventure::can_place_on(v, tool(v.protocol, 11, shortened), blocks::composter(4)), "truncated range");
        } while (!shortened.empty());
    });
}

std::vector<std::byte> tagged_set(bool old, std::string_view name, bool require_x = false) {
    auto data = bytes({1,1,0});
    require(name.size() < 128, "one-byte length in this fixture");
    data.push_back(static_cast<std::byte>(name.size()));
    for (const char c : name) data.push_back(static_cast<std::byte>(c));
    if (require_x) {
        const auto axis = bytes({1,1,4,'a','x','i','s',1,1,'x'});
        data.insert(data.end(), axis.begin(), axis.end());
    } else data.push_back(std::byte{0});
    data.push_back(std::byte{0});
    if (old) data.push_back(std::byte{1});
    else data.insert(data.end(), 2, std::byte{0});
    return data;
}

CIRCUIT_TEST("adventure block tags use the selected pack and narrow each named set by state") {
    both([](const auto& v) {
        const bool old = v.protocol == 769;
        const auto log = *registry::find_block(v.game_version, "oak_log");
        const registry::Property x[]{{"axis", "x"}};
        const auto sideways = BlockState::registered(*registry::state_of(log, x));
        const auto upright = BlockState::registered(registry::block(log).default_state);
        GameData data;
        data.block_tag_protocol = v.protocol;
        data.block_tags["sample:wood/floor"] = {log};
        const auto pick = tool(v.protocol, 12, tagged_set(old, "sample:wood/floor"));
        const auto place = tool(v.protocol, 11, tagged_set(old, "sample:wood/floor", true));
        require(adventure::can_break(v, pick, upright, &data) && adventure::can_break(v, pick, sideways, &data) &&
                !adventure::can_break(v, pick, blocks::stone(), &data) &&
                !adventure::can_place_on(v, pick, sideways, &data), "tag membership does not change the action");
        require(adventure::can_place_on(v, place, sideways, &data) && !adventure::can_place_on(v, place, upright, &data),
                "only sideways logs match the state condition");
        data.block_tag_protocol = old ? 772 : 769;
        require(!adventure::can_break(v, pick, upright, &data) && !adventure::can_break(v, pick, upright),
                "foreign or absent data cannot resolve the tag");
    });
}

CIRCUIT_TEST("adventure block tags require a complete bound predicate even after an explicit match") {
    both([](const auto& v) {
        const bool old = v.protocol == 769;
        GameData data;
        data.block_tag_protocol = v.protocol;
        data.block_tags["demo:empty"] = {};
        data.block_tags["demo:solid"] = {*registry::find_block(v.game_version, "glass")};
        const auto either = [&](std::string_view name) {
            auto raw = old ? bytes({2,1,2,1,0,0}) : bytes({2,1,2,1,0,0,0,0});
            auto tag = tagged_set(old, name);
            raw.insert(raw.end(), tag.begin() + 1, tag.end());
            return raw;
        };
        const auto accepts = [&](const auto& raw, BlockState state) {
            return adventure::can_break(v, tool(v.protocol, 12, raw), state, &data);
        };
        auto raw = either("demo:solid");
        require(accepts(raw, blocks::glass()) && accepts(raw, blocks::stone()) &&
                accepts(either("demo:empty"), blocks::stone()) && !accepts(either("demo:empty"), blocks::glass()),
                "a known tag contributes an alternative");
        for (const auto invalid : {"", "demo:missing", "demo:Solid", "#demo:solid", "demo:solid/", "solid"})
            require(!accepts(either(invalid), blocks::stone()), "unknown second tag");
        const auto prefix = old ? 6u : 8u;
        for (const auto length : {0u, 9u, 11u, 127u, 255u}) {
            auto bad = raw;
            bad[prefix + 2] = static_cast<std::byte>(length);
            require(!accepts(bad, blocks::stone()), "invalid tag length");
        }
        do {
            raw.pop_back();
            require(!accepts(raw, blocks::stone()), "truncated second predicate");
        } while (!raw.empty());
    });
}

// One block predicate without its trailing NBT and data-component
// restrictions. The caller supplies the complete holder and state fields.
std::vector<std::byte> clause(const auto& v, std::vector<std::byte> fields) {
    fields.push_back(std::byte{0});
    if (v.protocol == 772) fields.insert(fields.end(), 2, std::byte{0});
    return fields;
}

std::vector<std::byte> alternatives(const auto& v, std::initializer_list<std::vector<std::byte>> clauses) {
    auto data = bytes({static_cast<unsigned>(clauses.size())});
    for (const auto& entry : clauses) data.insert(data.end(), entry.begin(), entry.end());
    if (v.protocol == 769) data.push_back(std::byte{1});
    return data;
}

CIRCUIT_TEST("adventure absent holder and empty state filters differ from explicit empty sets") {
    both([](const auto& v) {
        const auto any = clause(v, bytes({0,0}));
        const auto no_properties = clause(v, bytes({0,1,0}));
        const auto none = clause(v, bytes({1,1,0}));
        for (const auto& fields : {any, no_properties}) {
            const auto raw = alternatives(v, {fields});
            require(adventure::can_place_on(v, tool(v.protocol, 11, raw), blocks::stone()) &&
                    adventure::can_break(v, tool(v.protocol, 12, raw), blocks::glass()), "unrestricted action");
        }
        const auto glass = clause(v, bytes({1,2,101,1,0}));
        require(adventure::can_place_on(v, tool(v.protocol, 11, alternatives(v, {glass})), blocks::glass()) &&
                !adventure::can_place_on(v, tool(v.protocol, 11, alternatives(v, {glass})), blocks::stone()),
                "empty properties retain the selected block");
        for (const auto& raw : {alternatives(v, {}), alternatives(v, {none})})
            require(!adventure::can_break(v, tool(v.protocol, 12, raw), blocks::stone()), "no matching entry");
        const auto pick = tool(v.protocol, 12, alternatives(v, {any}));
        for (const auto cell : {blocks::air(), blocks::cave_air(), blocks::void_air(), BlockState::unloaded_sentinel()})
            require(!adventure::can_break(v, pick, cell), "unrestricted predicates still need a target");
        if (v.protocol == 769) {
            const auto new_block = registry::find_block("1.21.8", "cactus_flower");
            const auto cell = BlockState::registered(registry::block(new_block.value()).default_state);
            require(BlockState::decode(cell.raw()) && !registry::to_wire(v.game_version, cell.registry_state()) &&
                    !adventure::can_break(v, pick, cell), "foreign state cannot satisfy a wildcard");
        }
    });
}

CIRCUIT_TEST("adventure state only filters require every property even without numeric bounds") {
    both([](const auto& v) {
        const auto log = *registry::find_block(v.game_version, "oak_log");
        const registry::Property x[]{{"axis", "x"}};
        const auto cell = BlockState::registered(*registry::state_of(log, x));
        const auto axis = clause(v, bytes({0,1,1,4,'a','x','i','s',0,0,0}));
        const auto east = clause(v, bytes({0,1,1,4,'a','x','i','s',1,1,'x'}));
        const auto upright = clause(v, bytes({0,1,1,4,'a','x','i','s',1,1,'y'}));
        const auto range = clause(v, bytes({0,1,1,4,'a','x','i','s',0,1,1,'x',1,1,'y'}));
        const auto reversed = clause(v, bytes({0,1,1,4,'a','x','i','s',0,1,1,'z',1,1,'x'}));
        const auto level = clause(v, bytes({0,1,1,5,'l','e','v','e','l',0,1,1,'3',1,1,'5'}));
        const auto allow = [&](const auto& raw, BlockState block) {
            return adventure::can_place_on(v, tool(v.protocol, 11, raw), block);
        };
        require(allow(alternatives(v, {axis}), cell) && !allow(alternatives(v, {axis}), blocks::stone()) &&
                allow(alternatives(v, {range}), cell) && !allow(alternatives(v, {reversed}), cell), "required axis");
        const auto either = alternatives(v, {upright, east, level});
        require(allow(either, cell) && allow(either, blocks::composter(4)) && !allow(either, blocks::composter(6)) &&
                !allow(either, blocks::stone()), "OR joins complete clauses");
        const auto all = clause(v, bytes({0,1,2,4,'a','x','i','s',1,1,'x',4,'h','a','l','f',1,3,'t','o','p'}));
        require(!allow(alternatives(v, {all}), cell), "all constraints must hold on the same state");
    });
}

CIRCUIT_TEST("an unrestricted adventure alternative cannot bypass unsupported or malformed restrictions") {
    both([](const auto& v) {
        const auto any = clause(v, bytes({0,0}));
        const auto allow = [&](const auto& raw) {
            return adventure::can_break(v, tool(v.protocol, 12, raw), blocks::stone());
        };
        const auto duplicate = clause(v, bytes({0,1,2,4,'a','x','i','s',1,1,'x',4,'a','x','i','s',1,1,'x'}));
        for (const auto& bad : {duplicate, bytes({0,0,1,1,0}), clause(v, bytes({2,0})), clause(v, bytes({0,2})),
                                bytes({0,0,0,1,3,128,0,0}), bytes({0,0,0,0,1,0})})
            require(!allow(alternatives(v, {any, bad})), "deny the entire component");
        require(!allow(v.protocol == 769 ? bytes({1,0,0,0,0,0}) : bytes({1,0,0,0,1})), "wrong protocol");
        auto prefix = alternatives(v, {any, clause(v, bytes({0,1,1,4,'a','x','i','s',0,0,0}))});
        require(allow(prefix), "complete disjunction");
        do {
            prefix.pop_back();
            require(!allow(prefix), "partial disjunction");
        } while (!prefix.empty());
    });
}

CIRCUIT_TEST("a well formed adventure NBT clause is independent of other alternatives") {
    both([](const auto& v) {
        const auto allow = [&](const auto& raw) {
            return adventure::can_place_on(v, tool(v.protocol, 11, raw), blocks::stone());
        };
        const auto stone = clause(v, bytes({1,2,1,0}));
        const auto glass = clause(v, bytes({1,2,101,0}));
        for (auto restricted : {bytes({0,0,1,10,0}), bytes({0,0,1,10,1,0,7,'E','x','a','m','p','l','e',1,0}),
                                bytes({0,0,1,10,9,0,1,'n',10,0,0,0,1,1,0,1,'a',1,0,0})}) {
            if (v.protocol == 772) restricted.insert(restricted.end(), 2, std::byte{0});
            require(!allow(alternatives(v, {restricted})) && !allow(alternatives(v, {glass, restricted})),
                    "no block entity data for this clause");
            require(allow(alternatives(v, {restricted, stone})) && allow(alternatives(v, {stone, restricted})),
                    "a different clause can still grant permission");
            auto raw = alternatives(v, {stone, restricted});
            do {
                raw.pop_back();
                require(!allow(raw), "a matching prefix cannot bypass a truncated NBT condition");
            } while (!raw.empty());
        }
    });
}

CIRCUIT_TEST("adventure rejects invalid and duplicate NBT even after matching the target") {
    both([](const auto& v) {
        const auto any = clause(v, bytes({0,0}));
        for (auto bad : {bytes({0,0,10,0}), bytes({0,0,2,10,0}), bytes({0,0,1,0}), bytes({0,0,1,1,0}),
                         bytes({0,0,1,10,1,0,1,'x',1,1,0,1,'x',2,0}),
                         bytes({0,0,1,10,7,0,1,'x',255,255,255,255,0}),
                         bytes({0,0,1,10,9,0,1,'x',10,0,0,0,1,1,0,1,'k',1,1,0,1,'k',1,0,0}),
                         bytes({0,0,1,10,13,0,0})}) {
            if (v.protocol == 772) bad.insert(bad.end(), 2, std::byte{0});
            const auto held = tool(v.protocol, 12, alternatives(v, {any, bad}));
            require(!adventure::can_break(v, held, blocks::stone()), "malformed NBT condition");
        }
    });
}

CIRCUIT_TEST("an exact damage matcher on 772 preserves the enclosing block predicate") {
    both([](const auto& v) {
        const auto allow = [&](const auto& raw) {
            return adventure::can_break(v, tool(v.protocol, 12, raw), blocks::glass());
        };
        const auto any = clause(v, bytes({0,0}));
        for (const auto& damage : {bytes({0,0,0,1,3,1,0}), bytes({0,0,0,1,3,128,1,0}),
                                   bytes({0,0,1,10,0,1,3,1,0})}) {
            const bool empty_nbt = damage.at(2) == std::byte{1};
            require(allow(alternatives(v, {damage})) == (v.protocol == 772 && !empty_nbt),
                    "the empty NBT condition still excludes glass");
            require(allow(alternatives(v, {any, damage})) == (v.protocol == 772) &&
                    allow(alternatives(v, {damage, any})) == (v.protocol == 772), "protocol-specific alternative");
        }
        for (const auto& invalid : {bytes({0,0,0,1,3,128,0,0}), bytes({0,0,0,1,3,255,255,255,255,15,0}),
                                    bytes({0,0,0,2,3,1,3,2,0}), bytes({0,0,0,1,255,1,0}), bytes({0,0,0,0,1,0})})
            require(!allow(alternatives(v, {any, invalid})), "unreadable component matchers");
    });
}

CIRCUIT_TEST("772 validates exact damage for placing and digging without bypassing the block set") {
    const auto& v = **contracts::BundleRegistry::select_for_replay("java-1.21.8", contracts::portal_rules);
    for (const auto& raw : {bytes({1,0,0,0,1,3,0,0}), bytes({1,0,0,0,1,3,1,0}),
                            bytes({1,0,0,0,1,3,7,0}), bytes({1,0,0,0,1,3,130,1,0})}) {
        require(adventure::can_place_on(v, tool(772, 11, raw), blocks::stone()) &&
                adventure::can_break(v, tool(772, 12, raw), blocks::stone()), "single damage matcher");
    }
    auto glass = bytes({1,1,2,101,0,0,1,3,1,0});
    require(!adventure::can_place_on(v, tool(772, 11, glass), blocks::stone()) &&
            adventure::can_place_on(v, tool(772, 11, glass), blocks::glass()), "wrong holder remains excluded");
    while (!glass.empty()) {
        glass.pop_back();
        require(!adventure::can_place_on(v, tool(772, 11, glass), blocks::glass()), "truncated matcher");
    }
}

CIRCUIT_TEST("772 distinguishes empty block entity data predicates from required data values") {
    const auto& v = **contracts::BundleRegistry::select_for_replay("java-1.21.8", contracts::portal_rules);
    for (const auto material : {"spawner", "beehive"}) {
        const auto state = BlockState::registered(registry::block(*registry::find_block(v.game_version, material)).default_state);
        for (const auto& raw : {bytes({1,0,0,1,10,0,0,0}), bytes({1,0,0,1,10,0,1,3,1,0})}) {
            const auto held = tool(772, 11, raw);
            require(adventure::can_place_on(v, held, state) && !adventure::can_place_on(v, held, blocks::stone()),
                    "registered block entity is required, including with a damage matcher");
        }
        const auto named = bytes({0,0,1,10,1,0,1,'x',1,0,1,3,1,0});
        const auto any = clause(v, bytes({0,0}));
        require(!adventure::can_place_on(v, tool(772, 11, alternatives(v, {named})), state) &&
                adventure::can_place_on(v, tool(772, 11, alternatives(v, {named, any})), state),
                "a value needs actual block entity data but does not defeat another alternative");
    }
}

} // namespace
