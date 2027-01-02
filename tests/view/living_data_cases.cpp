// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/data_command.hpp"
#include "../../src/server/entity_target.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace {
using namespace circuit;
using namespace circuit::test;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

CIRCUIT_TEST("read-only living data reproduces typed animal and undead fields with the actual hover names") {
    // Frozen, NoAI, NoGravity. The named cow is the original calf after
    // adding a green text component and enabling CustomNameVisible.
    constexpr entity::Uuid ids[2][4] = {
        {{0x164a3acfd8f942bcULL, 0x98d2928b63667bf0ULL},
         {0xab09b77217fb4002ULL, 0xb28c48f0382949c0ULL},
         {0xe21c09e8f1fc4a9aULL, 0x83e2b6cddeec4d89ULL},
         {0x6d07fada506849abULL, 0x91f860dc594ddd7dULL}},
        {{0xdb4e0b9fc6ae48c7ULL, 0x913dbbbeee96fee0ULL},
         {0x475f29cf37924567ULL, 0x9f10b0251f36d1cbULL},
         {0x010458c6ca964a0bULL, 0xbd298b972841798eULL},
         {0xe543943aedfa455dULL, 0xbb9724a3e22ff709ULL}}
    };
    constexpr std::string_view packets[2][30] = {
        {"a7f2bd7cb44fd1aa28f3b3bc50233933a69cecac9f44ad692a29b047d15187f0",
         "392623051bfc0420da2161a9820d6f92f081db027eb30183881bf0ae574ea4b6",
         "a0161cdf409274d674c154514dd8bf006af1b95bca64ae2956eba120dae4d775",
         "947ad07ddcb48dc66055c839f0b4ba3435d4df02f1694a652977a673b5b7ce12",
         "7ef97cc80c96cdcef0196a599c3126494d77a9c3933476775a39581a6e3ca89d",
         "7ef97cc80c96cdcef0196a599c3126494d77a9c3933476775a39581a6e3ca89d",
         "3c5bfba41a14b83d599f423fb063aeab45f5166521bcb12379d1ec27418b7044",
         "7ef97cc80c96cdcef0196a599c3126494d77a9c3933476775a39581a6e3ca89d",
         "af1dde2e8d3ac2cffd3e1152a8ad0979c01860e1494f5ff6ab900ad4048ab16f",
         "e402d40fb333c1792b23a6c2951b62cb82d04d815ac432a5038b7963be5ab5de",
         "3c5bfba41a14b83d599f423fb063aeab45f5166521bcb12379d1ec27418b7044",
         "695c7801309df30c881d03c36b3965579542f065d3a879cc35d75f2db6d12645",
         "90b086e6b86ca1a1c4ac823ba6d4a2a932c82f95a7b283d6ccaa4e130ef4c568",
         "8a8f5f7b54c4d71b0ae634655c4f87e43f8a81de22631878b169a1c76e67df4d",
         "8a8f5f7b54c4d71b0ae634655c4f87e43f8a81de22631878b169a1c76e67df4d",
         "37b5deb62ce3600830300f30b5fbd9edee8692d489bb7777bd49e9e6f2f06992",
         "51a754aff1dd21ca65baf3bdc966d674d0f71c3100d526af54dc606061964c7e",
         "a465afb98e9d01f88edf66395077c101149641b8d8ad1ccb2394e95d0b616f56",
         "9e69070477f8aa299f852235dba880d01c9739127d1085aff2defc5c70ae2a3a",
         "bcfba639d1c74dbedd861b562661a5570ef929d1714a03d5cca1b53dbfa54d2d",
         "811c324562aedd189f628f3d2065a9bca377dc772d892492e27833bb2e0e4fe0",
         "67f2eb7512cbe1f62ae2c4fb27da3ae63662217bfe44efb3b7c94b67fe1e3f2e",
         "67f2eb7512cbe1f62ae2c4fb27da3ae63662217bfe44efb3b7c94b67fe1e3f2e",
         "67f2eb7512cbe1f62ae2c4fb27da3ae63662217bfe44efb3b7c94b67fe1e3f2e",
         "e0be76bc2fcd692c764827b3f5eb7b85421de8106abbac24b6307bff03bc4909",
         "b67067340007f6738dcd361012d92ca507072b10e4bc66e62fd686bdcfd4ca8c",
         "0034a8e719abb3ae2e9135568cd083adbc34aba2b9e2c07ab69d48af5e09dda7",
         "6079add5a3537e28e6b4923754f1c975183291efd6c5407e1e2502a95cf8edd5",
         "29acf6e167b68134f2d0177f711fe4ad413db1d162953571048199a5639b4a48",
         "876a6df48f1e7a494b8c0aa90f99f884ef08712a89dd6e62d9604f632af52f6d"},
        {"78f76cb9f5e2ba0f099e31f57ec1ad336e78225b672fa791af658d6cc946d44c",
         "dcb6e795a16402183a18935355ba7d9550cd9b237a32118b9b90c276dd363208",
         "11a33b4366a306d543ffe1b8b7d8867c42fddf622f510bc377987d89879fb81e",
         "a17432d811022b2d33c2b8ac5ce173c552ad8bfae679e420df8647a8e79e8795",
         "cd97c0d04c1c030b9f228fbc94a5dff938dc88a72fa3a285c4074e09810a534b",
         "cd97c0d04c1c030b9f228fbc94a5dff938dc88a72fa3a285c4074e09810a534b",
         "0561f86e9af14feb3839ea37bddccde5115e926e6bc0a8c062038bf3a617dbbc",
         "cd97c0d04c1c030b9f228fbc94a5dff938dc88a72fa3a285c4074e09810a534b",
         "f6951cfe7d15b2248f082db077835d683ea510093823bd903e0019a1e89bc248",
         "7f71bed50b1d800e8ce3a1e9edfafb66fa8d606c6b3f571aac1976b650337b55",
         "0561f86e9af14feb3839ea37bddccde5115e926e6bc0a8c062038bf3a617dbbc",
         "348db14731d260e65805fe2bdcfc3c3816302fff0fadb76f99deb11a10c3c65d",
         "d0fb5d260a8196a561a527d75bcb71c912e4103f2533fd9f48bfa9e94d64534b",
         "5e68a4a8699343f09d4974815e82888733c1b24a60453fdfd563ee2c152a5d4a",
         "5e68a4a8699343f09d4974815e82888733c1b24a60453fdfd563ee2c152a5d4a",
         "57e87477e8b4e2d7618ceb68d9b168d2339ba54177748df504e0b4977aabc70d",
         "3891228924902614fdce5fb2b0931b225d283402f073b08747ef017cc45bb334",
         "bf0e79a21a6c8af10edd96bcea416fe359dd2aa14da5a1ad2d7414b7e498e35e",
         "74a4d8047aa81a3cbc865235fdef13f335d07bdb120735a2fd95a6272641486e",
         "d9aabf7dab11526461d66f07c407859093fcaf9484576f8f2406b8aa472aa7a4",
         "9a22dfd143d9457d5a9b4235ec104a0af0ee700cf7956a6c1b66188e6861922e",
         "d1d291fb95c1fabf3c74259ce56c0e025a44d57fed1c712d5637d819c169e6ba",
         "d1d291fb95c1fabf3c74259ce56c0e025a44d57fed1c712d5637d819c169e6ba",
         "d1d291fb95c1fabf3c74259ce56c0e025a44d57fed1c712d5637d819c169e6ba",
         "8d7491a3e0ecf78abc478573b41937be8a3fffd9f6ca06e9c3830b8866574460",
         "45674bf3bceb196193b2e17bfc5c781eff713231884aae4c39a00a656fbee035",
         "84909693807094a88955d7e58a57b23a88cf3f29f2e0c86def5b546c740b4988",
         "def1856550479c486997a8fffebb4442f15fc7dc0a8d3ef2575a4deeaffde684",
         "0d805cdb044af36b59722aaa4bc2ead514049d8778221d7b0ff14d32f1832e92",
         "ce57659356e3c249a018ed23632250fe5a1d7332f0ca37e411089f1ff6e57209"}
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};
        const server::Wire wire(bundle.protocol);
        const bool modern = bundle.protocol == 772;
        std::size_t packet{};
        const auto read = [&](const Entity& actor, std::initializer_list<std::string_view> fields) {
            const auto before = actor;
            for (const auto key : fields) {
                const auto reply = view::entity_data_query(std::span{&key, 1}, actor, bundle, tables, wire, palette);
                require(storage::sha256_hex(wire.system_chat(reply)) == packets[modern][packet++],
                        std::string(version) + " official living reply for " + std::string(key));
            }
            const auto source = [&](std::string_view key) {
                return view::entity_data_source(actor, key, bundle, tables, wire, palette);
            };
            // An undead record is complete, so a missing key is known to be absent.
            const auto absent = source("Unknown"), brain = source("Brain"), hurt = source("HurtByTimestamp");
            require(!source("") && before == actor &&
                    (actor.undead_family() ? absent && absent->keys().empty() && brain && brain->find("Brain") &&
                                                 hurt && hurt->find("HurtByTimestamp")
                                           : !absent && !brain && !hurt),
                    "unknown living fields stay unavailable and inspection is read only");
        };
        Entity calf{EntityKind::cow};
        calf.uuid = ids[modern][0];
        calf.position = {194.5, -60, 6.5};
        calf.animal().timers.age = -120;
        calf.animal().timers.in_love = 41;
        calf.animal().timers.no_ai = true;
        calf.animal().no_gravity = true;
        calf.animal().injury.landed = true;
        require(calf.set_animal_health(7.5f, 0), "fractional health");
        if (modern) {
            auto marked = calf;
            marked.locator.edit().transmit = 32.;
            marked.locator.edit().icon.color = 5592575;
            const auto icon = view::entity_data_source(marked, "locator_bar_icon", bundle, tables, wire, palette);
            const auto attributes = view::entity_data_source(marked, "attributes", bundle, tables, wire, palette);
            require(icon && icon->find("locator_bar_icon") &&
                    icon->find("locator_bar_icon")->find("color")->integer() == 5592575 &&
                    attributes && attributes->find("attributes"), "living locator data is addressable");
            bool found = false;
            for (const auto& field : attributes->find("attributes")->items())
                if (field.find("id")->text() == "minecraft:waypoint_transmit_range")
                    found = field.find("base")->real() == 32.;
            require(found && !calf.locator.read().active(), "project the raw range without mutating the baseline");
        }
        read(calf, {"Health", "Age", "ForcedAge", "InLove", "NoAI", "NoGravity", "LeftHanded", "PersistenceRequired", "Rotation", "Air", "OnGround", "UUID", "Pos", "DeathTime", "HurtTime", "active_effects", "CustomName"});
        Entity sheep{EntityKind::sheep};
        sheep.uuid = ids[modern][1];
        sheep.animal().sheared = true;
        sheep.animal().wool_color = 12;
        sheep.animal().injury.landed = true;
        require(sheep.set_animal_health(6.5f, 0), "sheep health");
        read(sheep, {"Health", "Color", "Sheared"});
        Entity body{EntityKind::zombie};
        body.uuid = ids[modern][2];
        auto& mob = body.undead();
        mob.health = 17.5f;
        mob.no_ai = mob.can_pick_up_loot = mob.left_handed = true;
        read(body, {"Health", "NoAI", "LeftHanded", "CanPickUpLoot", "HandItems", "equipment"});
        Entity mite{EntityKind::endermite};
        mite.uuid = ids[modern][3];
        mite.endermite().set_lifetime(271);
        read(mite, {"Lifetime"});
        protocol::Writer encoded;
        auto style = Tag::compound();
        style.set("color", Tag::string("green"));
        style.set("text", Tag::string("Moo"));
        protocol::nbt::write_network(encoded, style);
        auto name = ComponentPatch::make(bundle.protocol, {{AnimalName::custom_name, encoded.take()}}, {}, {});
        require(calf.set_animal_name(std::move(name), true), "named calf");
        read(calf, {"CustomNameVisible", "Health", "Age"});
        const auto field = view::entity_data_source(calf, "CustomName", bundle, tables, wire, palette);
        require(field && field->find("CustomName") &&
                field->find("CustomName")->type() == (modern ? TagType::compound : TagType::string) &&
                packet == std::size(packets[modern]), "structured text and legacy JSON remain distinct");
    }
}

