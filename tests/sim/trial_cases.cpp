// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/contracts/trial_event.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace {
using namespace circuit::test;
using Mode = trial_cell::Phase;
using Sound = trial_event::Sound;
constexpr BlockPos center{7, 64, 7};
constexpr PlayerKey alice{6, 70};
constexpr auto games = {"java-1.21.4", "java-1.21.8"};

struct PairReward final : RewardTable {
    const std::string& sequence() const noexcept override { static const std::string name; return name; }
    SequenceIdHash sequence_hash() const noexcept override { return {}; }
    std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom&, const RewardContext&) const override {
        return std::vector<ItemStack>{{items::egg, 3}, {items::arrow, 5}};
    }
};

struct Chamber : dispenser::Rack {
    explicit Chamber(const char* game, const char* table = "lab:pair") : Rack(game, DimensionId::overworld) {
        auto data = std::make_shared<GameData>();
        data->reward_tables[table] = std::make_shared<PairReward>();
        options.data = data;
        open(strict->dump());
    }
    auto records(TraceKind kind) const { return of_kind(strict->events(), kind); }
    auto sounds() const {
        std::vector<Sound> result;
        for (const auto& cue : records(TraceKind::trial_sound)) {
            require(trial_event::sound(cue), "valid trial sound");
            result.push_back(static_cast<Sound>(cue.a));
        }
        return result;
    }
    trial::Record data() const {
        const auto box = strict->block_entity(level, center);
        require(box && *box && (*box)->trial, "live trial cell");
        return (*box)->trial;
    }
    auto state() const { return trial_cell::read(strict->block(level, center).value()); }
    SetBlock make(std::string_view name, trial::Record record) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        const auto block = BlockState::registered(registry::block(id).default_state);
        SetBlock set{center, block.raw(), {}, true};
        set.trial = std::move(record);
        return set;
    }
    void before(Tick time) {
        require(time > strict->time() && time - strict->time() <= 80, "bounded chamber deadline");
        while (strict->time() + 1 < time) step();
    }
};

CIRCUIT_TEST("vault denial, single debit, saved payout order and viewer exclusion") {
    for (auto version : games) {
        Chamber rack(version);
        trial::Vault box;
        box.key = {items::trial_key, 1};
        box.loot = "lab:pair";
        PlayerUse use{alice, hotbar_first, center, Direction::up, Direction::east, Direction::east, false, true, 3, 3};
        use.vault_key_only = true;
        rack.step({PlayerPresence{alice, {4.5, 64, 7.5}}, PlayerMode{alice, 0},
                   rack.make("vault", trial::Record(box))});
        require(rack.state().phase == Mode::active && rack.data().vault()->connected == std::vector{alice},
                "living viewer at distance three");
        rack.step({SetPlayerSlot{alice, hotbar_first, {items::arrow, 2}}, use, use});
        require(rack.sounds() == std::vector{Sound::bad_key} && rack.strict->player(alice)->slots[hotbar_first].count == 2,
                "one wrong key sound and no debit");
        const auto last = rack.data().vault()->last_failure.value();
        rack.open(rack.strict->dump());
        // A use reads the preceding clock: this one is fourteen ticks later.
        rack.before(last + 15);
        rack.step({use});
        require(rack.sounds().empty(), "rate limit survives restore");
        rack.step({use});
        require(rack.sounds() == std::vector{Sound::bad_key}, "retry after fifteen");
        rack.step({SetPlayerSlot{alice, hotbar_first, {items::trial_key, 2}}, use, use});
        const auto after = *rack.data().vault();
        require(rack.sounds() == std::vector{Sound::unlock} && rack.state().phase == Mode::unlocking &&
                after.rewarded == std::vector{alice} && after.connected.empty() && after.pending.size() == 2 &&
                after.display == ItemStack{items::arrow, 5} && after.resumes == rack.strict->time() - 1 + 14 &&
                rack.strict->player(alice)->slots[hotbar_first] == ItemStack{items::trial_key, 1}, "one reward reservation");
        rack.before(after.resumes);
        rack.step();
        require(rack.state().phase == Mode::ejecting && rack.sounds() == std::vector{Sound::vault_open} &&
                rack.records(TraceKind::entity_spawned).empty(), "open before the first ejection");
        for (auto stack : {ItemStack{items::arrow, 5}, ItemStack{items::egg, 3}}) {
            const auto current = *rack.data().vault();
            require(current.display == stack, "tail is the next stack");
            rack.open(rack.strict->dump());
            rack.before(current.resumes);
            const auto saved = rack.step();
            const auto drops = rack.records(TraceKind::entity_spawned);
            const auto events = rack.records(TraceKind::trial_event);
            require(drops.size() == 1 && events.size() == 1 && events.front().a == 3017 &&
                    rack.sounds() == std::vector{Sound::vault_eject}, "one visible payout every twenty ticks");
            const auto item = std::ranges::find(saved.overworld().entities, EntityId{drops.front().a}, &Entity::id);
            require(item != saved.overworld().entities.end() && item->item().stack == stack, "exact stack");
        }
        rack.before(rack.data().vault()->resumes);
        rack.step();
        require(rack.sounds() == std::vector{Sound::vault_close} && rack.state().phase == Mode::inactive &&
                rack.data().vault()->rewarded == std::vector{alice}, "already rewarded viewer cannot reopen");
    }
}

