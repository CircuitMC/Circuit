// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/gameplay/items.hpp>
#include <charconv>

namespace circuit::test {
namespace {
using contracts::ComponentPatch;
using contracts::ItemStack;
using gameplay::EntityKind;
using gameplay::FishPayload;
using protocol::nbt::Tag;

ComponentPatch recorded_bucket(const protocol::ComponentCodec& codec, std::string_view hex) {
    protocol::Bytes bytes;
    while (!hex.empty()) {
        unsigned n{};
        require(hex.size() >= 2, "two hex digits");
        const auto [pos, ec] = std::from_chars(hex.data(), hex.data() + 2, n, 16);
        require(ec == std::errc{} && pos == hex.data() + 2, "valid component hex");
        bytes.push_back(static_cast<std::byte>(n));
        hex.remove_prefix(2);
    }
    protocol::Reader reader(bytes);
    const auto result = codec.read(reader, {});
    require(result && !result->damage && !reader.remaining(), "canonical captured item patch");
    return result->rest;
}

CIRCUIT_TEST("caught fish match both servers' plain and named hand slots and restore only carried traits") {
    // Component patch bytes from four species, each caught once in the
    // main hand and once with an explicit name and traits in the off hand.
    constexpr std::string_view records[2][8] = {
        {"0100300a0500064865616c74684040000000",
         "0200050a080005636f6c6f720005677265656e080004746578740006427562626c650100066974616c6963010030"
         "0a0100094e6f47726176697479010500064865616c74683fe0000001000653696c656e740101000c496e76756c6e"
         "657261626c65010100044e6f414901010007476c6f77696e670100",
         "0100300a0800047479706500066d656469756d0500064865616c74684040000000",
         "0200050a080005636f6c6f720005677265656e080004746578740006427562626c650100066974616c6963010030"
         "0a0100094e6f47726176697479010500064865616c74683fe0000001000653696c656e740101000c496e76756c6e"
         "657261626c65010100044e6f414901010007476c6f77696e67010800047479706500056c6172676500",
         "0100300a0300104275636b657456617269616e74546167030504000500064865616c74684040000000",
         "0200050a080005636f6c6f720005677265656e080004746578740006427562626c650100066974616c6963010030"
         "0a0100094e6f47726176697479010300104275636b657456617269616e74546167070101010500064865616c7468"
         "3fe0000001000653696c656e740101000c496e76756c6e657261626c65010100044e6f414901010007476c6f7769"
         "6e670100",
         "0100300a0500064865616c74684040000000",
         "0200050a080005636f6c6f720005677265656e080004746578740006427562626c650100066974616c6963010030"
         "0a0100094e6f47726176697479010500064865616c74683fe0000001000653696c656e740101000c496e76756c6e"
         "657261626c65010100044e6f414901010007476c6f77696e670100"},
        {"0100320a0500064865616c74684040000000",
         "0200050a080005636f6c6f720005677265656e080004746578740006427562626c650100066974616c6963010032"
         "0a0100094e6f47726176697479010500064865616c74683fe0000001000653696c656e740101000c496e76756c6e"
         "657261626c65010100044e6f414901010007476c6f77696e670100",
         "0200320a0500064865616c746840400000004d02",
         "0300050a080005636f6c6f720005677265656e080004746578740006427562626c650100066974616c6963010032"
         "0a0100094e6f47726176697479010500064865616c74683fe0000001000653696c656e740101000c496e76756c6e"
         "657261626c65010100044e6f414901010007476c6f77696e6701004d02",
         "0400320a0500064865616c746840400000004f8106500e5100",
         "0500050a080005636f6c6f720005677265656e080004746578740006427562626c650100066974616c6963010032"
         "0a0100094e6f47726176697479010500064865616c74683fe0000001000653696c656e740101000c496e76756c6e"
         "657261626c65010100044e6f414901010007476c6f77696e6701004f810250015107",
         "0100320a0500064865616c74684040000000",
         "0200050a080005636f6c6f720005677265656e080004746578740006427562626c650100066974616c6963010032"
         "0a0100094e6f47726176697479010500064865616c74683fe0000001000653696c656e740101000c496e76756c6e"
         "657261626c65010100044e6f414901010007476c6f77696e670100"}
    };
    constexpr EntityKind kinds[]{EntityKind::cod, EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish};
    constexpr std::uint16_t buckets[]{gameplay::items::cod_bucket, gameplay::items::salmon_bucket,
                                      gameplay::items::tropical_fish_bucket, gameplay::items::pufferfish_bucket};
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const bool modern = bundle.protocol == 772;
        const auto jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto loaded = server::load_server_data(bundle, {jar, {}}).value();
        const auto& game = *loaded.game;
        const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.protocol);
        require(game.fill_fish_bucket && game.load_fish_bucket, "both directions installed");
        protocol::Writer encoded;
        auto text = Tag::compound();
        text.set("text", Tag::string("Bubble"));
        text.set("italic", Tag::boolean(true));
        text.set("color", Tag::string("green"));
        protocol::nbt::write_network(encoded, protocol::nbt::canonical(text));
        const auto name = ComponentPatch::make(bundle.protocol, {{5, encoded.take()}}, {}, {});
        require(game.fill_amphibian_bucket && game.load_amphibian_bucket, "amphibian codecs installed");
        for (int variant = -1; variant <= 4; ++variant) {
            using namespace contracts::wildlife;
            const bool axolotl = variant >= 0;
            gameplay::Entity original{axolotl ? EntityKind::axolotl : EntityKind::tadpole};
            auto& m = original.mob();
            m.no_ai = m.silent = m.no_gravity = m.invulnerable = true;
            m.health = 4.25f;
            auto& p = m.edit_equipped().profile;
            p.age = axolotl ? -34 : 75;
            if (axolotl) {
                as<Axolotl>(p).variant = static_cast<std::uint8_t>(variant);
                as<Axolotl>(p).hunting = 321;
            }
            require(original.set_animal_name(name, false), "named specimen");
            const auto item = game.fill_amphibian_bucket(original);
            require(item && item->item == (axolotl ? gameplay::items::axolotl_bucket : gameplay::items::tadpole_bucket),
                    "filled bucket species");
            int variants{};
            for (const auto& part : item->components.added()) {
                const auto key = codec.type_name(part.type);
                if (key == "axolotl/variant") {
                    ++variants;
                    const auto saved = codec.to_save(part.type, part.value, {});
                    require(saved && (variant != 3 || saved->text() == "cyan"), "component color");
                    require(codec.from_save(part.type, *saved, {}).value() == part.value, "color round trip");
                } else if (key == "bucket_entity_data") {
                    const auto data = codec.to_save(part.type, part.value, {});
                    require(data && static_cast<bool>(data->find("Variant")) == (axolotl && !modern), "legacy color");
                    require(data->find("Age") && data->find("Age")->integer() == p.age, "both ages");
                }
            }
            require(variants == int(axolotl && modern), "modern color component");
            gameplay::Entity restored{original.kind};
            require(game.load_amphibian_bucket(*item, restored), "decode");
            const auto& after = restored.mob().equipped().profile;
            require(restored.mob().health == 4.25f && restored.mob().no_ai && restored.mob().no_gravity &&
                    restored.mob().invulnerable && restored.mob().silent && after.age == p.age &&
                    restored.animal_name() == name, "surviving bucket fields");
            if (axolotl) require(as<Axolotl>(after).variant == variant && as<Axolotl>(after).hunting == 321 &&
                                  as<Axolotl>(after).from_bucket, "color, hunting and persistence");
            else require(as<Tadpole>(after).from_bucket, "released tadpole");
            require(game.fill_amphibian_bucket(restored) == item, "canonical recapture");
            gameplay::Entity other{axolotl ? EntityKind::tadpole : EntityKind::axolotl};
            require(!game.load_amphibian_bucket(*item, other), "species mismatch");
        }

