// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/egg_data.hpp"
#include "../../src/server/server_data.hpp"
#include "../support/check.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {
using contracts::ComponentPatch;
using gameplay::EntityKind;
using gameplay::EggData;
using protocol::nbt::Tag;

ComponentPatch component(const protocol::ComponentCodec& codec, const Tag& tag) {
    const auto code = codec.type_id("entity_data").value();
    auto bytes = codec.from_save(code, tag, {}).value();
    return ComponentPatch::make(codec.protocol(), {{code, std::move(bytes)}}, {}, {});
}

Tag profile(std::string id) {
    auto data = Tag::compound();
    data.set("id", Tag::string(std::move(id)));
    return data;
}

CIRCUIT_TEST("spawn egg entity data decodes complete supported profiles through each release's server data") {
    for (int version : {769, 772}) {
        const auto* jar = official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(
            version == 769 ? "java-1.21.4" : "java-1.21.8", contracts::portal_rules);
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        require(EggData::component(version) == codec.type_id("entity_data") && data.game && data.game->egg_data_of,
                "the active component table and resolver agree");
        const auto& read = data.game->egg_data_of;
        require(read(component(codec, profile("pig"))).value().kind == EntityKind::pig, "unqualified id");
        auto style = Tag::compound();
        style.set("color", Tag::string("red"));
        style.set("text", Tag::string("From data"));
        const auto name = version == 769 ? Tag::string(R"({"text":"From data","color":"red"})") : style;
        auto chicken = profile("minecraft:chicken");
        chicken.set("Age", Tag::int_(-100));
        chicken.set("CustomName", name);
        chicken.set("CustomNameVisible", Tag::boolean(true));
        chicken.set("NoAI", Tag::boolean(true));
        chicken.set("NoGravity", Tag::boolean(true));
        chicken.set("PersistenceRequired", Tag::boolean(true));
        chicken.set("EggLayTime", Tag::int_(360));
        chicken.set("variant", Tag::string("minecraft:warm"));
        const auto chick = read(component(codec, chicken));
        require(chick && chick->kind == EntityKind::chicken && chick->age == -100 && chick->egg_lay_time == 360 &&
                chick->persistent && chick->no_ai && chick->no_gravity && chick->visible &&
                (version == 772 ? chick->variant == contracts::AnimalVariant::warm : !chick->variant) &&
                !chick->name.empty() && gameplay::AnimalName::valid_text(chick->name),
                "full item data for a labelled young chicken");
        protocol::Reader label(chick->name.added().front().value);
        const auto parsed = protocol::nbt::read_network(label);
        require(parsed && !label.remaining() && parsed->find("color") && parsed->find("text") &&
                parsed->find("color")->text() == "red" && parsed->find("text")->text() == "From data",
                "the legacy JSON and current compound retain formatting");
        auto sheep = profile("sheep");
        sheep.set("Color", Tag::byte(14));
        require(read(component(codec, sheep)).value().color == 14, "red coat");
        auto mite = profile("minecraft:endermite");
        mite.set("Lifetime", Tag::int_(2399));
        require(read(component(codec, mite)).value().lifetime == 2399, "last surviving lifetime");
    }
}

CIRCUIT_TEST("spawn egg entity data rejects unknown, inconsistent and truncated fields before placement") {
    for (int version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto read = [&](const Tag& tag) { return server::egg_data(codec, {}, component(codec, tag)); };
        require(!read(profile("x:unknown")) && !read(profile("minecraft:wither_skeleton")) &&
                !server::egg_data(codec, {}, {}), "unknown and unsupported types have no partial projection");
        for (const auto& [key, value] : std::initializer_list<std::pair<std::string, Tag>>{
                {"Age", Tag::string("bad")}, {"Color", Tag::byte(4)}, {"NoAI", Tag::int_(1)},
                {"NoGravity", Tag::byte(2)}, {"CustomName", Tag::int_(3)}, {"variant", Tag::string("unknown")},
                {"EggLayTime", Tag::int_(4)}, {"Lifetime", Tag::int_(7)}, {"Motion", Tag::compound()}}) {
            auto cow = profile("cow");
            cow.set(key, value);
            require(!read(cow), "unsupported cow field " + key);
        }
        auto mite = profile("endermite");
        mite.set("Lifetime", Tag::int_(2400));
        auto sheep = profile("sheep");
        sheep.set("Color", Tag::byte(16));
        require(!read(mite) && !read(sheep), "reject lifetime and coat overflow");
        const auto good = component(codec, profile("cow"));
        const auto& other = *protocol::ComponentCodec::for_protocol(version == 769 ? 772 : 769);
        auto partial = good.added().front();
        partial.value.pop_back();
        require(!server::egg_data(other, {}, good) &&
                !server::egg_data(codec, {}, ComponentPatch::make(version, {partial}, {}, {})),
                "wrong version and incomplete network payload");
    }
}

