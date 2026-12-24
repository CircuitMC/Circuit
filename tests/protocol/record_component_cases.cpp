// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>
#include <charconv>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

Bytes hex(std::string_view text) {
    Bytes out;
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        unsigned value{};
        std::from_chars(text.data() + i, text.data() + i + 2, value, 16);
        out.push_back(static_cast<std::byte>(value));
    }
    return out;
}
Tag object(std::initializer_list<std::pair<const char*, Tag>> fields) {
    auto out = Tag::compound();
    for (const auto& [key, value] : fields) out.set(key, value);
    return out;
}
Tag list(std::initializer_list<Tag> values) {
    auto out = Tag::list(TagType::end);
    for (const auto& value : values) out.push(value);
    return out;
}
Tag s(std::string text) { return Tag::string(std::move(text)); }

// The bytes come from stacks the official servers sent (the give commands in
// tests/fixtures/components), the tags from what /data shows for them.
CIRCUIT_TEST("record components convert between the sent and the saved form") {
    for (const int version : {769, 772}) {
        const bool old = version == 769;
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto same = [&](std::string_view key, std::string_view wire, const Tag& saved) {
            const auto type = codec.type_id(key).value();
            const auto bytes = codec.from_save(type, saved, {});
            require(bytes.has_value(), bytes ? "" : bytes.error());
            require(*bytes == hex(wire), std::format("{} {}: sent bytes", version, key));
            const auto back = codec.to_save(type, *bytes, {});
            require(back && nbt::canonical(*back) == nbt::canonical(saved), std::format("{} {}: saved form", version, key));
        };
        const auto strike = object({{"type", s("minecraft:attack_damage")}, {"id", s("x:y")}, {"amount", Tag::double_(5)},
                                    {"operation", s("add_value")}, {"slot", s("mainhand")}});
        if (old) {
            same("attribute_modifiers", "010203783a79401400000000000000" "01" "01", object({{"modifiers", list({strike})}}));
            same("attribute_modifiers", "010203783a79401400000000000000" "01" "00",
                 object({{"modifiers", list({strike})}, {"show_in_tooltip", Tag::boolean(false)}}));
        } else {
            same("attribute_modifiers", "010203783a79401400000000000000" "01" "00", list({strike}));
            auto hidden = strike;
            hidden.set("display", object({{"type", s("hidden")}}));
            same("attribute_modifiers", "010203783a79401400000000000000" "01" "01", list({hidden}));
        }
        same("custom_model_data", "013fc00000010101017301000000ff",
             object({{"floats", list({Tag::float_(1.5f)})},
                     {"flags", old ? Tag::byte_array({1}) : list({Tag::boolean(true)})},
                     {"strings", list({s("s")})},
                     {"colors", old ? Tag::int_array({255}) : list({Tag::int_(255)})}}));
        same("custom_model_data", "00000000", Tag::compound());
        const auto page = [&](std::string plain, bool red) {
            if (old) return object({{"raw", s(red ? R"({"color":"red","text":")" + plain + "\"}" : '"' + plain + '"')}});
            return object({{"raw", red ? object({{"color", s("red")}, {"text", s(plain)}}) : s(plain)}});
        };
        same("written_book_content", "015400014100020800027031000a080005636f6c6f7200037265640800047465787400027032000000",
             object({{"title", object({{"raw", s("T")}})}, {"author", s("A")}, {"pages", list({page("p1", false), page("p2", true)})}}));
        same("written_book_content", "024e54" "01" "0146" "0141" "02" "00" "01",
             object({{"title", object({{"raw", s("NT")}, {"filtered", s("F")}})}, {"author", s("A")},
                     {"generation", Tag::int_(2)}, {"resolved", Tag::boolean(true)}}));
        same("writable_book_content", "02" "0141" "00" "0142" "01" "0162",
             object({{"pages", list({object({{"raw", s("A")}}), object({{"raw", s("B")}, {"filtered", s("b")}})})}}));
        same("profile", "01" "05616c696365" "01" "40f5db53a47a33eeb1f6db0e20deded4" "00",
             object({{"name", s("alice")},
                     {"id", Tag::int_array({1089854291, -1535495186, -1309222130, 551476948})}}));
    }
}

CIRCUIT_TEST("record components refuse values neither release loads") {
    for (const int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto bad = [&](std::string_view key, const Tag& value) {
            require(!codec.from_save(codec.type_id(key).value(), value, {}), std::format("{} {}", version, key));
        };
        const auto book = [](std::string title, int generation) {
            return object({{"title", s(std::move(title))}, {"author", s("A")}, {"generation", Tag::int_(generation)}});
        };
        bad("written_book_content", book("T", 4));
        bad("written_book_content", book(std::string(33, 'x'), 0));
        bad("writable_book_content", object({{"pages", list({s(std::string(1025, 'x'))})}}));
        bad("attribute_modifiers", list({object({{"type", s("minecraft:nope")}, {"id", s("x:y")},
                                                 {"amount", Tag::double_(1)}, {"operation", s("add_value")}})}));
        bad("attribute_modifiers", list({object({{"type", s("armor")}, {"id", s("x:y")}, {"amount", Tag::double_(1)},
                                                 {"operation", s("add_value")}, {"slot", s("pocket")}})}));
        // Three attributes exist only in the later release.
        const auto camera = list({object({{"type", s("camera_distance")}, {"id", s("x:y")}, {"amount", Tag::double_(1)},
                                          {"operation", s("add_value")}})});
        require(codec.from_save(codec.type_id("attribute_modifiers").value(), camera, {}).has_value() == (version == 772),
                "attribute of the later release");
        bad("profile", object({{"id", Tag::int_array({1, 2, 3})}}));
        bad("custom_model_data", object({{"floats", Tag::int_(1)}}));
    }
}
} // namespace
} // namespace circuit::test