        for (std::size_t i = 0; i < std::size(kinds); ++i) {
            for (bool rich : {false, true}) {
                const auto kind = kinds[i];
                FishPayload fish;
                fish.no_ai = fish.no_gravity = fish.invulnerable = fish.silent = fish.glowing = rich;
                fish.health = rich ? 1.75f : 3.f;
                fish.persistent = rich;
                if (kind == EntityKind::salmon) fish.variant = rich || modern ? 2 : 1;
                if (kind == EntityKind::tropical_fish) fish.variant = rich ? 117506305 : modern ? 918273 : 50660352;
                if (kind == EntityKind::pufferfish && rich) fish.puff = 2;
                const auto label = rich ? name : ComponentPatch{};
                const auto captured = game.fill_fish_bucket(kind, fish, label);
                const auto expected = recorded_bucket(codec, records[modern][2 * i + rich]);
                require(captured && *captured == ItemStack{buckets[i], 1, 0, expected}, "actual slot components");
                EntityKind released{};
                FishPayload body{};
                ComponentPatch title;
                std::uint32_t mask = 9;
                require(game.load_fish_bucket(*captured, released, body, title, mask), "release");
                fish.puff = 0;
                fish.persistent = false;
                fish.from_bucket = true;
                require(released == kind && body == fish && title == label && !mask, "only the bucket fields return");
                const auto item = game.fill_fish_bucket(released, body, title);
                require(item == captured, "the second catch is stable");
            }
        }
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const auto context = circuit::server::component_context(bundle, loaded.registries);
        const auto parse = [&](std::string_view argument) {
            const auto result = circuit::server::item_argument(argument, tables, codec, context);
            require(result && result->consumed == argument.size(), argument);
            return result->stack;
        };
        EntityKind kind{};
        FishPayload body{};
        ComponentPatch title;
        std::uint32_t mask{};
        const auto release = [&](const ItemStack& item) {
            return game.load_fish_bucket(item, kind, body, title, mask);
        };
        require(release(parse("salmon_bucket")) && body.variant == 1 && mask == (modern ? UINT32_MAX : 0u),
                "a bare salmon bucket uses the release's size rule");
        require(release(parse("tropical_fish_bucket[!bucket_entity_data]")) && mask == UINT32_MAX &&
                kind == EntityKind::tropical_fish, "removed data still allows a fresh variant");
        if (modern) {
            const auto partial = parse("tropical_fish_bucket[tropical_fish/pattern=clayfish]");
            require(release(partial) && mask == 0xffff0000u && body.variant == 1281, "sample just the missing colors");
            const auto full = parse("tropical_fish_bucket[tropical_fish/pattern=blockfish,"
                                    "tropical_fish/base_color=red,tropical_fish/pattern_color=lime]");
            require(release(full) && !mask && body.variant == 84804353, "pattern and colors pack independently");
            std::size_t used{};
            const std::string_view text = "*[tropical_fish/pattern=blockfish]";
            const auto filter = circuit::server::parse_item_filter(text, tables, &context, used);
            require(filter && filter->filter && used == text.size() && filter->bind(nullptr, &context)->matches(full) &&
                    !filter->bind(nullptr, &context)->matches(partial), "item predicates use the same noncontiguous ids");
        } else {
            require(release(parse("tropical_fish_bucket[bucket_entity_data={BucketVariantTag:-1}]")) && !mask &&
                    body.variant == -1, "earlier buckets retain every bit");
        }
        require(release(parse("cod_bucket[bucket_entity_data={Health:2.25d,Invulnerable:1b}]")) &&
                body.health == 2.25f && body.invulnerable, "numeric tag and carried immunity");
        require(release(parse("cod_bucket[bucket_entity_data={Health:150f,NoGravity:1b}]")) &&
                body.health == 3.f && body.no_gravity && !body.invulnerable, "clamp and replace previous values");
        const auto before = body;
        const auto wrong = ComponentPatch::make(modern ? 769 : 772, {}, {5}, {});
        const auto malformed = ComponentPatch::make(bundle.protocol, {{codec.type_id("bucket_entity_data").value(),
            {std::byte{10}, std::byte{}, std::byte{}}}}, {}, {});
        require(!release(parse("water_bucket")) && !release({buckets[0], 1, 0, wrong}) &&
                !release({buckets[0], 1, 0, malformed}) && !release({buckets[0], 2}) &&
                body == before && kind == EntityKind::cod && title.empty() && !mask,
                "invalid requests cannot replace a prior result");
        require(!game.fill_fish_bucket(EntityKind::cow, before, {}) &&
                !game.fill_fish_bucket(EntityKind::cod, before, wrong), "reject unrelated input or foreign names");
    }
}
} // namespace
} // namespace circuit::test