CIRCUIT_TEST("resident egg fields retain an explicit black coat and an explicitly disabled raid flag") {
    for (int version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto read = [&](const Tag& tag) { return server::egg_data(codec, {}, component(codec, tag)); };
        auto cat = profile("minecraft:cat");
        cat.set("Age", Tag::int_(-1300));
        cat.set("CollarColor", Tag::byte(9));
        auto first = read(cat);
        require(first && first->creature.cat.age == -1300 && first->creature.cat.collar == 9 &&
                !first->creature.cat_variant, "the coat remains a site choice");
        cat.set("variant", Tag::string("minecraft:black"));
        cat.set("Owner", Tag::int_array({1, 2, 3, 4}));
        cat.set("Sitting", Tag::boolean(true));
        auto exact = read(cat);
        require(exact && exact->creature.cat_variant && exact->creature.cat.sitting &&
                exact->creature.cat.owner == contracts::PlayerKey{0x100000002, 0x300000004} &&
                exact->creature.cat.variant == contracts::CatVariant::black, "a real override, even at the default");
        cat.set("variant", Tag::string("minecraft:missing"));
        require(!read(cat), "unknown coat");
        auto witch = profile("minecraft:witch");
        witch.set("CanJoinRaid", Tag::boolean(false));
        auto next = read(witch);
        require(next && next->creature.can_join_raid == false, "do not fall back to true");
        witch.set("Owner", Tag::int_array({1, 2, 3, 4}));
        require(!read(witch), "no cat payload on a witch");
    }
}

CIRCUIT_TEST("hostile spawn eggs decode explicit defaults and reject foreign or lossy fields") {
    for (int version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto read = [&](const Tag& tag) { return server::egg_data(codec, {}, component(codec, tag)); };
        for (auto kind : {EntityKind::zombie, EntityKind::drowned, EntityKind::zombified_piglin, EntityKind::creeper,
                          EntityKind::skeleton, EntityKind::stray, EntityKind::bogged, EntityKind::cod,
                          EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish,
                          EntityKind::spider, EntityKind::cave_spider, EntityKind::blaze, EntityKind::ghast}) {
            auto tag = profile(std::string(gameplay::entity_kind_name(kind)));
            const auto plain = read(tag);
            require(plain && plain->kind == kind && plain->creature == EggData::Creature{},
                    "a profile without overrides keeps the prepared state");
            for (auto flag : {"NoAI", "NoGravity", "Silent", "Invulnerable", "Glowing", "PersistenceRequired"})
                tag.set(flag, Tag::byte(1));
            tag.set("LeftHanded", Tag::byte(0));
            tag.set("Health", Tag::float_(1.75f));
            const auto full = read(tag);
            require(full && full->no_ai && full->no_gravity && full->persistent && full->creature.silent &&
                    full->creature.invulnerable && full->creature.glowing && full->creature.left_handed == false &&
                    full->creature.health == 1.75f, "independent flags and a fractional health override");
            tag.set("Age", Tag::int_(-40));
            require(!read(tag), "no partial livestock payload");
        }
        auto zombie = profile("zombie");
        zombie.set("IsBaby", Tag::byte(0));
        zombie.set("CanBreakDoors", Tag::byte(1));
        const auto child = read(zombie);
        require(child && child->creature.baby == false && child->creature.break_doors == true, "explicit adult");
        for (auto cave : {false, true}) {
            auto tag = profile(cave ? "cave_spider" : "spider");
            const auto cap = cave ? 12.f : 16.f;
            tag.set("Health", Tag::float_(cap + .25f));
            require(!read(tag), "a spider cannot inherit a creeper's health cap");
            tag.set("Health", Tag::float_(cap));
            require(read(tag).has_value(), "exact cap");
            tag.set("Fuse", Tag::short_(30));
            require(!read(tag), "the fuse does not belong to either spider");
        }
        auto creeper = profile("creeper");
        creeper.set("powered", Tag::boolean(true));
        creeper.set("ignited", Tag::boolean(true));
        creeper.set("Fuse", Tag::short_(42));
        creeper.set("ExplosionRadius", Tag::byte(2));
        const auto blast = read(creeper);
        require(blast && blast->creature.powered && blast->creature.ignited && blast->creature.fuse == 42 &&
                blast->creature.radius == 2, "configured fuse and radius");
        auto hurt = profile("bogged");
        hurt.set("Health", Tag::float_(17.f));
        auto fish = profile("salmon");
        fish.set("type", Tag::string("large"));
        fish.set("FromBucket", Tag::boolean(true));
        const auto large = read(fish);
        require(large && large->creature.pattern == 2 && large->creature.from_bucket, "body size and bucket flag");
        auto ghast = profile("ghast");
        ghast.set("ExplosionPower", Tag::byte(0));
        const auto quiet = read(ghast);
        require(quiet && quiet->creature.power == 0, "distinguish a zero blast from a missing override");
        ghast.set("ExplosionPower", Tag::byte(8));
        const auto strong = read(ghast);
        require(strong && strong->creature.power == 8, "bounded ghast power");
        ghast.set("ExplosionPower", Tag::byte(9));
        auto blaze = profile("blaze");
        blaze.set("ExplosionPower", Tag::byte(0));
        require(!read(ghast) && !read(blaze), "reject excess power and a foreign override");
        auto wide = profile("creeper");
        wide.set("ExplosionRadius", Tag::byte(9));
        auto bad = profile("pufferfish");
        bad.set("PuffState", Tag::int_(3));
        auto cross = profile("skeleton");
        cross.set("IsBaby", Tag::boolean(false));
        require(!read(wide) && !read(hurt) && !read(bad) && !read(cross), "bounded, species-specific fields");
    }
}
} // namespace
} // namespace circuit::test
