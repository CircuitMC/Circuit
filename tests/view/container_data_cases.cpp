// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/items.hpp>
#include <array>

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
        slots = {{gameplay::items::stone, 1}, {gameplay::items::flint_and_steel, 1}};
        require(gameplay::items::assign_damage(slots[0], bundle.protocol, 0) &&
                gameplay::items::assign_damage(slots[1], bundle.protocol, INT32_MAX), "two exceptional raw values");
        const auto raw = game.with_container({}, slots).value();
        require(game.container_of(raw) == slots && game.with_container({}, *game.container_of(raw)) == raw,
                "effective counters and exact nested bytes round-trip in a shulker");
        --slots[1].damage;
        require(!game.with_container({}, slots), "reject a raw value at odds with the effective counter");
    }
}

CIRCUIT_TEST("container placement projects the outer inventory and name independently of embedded block data") {
    using protocol::nbt::Tag;
    using protocol::nbt::TagType;
    using contracts::ComponentPatch;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto loaded = server::load_server_data(bundle, {jar, {}}).value();
        const auto& game = *loaded.game;
        const auto codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto type = codec->type_id("block_entity_data").value();
        require(type == (bundle.protocol == 769 ? 49 : 51), "block data id");
        auto embedded = Tag::compound();
        embedded.set("id", Tag::string("minecraft:diamond"));
        embedded.set("count", Tag::int_(5));
        embedded.set("Slot", Tag::byte(3));
        auto slots = Tag::list(TagType::compound);
        slots.push(std::move(embedded));
        auto tag = Tag::compound();
        tag.set("id", Tag::string("minecraft:chest"));
        tag.set("Items", std::move(slots));
        tag.set("CustomName", Tag::string(bundle.protocol == 769 ? R"("Inner")" : "Inner"));
        const auto payload = [&] {
            return ComponentPatch::make(bundle.protocol, {{type, codec->from_save(type, tag, {}).value()}}, {}, {});
        };
        const auto inner = payload();
        require(game.placed_container(inner).value().empty() && game.container_of(inner).value().empty(),
                "absent outer components override embedded item and title fields with defaults");
        const std::array<contracts::ItemStack, 1> inventory{{{gameplay::items::apple, 3}}};
        const auto named = game.with_custom_name(inner, std::string("Outer")).value();
        const auto full = game.with_container(named, inventory).value();
        const auto actual = game.container_of(full).value();
        const auto rest = game.placed_container(game.with_container(full, {}).value()).value();
        require(actual.size() == 1 && actual[0] == inventory[0] && game.custom_name_of(rest) == "Outer" &&
                rest.added().size() == 1, "only the outer item and name survive");
        tag.set("LootTable", Tag::string("lab:unknown"));
        require(!game.placed_container(payload()), "unsupported active properties are refused");
        require(!game.placed_container(ComponentPatch::make(bundle.protocol, {{type, {std::byte{0}}}}, {}, {})),
                "invalid block data is refused");
    }
}

