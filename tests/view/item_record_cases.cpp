// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "avatar_fixture.hpp"
#include <circuit/gameplay/rng.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

// Items that the rules make larger than any single input. Whatever a running
// world holds, its checkpoint and its log must give back after a restart.
namespace circuit::test {
namespace {
using namespace avatar;
constexpr const char* releases[]{"java-1.21.4", "java-1.21.8"};
constexpr std::size_t mebibyte = 1u << 20;

// A custom_data component of about `bytes` bytes that does not compress.
ComponentPatch bulky(std::int32_t protocol, std::size_t bytes, std::uint64_t seed) {
    const auto& codec = *protocol::ComponentCodec::for_protocol(protocol);
    gameplay::Rng random(seed);
    protocol::Writer w;
    const auto count = static_cast<std::int32_t>(bytes / 8);
    w.u8(10).u8(12).u16(1).u8('x').i32(count);
    for (std::int32_t i = 0; i < count; ++i) w.i64(static_cast<std::int64_t>(random.next()));
    w.u8(0);
    return ComponentPatch::make(protocol, {{codec.type_id("custom_data").value(), w.take()}}, {}, {});
}

struct Directory {
    std::filesystem::path path;
    Directory() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-items-XXXXXX").string();
        require(::mkdtemp(name.data()), "create world");
        path = name;
    }
    ~Directory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

const char* pack_of(std::string_view version) {
    return official_jar(version == "java-1.21.4" ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
}

struct Saved {
    Directory dir;
    app::Config config;
    std::shared_ptr<const server::ServerData> data;
    std::unique_ptr<app::World> world;
    Saved(const char* version, const char* jar)
        : config(app::parse_config("player-rules=v15\nentity-namespace=6514614b-38ea-4024-b27d-e4754881f540\n"
                                   "seed=41\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=1000\n")) {
        config.version = version;
        config.world = dir.path;
        config.omit_pristine_columns = true;
        // Only a server with item data can put contents into an item.
        config.packs = {jar, {}};
        data = app::load_world_data(config);
        world = std::make_unique<app::World>(config, *data, app::World::Open::play);
        tick({AddTicket{900, {0, 0}, 2, TicketType::forced, 31, 0}});
        tick({});
    }
    std::int32_t protocol() const { return config.bundle().protocol; }
    void tick(std::vector<CommandBody> group) {
        for (auto& body : group) require(world->commands().admit(std::move(body)).has_value(), "admitted");
        world->advance();
    }
    // Ends the process without a save, or after one, and opens the world again.
    void restart(bool save) {
        if (save) world->save(world->next_ticket());
        const auto before = world->read_engine().dump();
        world.reset();
        world = std::make_unique<app::World>(config, *data, app::World::Open::existing);
        const auto after = world->read_engine().dump();
        require(after.players == before.players && after.levels.size() == before.levels.size() &&
                after.levels[0].entities == before.levels[0].entities &&
                after.levels[0].block_entities == before.levels[0].block_entities,
                "a restart gives back every item");
    }
    std::vector<ItemStack> items() const {
        std::vector<ItemStack> out;
        for (const auto& level : world->read_engine().dump().levels)
            for (const auto& e : level.entities)
                if (e.kind == gameplay::EntityKind::item) out.push_back(e.item().stack);
        return out;
    }
};

constexpr BlockPos at{4, 100, 4};

std::vector<ItemStack> fill(Saved& s, std::span<const ItemStack> stacks) {
    s.tick({SetBlock{at, gameplay::blocks::shulker_box(Direction::up).raw(), std::nullopt}});
    std::vector<ItemStack> filled(27);
    std::vector<CommandBody> group;
    for (std::size_t i = 0; i < stacks.size(); ++i) {
        filled[i] = stacks[i];
        group.push_back(InsertItem{at, static_cast<std::uint8_t>(i), stacks[i]});
    }
    s.tick(std::move(group));
    return filled;
}

CIRCUIT_TEST("a shulker box of large stacks survives a save, a restart and recovery from the log alone") {
    const auto box = gameplay::items::by_name("minecraft:shulker_box").value();
    for (auto version : releases) {
        const auto* jar = pack_of(version);
        if (!jar) continue;
        Saved s(version, jar);
        std::vector<ItemStack> stacks;
        for (int i = 0; i < 27; ++i) stacks.push_back({items::stone, 1, 0, bulky(s.protocol(), mebibyte - 64, i + 1)});
        const auto filled = fill(s, stacks);
        s.tick({PlayerPresence{player, {4.5, 200, 4.5}}, PlayerMode{player, 0}, PlayerBreak{player, at, true, 36}});
        const auto dropped = s.items();
        require(dropped.size() == 1 && dropped[0].item == box && dropped[0].components.value_bytes() > 26 * mebibyte,
                "one box with everything in it");
        s.restart(false);
        s.restart(true);
        const auto contents = s.data->game->container_of(s.items().at(0).components);
        require(contents && *contents == filled, "the box still holds every stack");
        // A single file, as a conversion writes it.
        const auto state = s.world->read_engine().dump();
        const storage::Checkpoint whole{version, std::string(portal_rules), 41, state, {}};
        const auto decoded = storage::decode_checkpoint(storage::encode_checkpoint(whole),
                                                        {.expected_entity_namespace = state.entity_namespace});
        require(decoded && *decoded == whole, "a whole checkpoint reads back");
    }
}

CIRCUIT_TEST("full books in any script fill a shulker box that survives a restart") {
    for (auto version : releases) {
        const auto* jar = pack_of(version);
        if (!jar) continue;
        for (const std::string_view letter : {"\xE2\x82\xAC", "\xF0\x90\x8D\x88"}) {
            const int units = letter.size() == 4 ? 2 : 1;
            const auto text = [&](int length) {
                std::string out;
                for (int i = 0; i < length / units; ++i) out += letter;
                return out;
            };
            Saved s(version, jar);
            // What a survival player can write by hand.
            s.tick({PlayerPresence{player, {4.5, 200, 4.5}}, PlayerMode{player, 0},
                    SetPlayerSlot{player, 36, {items::by_name("minecraft:writable_book").value(), 1}}});
            s.tick({EditBook{player, 36, std::vector<std::string>(max_book_pages, text(1024)), text(32), "Alice"}});
            const auto book = s.world->read_engine().player(player)->slots[36];
            require(book.item == items::by_name("minecraft:written_book").value() && book.components.value_bytes() > 200'000,
                    "a signed book");
            const auto filled = fill(s, std::vector<ItemStack>(27, book));
            s.tick({PlayerBreak{player, at, true, 36}});
            require(s.items().size() == 1, "one box");
            s.restart(false);
            s.restart(true);
            const auto contents = s.data->game->container_of(s.items().at(0).components);
            require(contents && *contents == filled, "every book is in the box");
        }
    }
}

CIRCUIT_TEST("a stack that an edit grew past the input limit can still be logged and saved") {
    for (auto version : releases) {
        const auto* jar = pack_of(version);
        if (!jar) continue;
        Saved s(version, jar);
        // An anvil's name on a stack that was already as large as an input may be.
        const auto type = protocol::ComponentCodec::for_protocol(s.protocol())->type_id("custom_name").value();
        auto grown = bulky(s.protocol(), mebibyte - 64, 5);
        std::vector<ComponentPatch::Added> added(grown.added().begin(), grown.added().end());
        std::vector<std::byte> name{std::byte{8}, std::byte{0}, std::byte{100}};
        name.resize(103, std::byte{'n'});
        added.push_back({type, name});
        std::ranges::sort(added, {}, &ComponentPatch::Added::type);
        const ItemStack meal{items::by_name("minecraft:apple").value(), 2, 0,
                             ComponentPatch::make(s.protocol(), std::move(added), {}, {})};
        require(meal.components.value_bytes() > mebibyte, "larger than one input");
        s.tick({PlayerPresence{player, {4.5, 200, 4.5}}, PlayerMode{player, 0}, SetPlayerSlot{player, 36, meal}});
        s.tick({ConsumeItem{player, 36, meal, false, {4.5, 201, 4.5}}});
        s.restart(false);
        s.restart(true);
        const auto held = s.world->read_engine().player(player)->slots[36];
        require(held.count == 1 && held.components == meal.components, "one was eaten and the other kept its data");
    }
}

CIRCUIT_TEST("a shulker box whose contents do not fit an item drops them instead of losing them") {
    for (auto version : releases) {
        const auto* jar = pack_of(version);
        if (!jar) continue;
        Saved s(version, jar);
        const auto& codec = *protocol::ComponentCodec::for_protocol(s.protocol());
        const auto type = codec.type_id("container").value();
        const auto* tables = protocol::ContentTables::for_protocol(s.protocol());
        const auto chest = tables->item_id("minecraft:chest").value();
        // The deepest nesting that an input may have. The box would add a level.
        protocol::Writer w;
        for (int i = 0; i < 16; ++i) w.varint(1).varint(1).varint(chest).varint(1).varint(0).varint(type);
        w.varint(0);
        const ItemStack deep{items::by_name("minecraft:chest").value(), 1, 0,
                             ComponentPatch::make(s.protocol(), {{type, w.take()}}, {}, {})};
        const ItemStack plain{items::stone, 7};
        fill(s, std::vector{deep, plain});
        s.tick({PlayerPresence{player, {4.5, 200, 4.5}}, PlayerMode{player, 0}, PlayerBreak{player, at, true, 36}});
        const auto dropped = s.items();
        const auto count = [&](const ItemStack& stack) { return std::ranges::count(dropped, stack); };
        require(count(deep) == 1 && count(plain) == 1 && dropped.size() == 3, "both stacks and the empty box");
        s.restart(false);
        s.restart(true);
    }
}
// The pickup rule of an arrow and the marker on the item that it carries are
// separate: only a bow and a player's crossbow derive the first from the second.
CIRCUIT_TEST("a flying arrow carries any ammunition across a save and a restart") {
    for (auto version : releases) {
        const auto* jar = pack_of(version);
        if (!jar) continue;
        const auto shoot = [&](std::vector<CommandBody> setup, std::vector<CommandBody> trigger, const ItemStack& expected) {
            Saved s(version, jar);
            s.tick(std::move(setup));
            s.tick(std::move(trigger));
            for (int i = 0; i < 8; ++i) s.tick({});
            const auto state = s.world->read_engine().dump();
            const auto& entities = state.overworld().entities;
            const auto shot = std::ranges::find(entities, gameplay::EntityKind::arrow, &gameplay::Entity::kind);
            require(shot != entities.end() && shot->arrow().shot && shot->arrow().shot->projectile == expected,
                    "the arrow carries its item");
            s.restart(false);
            s.restart(true);
        };
        const auto data = [&] {
            Saved s(version, jar);
            return s.data;
        }();
        const auto marked = data->game->with_intangible_projectile({items::arrow, 1}).value();
        shoot({SetBlock{at, gameplay::blocks::dispenser(Direction::up).raw(), std::nullopt}, InsertItem{at, 0, marked}},
              {SetBlock{at.relative(Direction::down), gameplay::blocks::redstone_block().raw(), std::nullopt}},
              marked);
        // A crossbow fires whatever it was loaded with.
        const ItemStack stone{items::stone, 1};
        ItemStack loaded{items::crossbow, 1};
        loaded.components = data->game->with_charged_projectiles({}, std::vector{stone}).value();
        shoot({PlayerPresence{player, {4.5, 100, 4.5}}, PlayerMode{player, 0}, SetPlayerSlot{player, 36, loaded}},
              {PlayerCrossbow{player, 36, 0, 0, -90, 7}}, stone);
    }
}
} // namespace
} // namespace circuit::test
