// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt_list.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

CIRCUIT_TEST("legacy text saves preserve translations, keybinds and mixed style children") {
    const auto& codec = *ComponentCodec::for_protocol(769);
    const auto type = codec.type_id("custom_name").value();
    for (auto json : {R"({"fallback":"fall","translate":"x:key","with":["ok"]})",
                      R"({"translate":"a","with":[1,2]})", R"({"translate":"a","with":[1,200]})",
                      R"({"translate":"a","with":[5000000000]})", R"({"translate":"a","with":[1.5,"b",70000]})",
                      R"({"keybind":"key.jump"})", R"({"translate":"block.minecraft.stone"})",
                      R"({"extra":["tail",{"bold":true,"text":"B"}],"text":"head"})"}) {
        const auto tag = Tag::string(json);
        const auto bytes = codec.from_save(type, tag, {});
        require(bytes && codec.to_save(type, *bytes, {}) == tag, "JSON saved as one string");
    }
    for (auto invalid : {R"({"text":"a","translate":"b"})", R"({"fallback":"b","text":"a"})",
                         R"({"keybind":4})", R"({"extra":[],"text":"x"})"})
        require(!codec.from_save(type, Tag::string(invalid), {}), "unrepresentable JSON");
}

CIRCUIT_TEST("modern mixed lore wraps text only in the save list and leaves wire lines unwrapped") {
    const auto& codec = *ComponentCodec::for_protocol(772);
    const auto type = codec.type_id("lore").value();
    auto style = Tag::compound();
    style.set("color", Tag::string("blue"));
    style.set("text", Tag::string("Blue"));
    const auto plain = Tag::string("one");
    const auto lines = nbt::list_elements({plain, style});
    require(lines.element() == TagType::compound && lines.items().size() == 2 &&
            lines.items().at(0).find("") && *lines.items().at(0).find("") == plain &&
            lines.items().at(1) == style, "mixed list on disk");
    Writer wire;
    wire.varint(2);
    nbt::write_network(wire, plain);
    nbt::write_network(wire, style);
    require(codec.from_save(type, lines, {}) == wire.bytes(), "separate network tags");
    require(codec.to_save(type, wire.bytes(), {}) == lines, "restore the wrapper");
    Writer malformed;
    nbt::write_network(malformed.varint(1), lines.items().at(0));
    require(!codec.to_save(type, malformed.bytes(), {}), "a literal empty-key line cannot be encoded losslessly");
}

} // namespace
} // namespace circuit::test
