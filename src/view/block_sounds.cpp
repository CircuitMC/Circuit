// SPDX-License-Identifier: AGPL-3.0-only
#include "block_sounds.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <bit>

namespace circuit::view::block_sounds {
std::optional<Heard> of(const contracts::TraceRecord& e, std::int32_t protocol) {
    using enum contracts::SoundEvent;
    namespace registry = gameplay::registry;
    const auto bits = static_cast<std::uint32_t>(e.a >> 32);
    const auto index = static_cast<std::uint32_t>(e.a >> 8 & 0xffffff);
    if (index >= registry::block_count()) return {};
    const auto block = registry::game_name(static_cast<std::uint16_t>(index));
    const float pitch = bits ? std::bit_cast<float>(bits) : 1.0f;
    const auto find = [&](std::string_view block) -> const Row* {
        const auto rows = table();
        for (auto at = std::ranges::lower_bound(rows, block, {}, &Row::block); at != rows.end() && at->block == block; ++at)
            if (!at->protocol || at->protocol == protocol) return &*at;
        return nullptr;
    };
    const auto* row = find(block);
    // The form of an item that hangs on a wall sounds as the one that stands.
    if (const auto wall = block.find("wall_"); !row && wall != block.npos) row = find(std::string(block).erase(wall, 5));
    const auto plain = [&](std::string_view name, float volume = 1.0f) { return Heard{std::string(name), volume, pitch}; };
    const auto from_row = [&](std::string_view Row::* sound) -> std::optional<Heard> {
        return row && !(row->*sound).empty() ? std::optional(plain(row->*sound)) : std::nullopt;
    };
    switch (static_cast<contracts::SoundEvent>(e.a & 255)) {
    case block_placed:
        if (!row || row->placed.empty()) return {};
        return Heard{std::string(row->placed), row->volume, row->pitch};
    case block_opened: case block_closed: {
        const bool open = static_cast<contracts::SoundEvent>(e.a & 255) == block_opened;
        for (const std::string_view box : {"ender_chest", "chest", "barrel", "shulker_box"})
            if (block.ends_with(box)) return plain("block." + std::string(box) + (open ? ".open" : ".close"), 0.5f);
        return from_row(open ? &Row::on : &Row::off);
    }
    case block_pressed: return from_row(&Row::on);
    case block_released: return from_row(&Row::off);
    case lever_click: return plain("block.lever.click", 0.3f);
    case comparator_click: return plain("block.comparator.click", 0.3f);
    case composter_empty: return plain("block.composter.empty");
    case composter_ready: return plain("block.composter.ready");
    case bookshelf_insert: return plain("block.chiseled_bookshelf.insert");
    case bookshelf_insert_enchanted: return plain("block.chiseled_bookshelf.insert.enchanted");
    case bookshelf_pickup: return plain("block.chiseled_bookshelf.pickup");
    case bookshelf_pickup_enchanted: return plain("block.chiseled_bookshelf.pickup.enchanted");
    case book_put: return plain("item.book.put");
    case berries_pick: return plain(block == "sweet_berry_bush" ? "block.sweet_berry_bush.pick_berries" : "block.cave_vines.pick_berries");
    case tnt_primed: return plain("entity.tnt.primed");
    case anchor_charge: return plain("block.respawn_anchor.charge");
    case compass_lock: {
        auto lock = plain("item.lodestone_compass.lock");
        lock.player = true;
        return lock;
    }
    case zombie_destroy_egg: {
        auto crunch = plain("entity.zombie.destroy_egg", 0.5f);
        crunch.hostile = true;
        return crunch;
    }
    case turtle_egg_break: return plain("entity.turtle.egg_break", 0.7f);
    case piston_extend: return plain("block.piston.extend", 0.5f);
    case piston_contract: return plain("block.piston.contract", 0.5f);
    case plant_crop: return plain("block.growing_plant.crop");
    default: return {};
    }
}

std::optional<Heard> placed(gameplay::BlockState s, std::int32_t protocol) {
    const auto state = gameplay::physics::registry_state_of(s);
    const auto block = state ? gameplay::registry::block_of(*state) : std::nullopt;
    if (!block) return {};
    contracts::TraceRecord e;
    e.kind = contracts::TraceKind::sound_played;
    e.a = static_cast<std::uint64_t>(contracts::SoundEvent::block_placed) | std::uint64_t{*block} << 8;
    return of(e, protocol);
}
} // namespace circuit::view::block_sounds