CIRCUIT_TEST("read-only fish data retains the official types and identity for commands and storage sources") {
    // One frozen fish per species, with Health 2.25f and FromBucket 1b.
    constexpr entity::Uuid ids[2][4] = {
        {{0xeddfb66a390b42cfULL, 0x8340ffdb62a24d14ULL},
         {0xa09089c989d84026ULL, 0x87ec771aa78c3b7eULL},
         {0xa6a55bbcf633437aULL, 0x82d4a20428f47029ULL},
         {0x1216e64dfc7c44e0ULL, 0x828f7a1ac84a3f63ULL}},
        {{0xbed193d5cc0e4eb6ULL, 0x9b85d2724b437c7aULL},
         {0xd53d1e6a84d0458eULL, 0x95ae077ac57229fcULL},
         {0xcca5c858423d42ffULL, 0x96778886540e37e5ULL},
         {0x200c4178647b4a96ULL, 0x9c26d0742e159b09ULL}}
    };
    constexpr std::string_view packets[2][11] = {
        {"c233e3ba6d7dcefa984160437efef0a52a5990ad5f5ce38139dc737b7193f333",
         "4430b19a989d10fc501d97e5e928a1f694471332e90af98f2a30aec46c730c3d",
         "06041c395c38717c802e980bb5c31523707fc60c93ae8c854287d999a64bd831",
         "b88832b4698bcd8412ce64426d7f3e14198b8e3ef47c4eba38dabcc2ca5d00ab",
         "55d1c93129120416d6bb17f008ba5f1a7d046ac50f46a104a86ab0fac8405093",
         "4ec176f139d265bed7737965cba689aa8da02c19732e89189a0e7da47674c158",
         "5ea6b6ca8a143c35a61d794c91ad329ebe6494d05412239bbdedaf928afd58e0",
         "cd2244177138ce87a576e525aab20ce6e1f60dbbe9a09d7f9a4938239624d1a4",
         "59a993fc108ae2d59db20c0531cc2af26694f24dd064963f53d3315646b5d4f3",
         "e99eedc9b44bed8331dacf01bb53962712c3968e63d4e0e9ae03bead44a5026b",
         "2fcd838c002d850ccebd33341ed45e88514cc9347adad09de62eedaf4d8a25e3"},
        {"4229a03fdc889b968b31e1966d3c6876f58e29f67a06c226d2a0564e33f6bcfa",
         "dd71f13a6a62747dbb61c275d71dab996f78e823f8a5bef69f93e3805d7c8945",
         "d8f9d86bbbb31952d7d8865de02eeaae84598439b871b239218447d709ec9c8a",
         "3915eea4ca61e56b48dc126079d62d6ba2aa9589abb2d21f93c22883953392b5",
         "7fbce39f3ad882d9827b8cfcafd3ee57a7fac0c8a8912c3466cdcdaaa48fdde2",
         "babe28f00900355291e25aafbb5eebbc33f12ea412f8be07e15cac0afeea41ab",
         "8589ff19c73381c2c1fa824a392053367585c44a092147743fe8adf2694314d6",
         "ad699a488e39e5470f2192713cf5781bebde2af39ef9d3fd2e94673f6373088e",
         "e74f278740ff3b0056e58f4833fa7e7e0533f77c151692c34fbebcd2fbd9d82b",
         "3b012e05cc92b115988b4cba1dc41d6058835d2e6d08851029b855686038c7c2",
         "d8204e356291ee0c833d4be36c67ac3bc37180499e55f467a47b72dbb9baffac"}
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};
        const server::Wire wire(bundle.protocol);
        const bool modern = bundle.protocol == 772;
        std::size_t packet{}, index{};
        const auto read = [&](EntityKind kind, std::initializer_list<std::string_view> fields) {
            Entity actor{kind};
            actor.uuid = ids[modern][index++];
            auto& f = actor.fish();
            f.health = 2.25f;
            f.no_ai = f.no_gravity = f.from_bucket = true;
            if (kind == EntityKind::tropical_fish) f.variant = 65536;
            if (kind == EntityKind::pufferfish) f.puff = 2;
            const auto before = actor;
            for (const auto key : fields) {
                const auto reply = view::entity_data_query(std::span{&key, 1}, actor, bundle, tables, wire, palette);
                require(storage::sha256_hex(wire.system_chat(reply)) == packets[modern][packet++],
                        std::string(version) + " official fish reply for " + std::string(key));
            }
            const auto source = [&](std::string_view key) {
                return view::entity_data_source(actor, key, bundle, tables, wire, palette);
            };
            const auto health = source("Health"), label = source("CustomName"), silent = source("Silent");
            require(health && health->find("Health") && *health->find("Health") == Tag::float_(2.25f) &&
                    label && !label->find("CustomName") && silent && !silent->find("Silent"),
                    "copy a float and distinguish absent data from an unsupported field");
            require(!source("") && !source("Brain") && !source("HurtByTimestamp") && before == actor,
                    "partial fish inspection is read only");
            const auto empty = source("Tags");
            require(empty && !empty->find("Tags"), "omit an absent tag list");
            f.tags = gameplay::EntityTags::make({"sample", "kept"}).value();
            const auto labels = source("Tags");
            const auto* list = labels ? labels->find("Tags") : nullptr;
            require(list && list->type() == TagType::list && list->element() == TagType::string &&
                    list->items().size() == 2 && list->items()[0].text() == "sample" &&
                    list->items()[1].text() == "kept", "storage source preserves tag order");
            f.hurt_time = 7;
            f.last_hit = 1;
            const auto hurt = source("HurtTime");
            require(hurt && hurt->find("HurtTime") && *hurt->find("HurtTime") == Tag::short_(7), "live hurt clock");
            f.hurt_time = 0;
            f.last_hit = 0;
            f.restored_hurt = 4;
            const auto cold = source("HurtTime");
            require(cold && cold->find("HurtTime") && *cold->find("HurtTime") == Tag::short_(4), "restored hurt clock");
            f.puff = 3;
            require(!source("PuffState") && !source("CustomName"), "invalid payload");
        };
        read(EntityKind::cod, {"Health", "FromBucket"});
        read(EntityKind::salmon, {"Health", "FromBucket", "type"});
        read(EntityKind::tropical_fish, {"Health", "FromBucket", "Variant"});
        read(EntityKind::pufferfish, {"Health", "FromBucket", "PuffState"});
        require(packet == 11, "all official replies");

        WorldDump seed;
        seed.entity_namespace = entity::Uuid{41, 82};
        seed.next_entity_id = 2;
        auto& level = seed.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        auto& cod = level.entities.emplace_back(EntityKind::cod);
        cod.uuid = ids[modern][0];
        cod.assign_spawn_id({1});
        cod.position = {1.5, 55, 3.5};
        cod.fish().yaw = cod.fish().head_yaw = -45;
        cod.fish().pitch = 30;
        cod.fish().tags = gameplay::EntityTags::make({"near"}).value();
        auto engine = runtime::strict_engine_factory()(bundle, 53, {}, &seed);
        const auto matches = [&](std::string_view token) {
            return server::match_entity_targets(token, tables, engine.get(), DimensionId::overworld,
                                                 {.5, 55., 3.5}, false).value();
        };
        require(matches("@n[type=cod]").empty(), "a suspended fish cannot match");
        level.chunks.front() = {{0, 0}, 1, gameplay::ChunkLevel::entity_ticking, 31, 31};
        engine = runtime::strict_engine_factory()(bundle, 53, {}, &seed);
        auto tagged = matches("@n[type=cod,tag=near,y_rotation=-46..-44,x_rotation=29..31]");
        require(tagged.size() == 1 && tagged.front().uuid == cod.uuid &&
                matches("@n[type=cod,tag=!near]").empty() && matches("@n[type=cod,y_rotation=0]").empty(),
                "fish use their own tags and pose in the shared selector");
    }
}