CIRCUIT_TEST("the ominous block flag alone leaves a bare vault keyed to the ordinary trial key") {
    // The six 1.21.8 vault uses in clicks.txt. The drops vary, so use
    // a fixed table and check the relation of the display to the queue.
    for (bool ominous : {false, true}) for (auto item : {items::trial_key, items::ominous_trial_key, items::dirt}) {
        Chamber rack("java-1.21.8", "minecraft:chests/trial_chambers/reward");
        auto set = rack.make("vault", {});
        set.state = trial_cell::update(registry_block("vault"), Mode::inactive, ominous).raw();
        const ItemStack hand{item, 1};
        rack.step({PlayerPresence{alice, {7.5, 64, 10.5}}, PlayerMode{alice, 0}, set,
                   SetPlayerSlot{alice, hotbar_first, hand}});
        PlayerUse use{alice, hotbar_first, center, Direction::south, Direction::north, Direction::north, false, true, 3, 3};
        use.vault_key_only = true;
        rack.step({use});
        const auto saved = *rack.data().vault();
        const auto held = rack.strict->player(alice)->slots[hotbar_first];
        require(rack.state().ominous == ominous && saved.key == ItemStack{items::trial_key, 1}, "flag and key are independent");
        if (item == items::trial_key) {
            require(held.empty() && rack.sounds() == std::vector{Sound::unlock} && rack.state().phase == Mode::unlocking &&
                    saved.rewarded == std::vector{alice} && saved.connected.empty() && !saved.pending.empty() &&
                    saved.total == static_cast<int>(saved.pending.size()) && saved.display == saved.pending.back(),
                    "consume the key, reserve the drops and show the last stack");
        } else {
            require(held == hand && rack.sounds() == std::vector{Sound::bad_key} && rack.state().phase == Mode::active &&
                    saved.rewarded.empty() && saved.pending.empty() && saved.connected == std::vector{alice} && !saved.display.empty(),
                    "keep the hand, connection and preview on denial");
        }
    }
}

