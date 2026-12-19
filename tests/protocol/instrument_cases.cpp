// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/instrument.hpp>
#include <circuit/protocol/components.hpp>
#include <limits>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;

CIRCUIT_TEST("instrument holders preserve registered sounds, inline ranges and both description wire formats") {
    const std::string ponder = "minecraft:ponder_goat_horn";
    ComponentContext context;
    context.synced = [](std::string_view registry) -> std::optional<std::uint32_t> {
        if (registry == "instrument") return 8;
        return {};
    };
    context.name_of = [&](std::string_view registry, std::uint32_t id) -> std::optional<std::string_view> {
        if (registry == "instrument" && id == 4) return ponder;
        return {};
    };
    context.id_of = [&](std::string_view registry, std::string_view key) -> std::optional<std::uint32_t> {
        if (registry == "instrument" && key == ponder) return 4;
        return {};
    };
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("instrument").value();
        require(type == (version == 769 ? 50 : 52), "instrument component id");
        Writer holder;
        if (version == 772) holder.boolean(true);
        const auto registered = holder.varint(5).take();
        require(codec.from_save(type, Tag::string("ponder_goat_horn"), context) == registered &&
                codec.to_save(type, registered, context) == Tag::string(ponder), "Ponder holder uses one-based id");
        require(!codec.from_save(type, Tag::string(ponder), {}) &&
                !codec.to_save(type, registered, {}) && !codec.from_save(type, Tag::string("missing"), context),
                "registered holders depend on the synchronized table");
        const auto patch = contracts::ComponentPatch::make(version, {{type, registered}}, {}, {});
        const auto removed = contracts::ComponentPatch::make(version, {}, {type}, {});
        require(contracts::has_instrument(patch) && !contracts::removes_instrument(patch) &&
                contracts::removes_instrument(removed), "distinguish an explicit sound from a removed default");
        if (version == 772) {
            const auto late = Writer().boolean(false).string(ponder).take();
            require(codec.canonical_value(type, late, context) == late && !codec.to_save(type, late, context),
                    "preserve late binding on the wire and refuse a lossy save conversion");
        }
        for (const bool custom : {false, true}) {
            Writer wire;
            if (version == 772) wire.boolean(true);
            wire.varint(0);
            auto data = Tag::compound();
            if (custom) {
                auto sound = Tag::compound();
                sound.set("sound_id", Tag::string("x:call"));
                sound.set("range", Tag::float_(8.f));
                data.set("sound_event", std::move(sound));
                wire.varint(0).string("x:call").boolean(true).f32(8.f);
            } else {
                data.set("sound_event", Tag::string("minecraft:block.bell.use"));
                wire.varint(156);
            }
            data.set("use_duration", Tag::float_(1.99f));
            data.set("range", Tag::float_(19.5f));
            const std::string label = R"({"text":"Bell"})";
            data.set("description", Tag::string(label));
            wire.f32(1.99f).f32(19.5f).u8(8).u16(15).raw(std::as_bytes(std::span(label)));
            require(codec.from_save(type, data, context) == wire.bytes() &&
                    codec.to_save(type, wire.bytes(), context) == data, "captured inline item bytes");
            auto short_value = wire.bytes();
            short_value.pop_back();
            require(!codec.to_save(type, short_value, context) && !codec.canonical_value(type, short_value, context),
                    "truncated text");
            wire.u8(0);
            require(!codec.to_save(type, wire.bytes(), context) && !codec.canonical_value(type, wire.bytes(), context),
                    "trailing byte after text");
            data.set("range", Tag::float_(0));
            require(!codec.from_save(type, data, context), "instrument range must be positive");
            data.set("range", Tag::float_(16));
            data.set("use_duration", Tag::float_(std::numeric_limits<float>::infinity()));
            require(!codec.from_save(type, data, context), "non-finite duration");
        }
    }
}

CIRCUIT_TEST("use cooldown retains an optional owned group and rejects invalid seconds before gameplay") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("use_cooldown").value();
        require(type == (version == 769 ? 24 : 23), "cooldown component id");
        auto data = Tag::compound();
        data.set("seconds", Tag::float_(2.5f));
        const auto alone = Writer().f32(2.5f).boolean(false).take();
        require(codec.from_save(type, data, {}) == alone && codec.to_save(type, alone, {}) == data,
                "no group falls back to the item");
        data.set("cooldown_group", Tag::string("x:group"));
        const auto grouped = Writer().f32(2.5f).boolean(true).string("x:group").take();
        require(codec.from_save(type, data, {}) == grouped && codec.to_save(type, grouped, {}) == data,
                "seconds followed by group");
        const auto value = contracts::use_cooldown(contracts::ComponentPatch::make(version, {{type, grouped}}, {}, {}));
        require(value && value->seconds == 2.5f && value->group == "x:group", "group survives release of the patch");
        data.set("cooldown_group", Tag::string("x:BAD"));
        require(!codec.from_save(type, data, {}), "invalid group");
        for (float bad : {0.f, -1.f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
            const auto bytes = Writer().f32(bad).boolean(false).take();
            require(!codec.to_save(type, bytes, {}) && !codec.canonical_value(type, bytes, {}) &&
                    !contracts::use_cooldown_value(bytes), "no nonpositive or non-finite duration");
        }
    }
}

} // namespace
} // namespace circuit::test