CIRCUIT_TEST("crossbow callbacks retain full charge lists and mark only selected ammunition") {
    using contracts::ComponentPatch;
    using contracts::ItemStack;
    namespace items = gameplay::items;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto loaded = server::load_server_data(bundle, {jar, {}}).value();
        const auto& game = *loaded.game;
        const auto ctx = server::component_context(bundle, loaded.registries);
        const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.protocol);
        require(game.crossbow.quick_charge && game.crossbow.multishot && game.crossbow.piercing &&
                game.crossbow.quick_charge == ctx.id_of("enchantment", "minecraft:quick_charge") &&
                game.crossbow.multishot == ctx.id_of("enchantment", "minecraft:multishot") &&
                game.crossbow.piercing == ctx.id_of("enchantment", "minecraft:piercing"), "active enchantment ids");
        const auto type = codec.type_id("charged_projectiles").value();
        const auto marker = codec.type_id("intangible_projectile").value();
        const auto removed = ComponentPatch::make(bundle.protocol, {}, {type}, {});
        const auto unloaded = game.charged_projectiles_of({});
        require(unloaded && unloaded->empty() && game.charged_projectiles_of(removed) == unloaded,
                "both absent and removed charges allow loading");
        ItemStack source{items::spectral_arrow, 3, 0, ComponentPatch::make(bundle.protocol, {}, {marker}, {})};
        require(items::assign_damage(source, bundle.protocol, 41), "raw inert damage");
        const auto marked = game.with_intangible_projectile(source).value();
        require(marked.item == source.item && marked.count == source.count && items::raw_damage(marked) == 41 &&
                source.components.removed().size() == 1 && marked.components.removed().empty() &&
                marked.components.added().size() == 2 && marked.components.added().back().type == marker &&
                marked.components.added().back().value == protocol::Bytes{std::byte{10}, std::byte{0}} &&
                game.with_intangible_projectile(marked) == marked, "empty marker, stable replacement and no source mutation");
        const auto stone = game.with_intangible_projectile({items::stone, 2}).value();
        require(game.intangible_projectile_of(marked.components) && game.intangible_projectile_of(stone.components) &&
                !game.intangible_projectile_of({}) && !game.intangible_projectile_of(source.components),
                "marker on any item, absent by default and after removal");
        const auto wrong = ComponentPatch::make(bundle.protocol == 769 ? 772 : 769,
                                                {stone.components.added().front()}, {}, {});
        require(!game.intangible_projectile_of(wrong), "the protocol owns the marker id");
        std::vector<ItemStack> shots(257, ItemStack{items::arrow, 1});
        shots.front() = {items::stone, 99};
        shots[2] = {items::flint_and_steel, 2, 11};
        shots.back() = marked;
        const auto loaded_patch = game.with_charged_projectiles(removed, shots).value();
        require(loaded_patch.removed().empty() && game.charged_projectiles_of(loaded_patch) == shots &&
                game.with_charged_projectiles(loaded_patch, {})->empty(), "reload, loose child counts and discharge");
        require(!game.with_bundle({}, shots) && !game.with_container({}, shots), "other list limits remain in force");
        shots.resize(4096);
        std::fill(shots.begin(), shots.end(), ItemStack{items::arrow, 1});
        require(game.charged_projectiles_of(game.with_charged_projectiles({}, shots).value()) == shots, "aggregate slot budget");
        shots.push_back(shots.front());
        require(!game.with_charged_projectiles({}, shots), "reject a list above the slot budget");
        shots = {{items::arrow, 100}};
        require(!game.with_charged_projectiles({}, shots), "count exceeds the component maximum");
        shots = {{}};
        require(!game.with_charged_projectiles({}, shots) && !game.with_intangible_projectile({}), "no empty children");
        const auto foreign = ComponentPatch::make(bundle.protocol == 769 ? 772 : 769, {}, {marker}, {});
        require(!game.charged_projectiles_of(foreign) && !game.with_charged_projectiles(foreign, {}) &&
                !game.with_intangible_projectile({items::arrow, 1, 0, foreign}), "foreign registry refused");
        const auto hole = ComponentPatch::make(bundle.protocol, {{type, {std::byte{1}, std::byte{0}}}}, {}, {});
        const auto tail = ComponentPatch::make(bundle.protocol, {{type, {std::byte{0}, std::byte{0}}}}, {}, {});
        require(!game.charged_projectiles_of(hole) && !game.charged_projectiles_of(tail),
                "malformed charges never count as unloaded");
        const auto bad = ComponentPatch::make(bundle.protocol, {{marker, {std::byte{10}, std::byte{1}}}}, {}, {});
        require(!game.intangible_projectile_of(bad) && !game.with_intangible_projectile({items::arrow, 1, 0, bad}),
                "a malformed marker cannot take effect or be erased");
    }
}
} // namespace
} // namespace circuit::test