CIRCUIT_TEST("a large pending vault stack survives ejection and restore when its display copy cannot fit") {
    for (auto version : games) {
        Chamber rack(version);
        // custom_data containing a 512 KiB byte array. Two copies with
        // their headers exceed the vault's one MiB component budget.
        std::vector<std::byte> bytes{std::byte{10}, std::byte{7}, std::byte{0}, std::byte{1}, std::byte{'x'},
                                     std::byte{0}, std::byte{8}, std::byte{0}, std::byte{0}};
        bytes.resize(bytes.size() + (1u << 19) + 1);
        const ItemStack prize{items::egg, 1, 0, ComponentPatch::make(rack.bundle.protocol, {{0, std::move(bytes)}}, {}, {})};
        trial::Vault box;
        box.key = {items::trial_key, 1};
        box.rewarded = {alice};
        box.display = {items::arrow, 1};
        box.pending = {prize, box.display};
        box.total = 2;
        auto set = rack.make("vault", trial::Record(box));
        set.state = trial_cell::update(registry_block("vault"), Mode::ejecting, false).raw();
        const auto after = rack.step({set});
        const auto record = rack.data();
        require(record.valid(rack.bundle.protocol) && record.vault()->display.empty() &&
                record.vault()->pending == std::vector{prize} && record.vault()->rewarded == std::vector{alice},
                "only the oversized display copy is omitted");
        require(trial::decode(trial::encode(record), true) == record, "payout still fits the saved record");
        const circuit::storage::Checkpoint point{version, std::string(portal_rules), 23, after, {}};
        const auto saved = circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(point));
        require(saved && *saved == point, "the checkpoint keeps the pending prize and the first drop");
        rack.open(saved->state);
        rack.before(record.vault()->resumes);
        const auto paid = rack.step();
        const auto drops = rack.records(TraceKind::entity_spawned);
        require(drops.size() == 1 && rack.data().vault()->pending.empty(), "one remaining reward");
        const auto& bodies = paid.overworld().entities;
        const auto child = std::ranges::find(bodies, EntityId{drops.front().a}, &Entity::id);
        require(child != bodies.end() && child->item().stack == prize, "all item components survive");
    }
}

CIRCUIT_TEST("trial egg use replaces both profiles and clears an earlier challenge") {
    for (auto version : games) {
        Chamber rack(version);
        trial::Spawner old;
        old.cooldown = 900;
        old.radius = 11;
        old.players = {{50, 70}};
        old.spawned = 4;
        old.reward = "lab:pair";
        old.ends = 100;
        old.next_item = 32;
        old.items = {{{items::arrow, 1}, 1}};
        PlayerUse use{alice, offhand_slot, center, Direction::up, Direction::east, Direction::east, false, true, 3, 3};
        use.trial_egg_only = true;
        rack.step({PlayerPresence{alice, {4.5, 64, 7.5}}, PlayerMode{alice, 0},
                   rack.make("trial_spawner", trial::Record(old)), SetDifficulty{2},
                   SetPlayerSlot{alice, offhand_slot, {items::pig_spawn_egg, 2}}, use});
        auto s = *rack.data().spawner();
        require(s.players.empty() && !s.spawned && !s.ends && s.reward.empty() && s.items.empty() &&
                !s.next_item && s.radius == 11 && s.cooldown == 900 && s.selected && s.selected->id == "minecraft:pig" &&
                s.normal == s.ominous && rack.state().phase == Mode::waiting &&
                rack.strict->player(alice)->slots[offhand_slot] == ItemStack{items::pig_spawn_egg, 1},
                "reset the counters, retain settings, select the new species");
        for (int i = 0; i < 20 && rack.state().phase == Mode::waiting; ++i) rack.step();
        s = *rack.data().spawner();
        require(s.players == std::vector{alice} && rack.state().phase == Mode::active &&
                s.next == rack.strict->time() + 40, "registration starts the forty tick delay");
    }
}

