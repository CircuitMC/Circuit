// SPDX-License-Identifier: AGPL-3.0-only
#include "jukebox_songs.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/items.hpp>
#include <cmath>
#include <limits>
#include <map>

namespace circuit::server {
namespace {
using Song = gameplay::GameData::JukeboxSong;
namespace items = gameplay::items;

struct Songs {
    std::int32_t protocol_id{};
    std::uint16_t type{};
    std::map<std::int32_t, Song> registered;
    std::map<std::uint16_t, Song> discs;

    std::optional<Song> operator()(const contracts::ItemStack& stack) const {
        const auto& patch = stack.components;
        if (stack.empty() || (!patch.empty() && patch.protocol() != protocol_id)) return {};
        if (std::ranges::find(patch.removed(), type) != patch.removed().end()) return {};
        for (const auto& part : patch.added()) {
            if (part.type != type) continue;
            protocol::Reader reader(part.value);
            const auto holder = reader.boolean();
            const auto id = reader.varint();
            if (!holder || !*holder || !id || *id <= 0 ||
                (protocol_id == 769 && !reader.boolean()) || reader.remaining()) return {};
            const auto song = registered.find(*id - 1);
            if (song != registered.end()) return song->second;
            return {};
        }
        const auto it = discs.find(stack.item);
        if (it == discs.end()) return {};
        return it->second;
    }
};
} // namespace

void bind_jukebox_songs(gameplay::GameData& game, const data::DataPacks& packs, const protocol::ComponentCodec& codec,
                        const protocol::ComponentContext& context) {
    const auto* definitions = packs.resources("jukebox_song");
    const auto type = codec.type_id("jukebox_playable");
    if (!definitions || !type || !context.id_of) return;
    Songs songs{codec.protocol(), *type, {}, {}};
    for (const auto& [key, source] : *definitions) {
        const auto id = context.id_of("jukebox_song", key);
        const auto value = auth::Json::parse(source);
        if (!id || *id >= std::numeric_limits<std::int32_t>::max() || !value) continue;
        const auto* length = value->find("length_in_seconds");
        const auto* output = value->find("comparator_output");
        if (!length || !output || length->kind() != auth::Json::Kind::number || output->kind() != auth::Json::Kind::number) continue;
        const auto seconds = length->as_number();
        const auto signal = output->as_number();
        if (!std::isfinite(seconds) || seconds <= 0 || seconds > std::numeric_limits<float>::max() ||
            !std::isfinite(signal) || signal < 0 || signal > 15 || signal != std::floor(signal)) continue;
        const auto ticks = static_cast<float>(seconds) * 20.f;
        constexpr auto maximum = std::numeric_limits<std::int32_t>::max();
        const Song entry{static_cast<std::int32_t>(*id), ticks >= static_cast<float>(maximum) ? maximum : static_cast<std::int32_t>(ticks),
                         static_cast<std::uint8_t>(signal)};
        songs.registered.emplace(entry.index, entry);
    }
    // The built-in discs name their default registry entry. Resolve once
    // against this release, as the numerical order changes between them.
    constexpr std::string_view prefix = "minecraft:music_disc_";
    for (std::uint16_t item = items::music_disc_11; item <= items::music_disc_ward; ++item) {
        const auto name = items::info(item)->name;
        if (!name.starts_with(prefix)) continue;
        const auto id = context.id_of("jukebox_song", name.substr(prefix.size()));
        if (!id || *id >= std::numeric_limits<std::int32_t>::max()) continue;
        if (const auto found = songs.registered.find(static_cast<std::int32_t>(*id)); found != songs.registered.end())
            songs.discs.emplace(item, found->second);
    }
    game.jukebox_song = std::move(songs);
}

} // namespace circuit::server