CIRCUIT_TEST("a cow hit without a wound shows its hurt clock") {
    // A snowball leaves no wound but the clock of one (vehicles/targets).
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};
        const server::Wire wire(bundle.protocol);
        Entity cow{EntityKind::cow};
        cow.uuid = {3, 9};
        cow.animal().timers.no_ai = cow.animal().no_gravity = true;
        cow.animal().snow_contact = 7;
        const auto hurt = view::entity_data_source(cow, "HurtTime", bundle, tables, wire, palette);
        require(hurt && hurt->find("HurtTime") && *hurt->find("HurtTime") == Tag::short_(7), std::string(version));
    }
}

CIRCUIT_TEST("player data exposes signed UUID words and only recoverable frozen and effect values") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const server::Wire wire(bundle.protocol);
        PlayerInventory player{};
        player.player = {0x12345678ffffffffULL, 0x80000000ffffffffULL};
        auto& living = player.avatar.emplace().living;
        const auto source = [&](std::string_view key, bool settled = true) {
            return view::player_data_source(player, 0, settled, key, tables, wire);
        };
        const auto query = [&](std::string_view path) {
            return view::player_data_query(std::span{&path, 1}, player, 0, true, protocol::nbt::colored_text("alice", "green"), tables, wire);
        };
        if (bundle.protocol == 772) {
            auto& locator = player.avatar->locator.edit();
            locator.icon = {"demo:purple", -11222274};
            locator.receive = 4.;
            const auto resource = source("locator_bar_icon");
            require(resource && resource->find("locator_bar_icon") &&
                    resource->find("locator_bar_icon")->find("style")->text() == "demo:purple" &&
                    !source("locator_bar_icon", false), "only a settled avatar exposes its marker");
            const auto value = query(R"(attributes[{id:"minecraft:waypoint_receive_range"}].base)");
            // `commands.data.entity.get` belongs to a query with a scale.
            require(value.find("translate") && value.find("translate")->text() == "commands.data.entity.query",
                    "attribute id matcher selects a saved base value");
            locator = {};
        }
        const auto id = source("UUID");
        require(id && *id->find("UUID") == Tag::int_array({0x12345678, -1, INT32_MIN, -1}) &&
                query("UUID[0]") != query("UUID[-1]") && query("UUID[1]") == query("UUID[-1]") &&
                !source("UUID", false), "UUID is an int array and its paths use signed indices");
        require(!source("TicksFrozen")->find("TicksFrozen") && !source("active_effects")->find("active_effects") &&
                !source("Motion") && !source("HurtTime"), "missing optional values and absent state differ");
        const bool modern = bundle.protocol == 772;
        const auto bed = [&](std::string_view key) {
            const auto root = source(key);
            require(root.has_value(), "where somebody sleeps can always be read");
            const auto* found = root->find(key);
            return found ? std::optional{*found} : std::nullopt;
        };
        require(!bed("sleeping_pos") && !bed("SleepingX"), "nobody sleeps yet");
        player.avatar->sleeping_at = gameplay::BlockPos{16, -56, 8};
        require(bed("sleeping_pos") == (modern ? std::optional{Tag::int_array({16, -56, 8})} : std::nullopt) &&
                bed("SleepingX") == (modern ? std::nullopt : std::optional{Tag::int_(16)}) &&
                bed("SleepingY") == (modern ? std::nullopt : std::optional{Tag::int_(-56)}) &&
                bed("SleepingZ") == (modern ? std::nullopt : std::optional{Tag::int_(8)}),
                "each release names the bed in its own way");
        player.avatar->sleeping_at.reset();
        living.frozen_ticks = 91;
        living.effects.push_back({0, {{1, -1, false, false, false}}});
        const auto frozen = source("TicksFrozen"), records = source("active_effects");
        require(frozen && *frozen->find("TicksFrozen") == Tag::int_(91) && records &&
                records->find("active_effects")->items().size() == 1, "positive freezing and single effect");
        const auto& row = records->find("active_effects")->items().front();
        require(*row.find("id") == Tag::string("minecraft:speed") && *row.find("duration") == Tag::int_(-1) &&
                *row.find("amplifier") == Tag::byte(1) && *row.find("show_icon") == Tag::boolean(false) &&
                *row.find("show_particles") == Tag::boolean(false) &&
                query("active_effects[0].show_icon") != query("active_effects[-1].amplifier"),
                "the single observed level preserves exact NBT widths and display bits");
        living.effects.front().levels = {{1, 5}, {0, 30}};
        const auto hidden = source("active_effects");
        require(hidden && *hidden->find("active_effects")->items().front().find("hidden_effect")->find("duration") ==
                Tag::int_(30), "hidden levels are nested in order");
        living.effects.push_back({11, {{0, -1}}});
        require(!source("active_effects") && source("UUID"), "unrecoverable iteration order is field local");
        const auto named = [&](const char* id) { return query(std::string("active_effects[{id:\"minecraft:") + id + "\"}].duration"); };
        require(named("speed") != named("resistance") && named("resistance") != query("active_effects"),
                "one of several effects can be read by its name");
    }
}
} // namespace