CIRCUIT_TEST("fang opens once, strikes on negative eight and expires after twenty-two visible turns") {
    for (auto version : games) {
        Chamber rack(version);
        SummonEntity teeth{"minecraft:evoker_fangs", {7.5, 64., 7.5}, {.5, 0., 0.}};
        teeth.fangs.emplace().warmup = 3;
        rack.step({PlayerPresence{alice, teeth.position}, PlayerMode{alice, 0}, teeth});
        rack.step();
        auto state = rack.step();
        require(state.overworld().entities.size() == 1 &&
                state.overworld().entities.front().fangs().warmup == 0 && rack.records(TraceKind::fang_open).empty(),
                "count down at a fixed origin");
        rack.open(state);
        state = rack.step();
        require(rack.records(TraceKind::fang_open).size() == 1 && state.overworld().entities.front().position == teeth.position,
                "open on first negative turn");
        for (int n = 2; n <= 7; ++n) state = rack.step();
        require(rack.strict->player(alice)->avatar->living.health == 20, "no early bite");
        rack.open(state);
        state = rack.step();
        require(rack.records(TraceKind::fang_open).empty() && rack.records(TraceKind::fang_strike).size() == 1 &&
                rack.strict->player(alice)->avatar->living.health == 14 && rack.records(TraceKind::player_impulse).empty(),
                "unowned magic does not push or scale");
        rack.open(state);
        for (int n = 9; n <= 22; ++n) {
            state = rack.step();
            require(rack.records(TraceKind::fang_open).empty() && rack.records(TraceKind::fang_strike).empty() &&
                    state.overworld().entities.front().fangs().active == n, "no second strike");
        }
        require(rack.step().overworld().entities.empty(), "retire on the next turn");
    }
}

CIRCUIT_TEST("suspended rewards honor the prelaunch sound, exact delay, silent mode and ownerless launches") {
    for (auto version : games) for (auto choice : {items::egg, items::fire_charge, items::arrow, items::stone}) {
        Chamber rack(version);
        SummonEntity actor{"minecraft:ominous_item_spawner", {7.5, 68., 7.5}, {.25, .2, 0.}};
        auto& o = actor.ominous_item.emplace();
        o.item = {choice, 3};
        o.after = 40;
        o.silent = choice == items::egg;
        const auto fresh = rack.step({actor});
        require(fresh.overworld().entities.size() == 1 && fresh.overworld().entities.front().tick_count == 1,
                "command appears before entity processing");
        const auto original = fresh.overworld().entities.front().id;
        rack.step();
        rack.step();
        require(rack.records(TraceKind::ominous_item_ready).empty(), "no early warning");
        const auto before = rack.step();
        const auto cues = rack.records(TraceKind::ominous_item_ready);
        require(cues.size() == (o.silent ? 0 : 1) && (cues.empty() || trial_event::item(cues.front())),
                "thirty-six remaining ticks");
        const auto& held = before.overworld().entities.front();
        require(held.position == actor.position && held.velocity == actor.velocity && held.ominous_item().after == 40,
                "delay is fixed and motion does not move the holder");
        rack.open(before);
        for (int n = 5; n < 40; ++n) {
            rack.step();
            require(rack.records(TraceKind::ominous_item_ready).empty() &&
                    rack.records(TraceKind::entity_removed).empty(), "no repeat or premature removal");
        }
        const auto complete = rack.step();
        const auto removed = rack.records(TraceKind::entity_removed);
        const auto launch = rack.records(TraceKind::ominous_item_launch);
        const bool fire = choice == items::fire_charge;
        require(removed.size() == 1 && removed.front().a == original.value && launch.size() == (fire ? 2 : 1) &&
                std::ranges::all_of(launch, trial_event::item) && launch.back().b == 3021 && launch.back().c == 1 &&
                (!fire || launch.front().b == 1018), "emission cues and retirement");
        require(complete.overworld().entities.size() == 1, "one child");
        const auto& child = complete.overworld().entities.front();
        require(child.id != original && child.position == actor.position, "new identity at the held location");
        if (choice == items::stone) require(child.item().stack == o.item, "ordinary stacks remain intact");
        else {
            require(child.velocity.y < 0., "projectile launched downwards");
            if (fire) require(child.kind == EntityKind::small_fireball && child.fireball().item.count == 1, "one charge");
            else if (choice == items::arrow) require(child.arrow().shot && child.arrow().shot->ownerless &&
                child.arrow().shot->pickup_disabled, "anonymous arrows cannot be picked up");
            else require(child.kind == EntityKind::egg && child.egg().thrown->ownerless, "anonymous egg");
        }
        rack.step();
        require(rack.records(TraceKind::ominous_item_launch).empty(), "no second emission");
    }
}
} // namespace
