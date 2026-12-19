// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/potion_components.hpp"
#include <circuit/gameplay/potions.hpp>

namespace {
using namespace circuit;
using test::require;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using server::PotionForm;

CIRCUIT_TEST("potion saves move all known presets between component ids 41 and 42 through named NBT") {
    const auto& old = *protocol::ComponentCodec::for_protocol(769);
    const auto& current = *protocol::ComponentCodec::for_protocol(772);
    for (const auto* source : {&old, &current}) {
        const auto* target = source == &old ? &current : &old;
        const auto from = source->type_id("potion_contents").value();
        const auto to = target->type_id("potion_contents").value();
        require(from == (source == &old ? 41 : 42) && from != to, "version-specific component ids");
        for (auto name : gameplay::potions::names()) {
            const auto patch = source->with_potion({}, gameplay::potions::id(name).value(), {}).value();
            const auto value = server::potion_to_tag(*source, patch, patch.added().front(), PotionForm::saved).value();
            require(value.keys().size() == 1 && value.find("potion")->text() == name, "named preset");
            const auto body = server::potion_from_tag(value, PotionForm::saved).value();
            const auto moved = contracts::ComponentPatch::make(target->protocol(), {{to, body}}, {}, {});
            require(target->check(moved, {}).has_value() && target->potion_of(moved) == source->potion_of(patch) &&
                    server::potion_to_tag(*target, moved, moved.added().front(), PotionForm::saved) == value, "named remap");
        }
    }
}

CIRCUIT_TEST("saved potion effects preserve typed colors, unsigned levels, names, flags and effect order") {
    for (int version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto& tables = *protocol::ContentTables::for_protocol(version);
        const auto arg = server::item_argument(
            R"(tipped_arrow[potion_contents={potion:healing,custom_name:"a.b",custom_color:0,custom_effects:[)"
            R"({id:speed,amplifier:255,duration:96,ambient:true,show_particles:false,show_icon:true},{id:strength,duration:123}]}])",
            tables, codec, {}).value();
        const auto& patch = arg.stack.components;
        const auto& part = patch.added().front();
        const auto saved = server::potion_to_tag(codec, patch, part, PotionForm::saved).value();
        require(*saved.find("custom_color") == Tag::int_(0) && saved.find("custom_name")->text() == "a.b",
                "explicit zero color and suffix");
        const auto& effects = saved.find("custom_effects")->items();
        require(effects.size() == 2 && *effects[0].find("amplifier") == Tag::byte(-1) &&
                *effects[0].find("show_icon") == Tag::byte(1) && *effects[0].find("ambient") == Tag::byte(1) &&
                *effects[0].find("show_particles") == Tag::byte(0) && *effects[1].find("show_icon") == Tag::byte(1) &&
                effects[1].find("id")->text() == "minecraft:strength", "two ordered effects");
        require(server::potion_from_tag(saved, PotionForm::saved) == part.value, "all original bytes recovered");
        const auto command = server::potion_to_tag(codec, patch, part, PotionForm::command).value();
        require(server::potion_from_tag(command, PotionForm::command) == part.value &&
                !server::potion_from_tag(command, PotionForm::saved), "the command's integer amplifier is not a saved Byte");
    }
}

CIRCUIT_TEST("potion conversions refuse unsupported nested values and unrepresentable disk or network strings") {
    const auto reject = [](const Tag& input) { require(!server::potion_from_tag(input, PotionForm::saved), "unsupported value"); };
    reject(Tag::string("swiftness"));
    auto invalid = Tag::compound();
    invalid.set("custom_name", Tag::string(std::string(32768, 'x')));
    reject(invalid);
    invalid.set("custom_name", Tag::string(std::string(32767, '\0') + "x"));
    reject(invalid);
    std::string multibyte;
    for (int i = 0; i < 22000; ++i) multibyte += "\xe4\xb8\x80";
    invalid.set("custom_name", Tag::string(multibyte));
    reject(invalid);
    invalid = Tag::compound();
    invalid.set("custom_effects", Tag::list(TagType::int_));
    reject(invalid);
    for (auto key : {"hidden_effect", "duration", "id", "show_icon", "amplifier"}) {
        auto effect = Tag::compound();
        effect.set("id", Tag::string("minecraft:speed"));
        effect.set("duration", Tag::int_(42));
        effect.set(key, Tag::int_(0));
        auto effects = Tag::list(TagType::compound);
        effects.push(effect);
        invalid.set("custom_effects", std::move(effects));
        reject(invalid);
    }
}
} // namespace
