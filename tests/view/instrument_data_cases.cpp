// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <limits>
#include "../../src/server/server_data.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using contracts::ComponentPatch;
using contracts::ItemStack;
namespace items = gameplay::items;

CIRCUIT_TEST("goat horn instruments resolve against the active pack and retain their sound through stack replacement") {
    for (int version : {769, 772}) {
        const auto* jar = official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(
            version == 769 ? "java-1.21.4" : "java-1.21.8", contracts::portal_rules);
        auto data = server::load_server_data(bundle, {jar, {}}).value();
        require(data.game && data.game->instrument_of, "instrument resolver");
        const auto& play = data.game->instrument_of;
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("instrument").value();
        const auto base = version == 769 ? 730 : 755;
        const ItemStack horn{items::goat_horn, 1};
        const auto initial = play(horn);
        require(initial && initial->sound.id == base && initial->duration == 140 && initial->range == 256.f,
                "default Ponder definition");
        require(!play({}) && !play({items::stone, 1}), "only the instrument item can play");
        const auto removed = ComponentPatch::make(version, {}, {type}, {});
        require(play({items::goat_horn, 1, 0, removed}).has_value() == (version == 769),
                "only the modern default is removable");
        int i{};
        for (const auto* key : {"ponder", "sing", "seek", "feel", "admire", "call", "yearn", "dream"}) {
            const auto name = std::format("minecraft:{}_goat_horn", key);
            const auto raw = codec.from_save(type, nbt::Tag::string(name), data.components).value();
            auto patch = ComponentPatch::make(version, {{type, raw}}, {}, {});
            const auto result = play({items::goat_horn, 1, 0, patch});
            require(result && result->duration == 140 && result->range == 256.f && result->sound.id == base + i &&
                    std::ranges::equal(result->sound.bytes, Writer().varint(base + i + 1).bytes()), name);
            require(!play({items::stone, 1, 0, patch}), "an instrument component does not turn stone into a horn");
            if (version == 772) {
                const auto late = Writer().boolean(false).string(name).take();
                patch = ComponentPatch::make(version, {{type, late}}, {}, {});
                const auto named = play({items::goat_horn, 1, 0, patch});
                require(named && named->sound.id == base + i, "late-bound resource name");
            }
            ++i;
        }
        const auto custom = [&](float duration, bool trailing) {
            Writer w;
            if (version == 772) w.boolean(true);
            w.varint(0).varint(0).string("x:call").boolean(true).f32(8.f).f32(duration).f32(19.5f);
            nbt::write_network(w, nbt::Tag::string("Bell"));
            if (trailing) w.u8(0);
            return play({items::goat_horn, 1, 0, ComponentPatch::make(version, {{type, w.take()}}, {}, {})});
        };
        const auto tiny = custom(0.01f, false);
        require(tiny && !tiny->duration, "positive duration can round down to zero ticks");
        for (const float seconds : {1e10f, std::numeric_limits<float>::max()}) {
            const auto long_sound = custom(seconds, false);
            require(long_sound && long_sound->duration == std::numeric_limits<std::int32_t>::max(),
                    "the observed signed tick count saturates for large durations");
        }
        require(!custom(1.f, true), "malformed overrides do not fall back");
        const auto retained = custom(1.99f, false);
        data = {};
        require(retained && retained->duration == 39 && retained->range == 19.5f &&
                retained->sound.id == -1 && retained->sound.name == "x:call" && retained->sound.range == 8.f,
                "inline sound survives destruction of the inventory and registry");
        auto bytes = retained->sound.bytes;
        const auto decoded = contracts::item_sound(version, bytes);
        require(decoded && decoded->name == "x:call" && decoded->range == 8.f && bytes.empty(),
                "the complete holder remains available to the wire writer");
        require(std::ranges::equal(initial->sound.bytes, Writer().varint(base + 1).bytes()),
                "registered holder also retains its owner");
    }
}

} // namespace
} // namespace circuit::test
