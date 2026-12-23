// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/jukebox.hpp>

namespace {
using namespace circuit::test;
using dispenser::Rack;
constexpr BlockPos deck{8, 64, 8};
constexpr PlayerKey dj{3, 42};
constexpr auto surface = DimensionId::overworld;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

struct Music : Rack {
    explicit Music(const char* version) : Rack(version, surface) {
        auto profile = std::make_shared<GameData>();
        profile->jukebox_song = [](const ItemStack& item) -> std::optional<GameData::JukeboxSong> {
            if (item.item == items::music_disc_11) return GameData::JukeboxSong{0, 1, 11};
            return {};
        };
        options.data = std::move(profile);
        open(strict->dump());
        const auto block = registry::find_block(bundle.schema.content_release, "jukebox").value();
        step({place(deck, BlockState::registered(registry::block(block).default_state)),
              place({6, 63, 8}, blocks::stone()), PlayerPresence{dj, {6.5, 64, 8.5}}, PlayerMode{dj, 0}});
    }
    PlayerUse use(std::uint8_t slot = hotbar_first) const {
        return {dj, slot, deck, Direction::north, Direction::east, Direction::east, false, true, 3, 3};
    }
    BlockEntity at(BlockPos pos = deck) const { return strict->block_entity(surface, pos).value().value(); }
    void cue(std::uint64_t code) const {
        const auto events = of_kind(strict->events(), TraceKind::jukebox_playback);
        require(!code ? events.empty() : events.size() == 1 && events.front().pos == deck &&
                events.front().a == code && !events.front().b && !events.front().c, "one local jukebox effect");
    }
    void note(bool expected) const {
        const auto notes = of_kind(strict->events(), TraceKind::jukebox_note);
        require(!expected ? notes.empty() : notes.size() == 1 && notes[0].a <= 3 &&
                notes[0].key.phase == Phase::block_entities && notes[0].pos == deck, "notes at elapsed 0, 20, ...");
    }
};

CIRCUIT_TEST("jukebox plays one full song, holds its disc when power drops, then ejects it once") {
    constexpr auto light = deck.relative(Direction::north);
    constexpr auto comparator = deck.relative(Direction::east, 2);
    const ItemStack disc{items::music_disc_11, 1};
    for (auto version : versions) {
        Music m(version);
        m.step({place(light, blocks::lamp()), place(deck.relative(Direction::east), blocks::stone()),
                place(comparator.relative(Direction::down), blocks::stone()),
                place(comparator, blocks::comparator(Direction::east)), SetPlayerSlot{dj, offhand_slot, disc},
                m.use(offhand_slot)});
        m.cue(1010);
        m.note(true);
        require(m.at().jukebox_ticks == 1 && m.at().slots.front() == disc &&
                m.strict->player(dj)->slots[offhand_slot].empty() && m.strict->block(surface, light) == blocks::lamp(true),
                "one debit and immediate weak power");
        for (int step = 2; step <= 21; ++step) {
            m.step();
            m.note(step == 21);
            m.cue(0);
            if (step == 10) m.open(m.strict->dump());
        }
        require(m.at(comparator).signal == 11 && m.at().jukebox_ticks == 21, "comparator through stone during playback");
        m.step();
        m.cue(1011);
        m.note(false);
        require(m.at().jukebox_ticks == -1 && m.at().slots.front() == disc, "stopped, still inserted");
        for (int i = 0; i < 5; ++i) m.step();
        require(m.strict->block(surface, light) == blocks::lamp(false) && m.at(comparator).signal == 11,
                "the stopped record holds its comparator level but gives no power");
        m.step({PlayerPresence{dj, {6.5, 64, 8.5}}, m.use()});
        m.cue(0);
        const auto drops = of_kind(m.strict->events(), TraceKind::entity_spawned);
        require(drops.size() == 1 && m.at().slots.front().empty() &&
                m.strict->appearance(surface, {drops.front().a})->item().stack == disc, "one intact disc released");
    }
}

CIRCUIT_TEST("jukebox hoppers skip incompatible stacks and only pull after the song ends") {
    const auto source = deck.relative(Direction::up);
    const auto receiver = deck.relative(Direction::down);
    for (auto version : versions) {
        Music m(version);
        m.step({place(source, blocks::hopper()), place(receiver, blocks::hopper()),
                insert(source, 0, items::stone, 2), insert(source, 1, items::music_disc_11, 1)});
        m.cue(1010);
        require(m.at(source).slots[0].count == 2 && m.at(source).slots[1].empty() && m.at().playing() &&
                m.at(receiver).slots[0].empty(), "only the compatible second slot is taken");
        for (int i = 0; i < 21; ++i) {
            m.step();
            require(m.at(receiver).slots[0].empty(), "no extraction while playing");
        }
        for (int i = 0; i < 10 && m.at(receiver).slots[0].empty(); ++i) m.step();
        require(m.at(receiver).slots[0].item == items::music_disc_11 && m.at().slots[0].empty() &&
                jukebox_record(m.strict->block(surface, deck).value()) == false, "hopper extracts the finished record");
    }
}

CIRCUIT_TEST("restricted jukebox use cannot place a different item after an earlier block edit") {
    for (auto version : versions) {
        Music m(version);
        auto click = m.use();
        click.jukebox_only = true;
        click.face = Direction::up;
        m.step({SetPlayerSlot{dj, hotbar_first, {items::stone, 2}}, place(deck, blocks::stone()), click});
        m.cue(0);
        require(m.strict->player(dj)->slots[hotbar_first].count == 2 &&
                m.strict->block(surface, deck.relative(Direction::up)) == blocks::air() &&
                of_kind(m.strict->events(), TraceKind::command_rejected).size() == 1,
                "stale input neither builds nor consumes");
    }
}
CIRCUIT_TEST("a dropper inserts a playable record or retains an unsuitable stack") {
    const auto feeder = deck.relative(Direction::east);
    for (auto version : versions) for (const auto item : {items::music_disc_11, items::stone}) {
        Music m(version);
        m.step({place(feeder, blocks::dispenser(Direction::west, true)), insert(feeder, 0, item, 1)});
        m.step({place(feeder.relative(Direction::east), blocks::redstone_block())});
        for (int i = 0; i < 3; ++i) m.step();
        const bool accepted = item == items::music_disc_11;
        require(m.at().playing() == accepted && m.at(feeder).slots.front().empty() == accepted &&
                of_kind(m.strict->events(), TraceKind::entity_spawned).empty(), "matching one-slot transfer");
        m.cue(accepted ? 1010 : 0);
    }
}

CIRCUIT_TEST("operator record replacement can stop playback without clearing the slot") {
    for (auto version : versions) {
        Music m(version);
        m.step({InsertItem{deck, 0, {items::music_disc_11, 1}, true}});
        m.cue(1010);
        m.step({InsertItem{deck, 0, {items::stone, 1}, true}});
        m.cue(1011);
        require(m.at().slots.front().item == items::stone && !m.at().playing() &&
                jukebox_record(m.strict->block(surface, deck).value()) == true, "silent occupied box");
        m.step({InsertItem{deck, 0, {}, true}});
        m.cue(0);
        require(jukebox_record(m.strict->block(surface, deck).value()) == false, "the slot is empty");
    }
}
} // namespace
