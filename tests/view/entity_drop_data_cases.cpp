// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/data_command.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <array>

namespace {
using namespace circuit;
using namespace circuit::test;

CIRCUIT_TEST("entity data renders the real drop stack separately from the translated hover name") {
    // Each frozen capture queried Item and the complete actor. The block
    // stack also includes an Age query. A named sheet still says Paper.
    constexpr entity::Uuid ids[2][4] = {
        {{0xaacb1c1b17364a5dULL, 0x99754a6d1c144ebbULL},
         {0xfc3066e051714d69ULL, 0xa4aa31ec0489922cULL},
         {0xf36d0dba8a604bd5ULL, 0xa38c900b33a001f0ULL},
         {0x0a1c7a8afa814da1ULL, 0xa16bf46945ff8dffULL}},
        {{0xe94686596c2446a7ULL, 0xa0f822e5f650674eULL},
         {0x9344db6ad01243f7ULL, 0xb355754183c3f84bULL},
         {0xe29352ae182b4c6aULL, 0x805b134251ecc819ULL},
         {0x3321b35bc3da4c10ULL, 0x81c51751be76d04eULL}}
    };
    constexpr std::string_view packets[2][9] = {
        {"453798363f8a6a96658df67a0a9bf8da725d508b24188dfff97bd6eaf84d90c9",
         "5be3a9a7cbd18d5b2cb58bb570e946d02db4e03129e11bfadad1a7ced4cbe152",
         "bfd62279741b1199f38d51d3b972fcb27b1c9efb97a089ebc57ee858e87299ee",
         "53152193e38222ee21f63ca7d912c3f524eea3e9d797909104fc323ebf232e47",
         "d1fda11f3a344e2197d0a874cbbdb7a566f58afc01e9846f54584ea178b7f590",
         "36c3cddf6dadd5983bf41fbce6b6a30f10e082dce07ad59f3aa3da4c025e3e8b",
         "1bf1f0ba3e1636e1274d949f585d7f02ffd8de06ddda915bafe570aaa9fcea99",
         "63b6129118bec1ac2d038c871eabfbbb2a9033ad33bdd84b06da86f47f6e20ab",
         "d50cfd58516ee612300d4cba714aa5417cac732f10de0910540f9365c7cf6704"},
        {"b11ddb577a0c81faad5ef25d6dc0c9f3306ef7c254cb479939437eea6d317a00",
         "7c388bbcdc81e68c2f639bc99629ec673bc3371c0847779d351233a93ad3126f",
         "1e1c2c573a43c4343f06721ed6d9f055b84097f3130470364a2430672c71f250",
         "e839209cd710838e1072397e2908c86d876d58d4935286cdcbc947772058edc3",
         "5d7ccd7e0be48b0cac1d9026283aecb42d85c6b6580ea6755ca43aaf496f2d28",
         "7d6cc76b69f4280b2af7562cab1d7125e2a49d43aeee1316089ace4223937fde",
         "f52a395411c326848633ea8e1066434dea14e203cace37be6700792f5baebaf4",
         "0986b6d246c74cfaa8301af5abf38c20e4018d0f34d87cc65178daf074096a5a",
         "2cb4b0746e31dc227153b8dc58fc544acaf117e0b0b5f1092c6f2b2aebdf78bb"}
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};
        const server::Wire wire(bundle.protocol);
        const bool modern = bundle.protocol == 772;
        auto title = protocol::nbt::Tag::compound();
        title.set("color", protocol::nbt::Tag::string("green"));
        title.set("text", protocol::nbt::Tag::string("Card"));
        protocol::Writer bytes;
        protocol::nbt::write_network(bytes, title);
        const auto card = ComponentPatch::make(bundle.protocol, {{5, bytes.take()}}, {}, {});
        const ItemStack samples[]{{items::stone, 3}, {items::paper, 1, 0, card}, {items::paper, 1}, {items::iron_pickaxe, 1, 5}};
        std::size_t packet{};
        for (std::size_t i = 0; i < std::size(samples); ++i) {
            Entity e{EntityKind::item};
            e.position = {.5, -57, .5};
            e.uuid = ids[modern][i];
            e.item().command_summon = true;
            e.item().stack = samples[i];
            e.item().health = modern ? item_health : 0;
            const auto query = [&](std::string_view key) {
                const auto path = key.empty() ? std::span<const std::string_view>{} : std::span{&key, 1};
                return wire.system_chat(view::entity_data_query(path, e, bundle, tables, wire, palette));
            };
            const auto check = [&](std::string_view key) {
                const auto message = query(key);
                require(storage::sha256_hex(message) == packets[modern][packet],
                        "official drop packet " + std::to_string(packet));
                ++packet;
            };
            check("Item");
            if (i == 0) check("Age");
            check("");
            e.item().command_summon = false;
            const auto unavailable = wire.system_chat(protocol::nbt::colored_text("Unsupported entity data query.", "red"));
            require(query("") == unavailable && query("Thrower") == unavailable &&
                    query("Item") != unavailable && query("PickupDelay") != unavailable,
                    "a missing thrower must not be synthesized or silently omitted");
            require(e.set_item_owner(contracts::PlayerKey{0x100000002ULL, 0x300000004ULL}) &&
                    query("Thrower") == unavailable, "a pickup recipient is not a source");
            require(e.set_item_thrower(entity::Uuid{0x8e28915920343a16ULL, 0x96b99fa637848b3bULL}) &&
                    query("") != unavailable && query("Thrower") != unavailable, "complete item provenance");
            const auto root = view::entity_data_source(e, "", bundle, tables, wire, palette);
            using protocol::nbt::Tag;
            require(root && root->find("Owner") && root->find("Thrower") &&
                    *root->find("Owner") == Tag::int_array({1, 2, 3, 4}) &&
                    *root->find("Thrower") == Tag::int_array({-1909943975, 540293654, -1766219866, 931433275}),
                    "both IDs use signed Int arrays in network order");
        }
        require(packet == 9, "complete official transcript");
    }
}
} // namespace
