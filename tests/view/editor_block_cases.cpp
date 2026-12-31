// SPDX-License-Identifier: AGPL-3.0-only
// Structure blocks and jigsaw blocks in both engines. The expected values come
// from recordings of the official servers of 1.21.4 and 1.21.8.
#include "../oracle/oracle_engine.hpp"
#include "../rules/rule_stub.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "live_world.hpp"
#include "../../src/gameplay/editor_tick.hpp"
#include "../../src/server/block_interpreter.hpp"
#include "../../src/server/editor_data.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/world_generator.hpp"
#include "../support/spatial_jigsaw.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/world_generator.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <limits>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
namespace host = circuit::server;
namespace disk = circuit::storage;
namespace ed = circuit::contracts::editor;
constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
constexpr PlayerKey alice{62, 11};
constexpr BlockPos desk{4, 4, 4};

// Answers a request for a jigsaw structure with one block.
struct Pieces final : WorldGenerator {
    mutable std::vector<JigsawRequest> asked;
    Result feature(DimensionId, std::string_view, BlockPos, const GenerationWindow&, LevelRandom&) const override { return {}; }
    Result structure(DimensionId, std::string_view, BlockPos, const GenerationWindow&, LevelRandom&) const override { return {}; }
    bool contains(Kind, std::string_view) const override { return true; }
    Result jigsaw(DimensionId, const JigsawRequest& request, const GenerationWindow&, LevelRandom&) const override {
        asked.push_back(request);
        if (request.pool == "t:nope") return {};
        GeneratedPlacement out;
        out.blocks.push_back({request.pos, blocks::stone(), {}});
        return out;
    }
};

struct Bench {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::shared_ptr<Pieces> pieces = std::make_shared<Pieces>();
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Bench(std::string_view id, WorldGenerator::Handle generator = {}) : bundle(**BundleRegistry::select_for_replay(id, portal_rules)) {
        options.templates = host::template_host(bundle, nullptr, {}, nullptr);
        options.generator = generator ? std::move(generator) : pieces;
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{27, 51};
        initial.next_entity_id = 1;
        restore(initial);
        step({ticket(12, {}, 2), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
              PlayerPresence{alice, {0.5, 7., 2.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "alice"}});
    }

    void restore(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 0, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 0, options, &state);
    }

    void save() {
        disk::Checkpoint c{std::string(bundle.id), std::string(portal_rules), 0, strict->dump(), {}};
        const auto decoded = disk::decode_checkpoint(disk::encode_checkpoint(c));
        require(decoded && *decoded == c, "fields and structures survive a checkpoint");
        restore(decoded->state);
    }

    CommandBody cell(BlockPos p, std::string_view token) const {
        const auto command = std::format("setblock {} {} {} {}", p.x, p.y, p.z, token);
        CommandQueue queue;
        require(host::enqueue_placement(host::command_words(command), {}, bundle, queue) && queue.size() == 1, "the block argument");
        return std::move(queue.drain().front().body);
    }

    void step(std::vector<CommandBody> input = {}) {
        TickInput tick{strict->time() + 1, admit(std::move(input))};
        const auto replay = decode_tick_input(encode_tick_input(tick));
        require(replay && *replay == tick, "a journal keeps every edit");
        strict->advance(tick.commands);
        oracle->advance(replay->commands);
        const auto actual = strict->dump(), expected = oracle->dump();
        require(actual == expected && digest(actual) == digest(expected) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "both engines agree");
    }

    ed::Structure structure(BlockPos p = desk) const {
        const auto be = strict->block_entity(DimensionId::overworld, p);
        require(be && *be && (**be).editor.structure(), "a structure block holds its fields");
        const auto& r = (**be).editor;
        require(host::read_editor_data(host::editor_data(r, bundle.protocol), at(p), bundle.protocol) == r, "the fields survive their save format");
        require(editor_cell::mode(at(p)) == r.structure()->mode, "block and fields show one mode");
        return *r.structure();
    }
    ed::Jigsaw jigsaw(BlockPos p = desk) const {
        const auto be = strict->block_entity(DimensionId::overworld, p);
        require(be && *be && (**be).editor.jigsaw(), "a jigsaw block holds its fields");
        return *(**be).editor.jigsaw();
    }
    BlockState at(BlockPos p) const { return strict->block(DimensionId::overworld, p).value_or(blocks::air()); }

    ed::Answer press(ed::Action action, ed::Structure fields, std::string refused = {}, ed::TemplateHandle offered = {}) {
        EditEditor edit{.player = alice, .pos = desk, .action = action, .cell = ed::Record(std::move(fields)),
                        .refused_name = std::move(refused), .offered = std::move(offered)};
        require(edit.valid(), "a valid edit");
        step({std::move(edit)});
        auto answer = ed::Answer::none;
        for (const auto& e : strict->events()) if (e.kind == TraceKind::editor_answer) answer = static_cast<ed::Answer>(e.a);
        return answer;
    }
};

bool same(BlockState state, std::string_view notation) {
    const auto block = registry::find_block("1.21.8", notation.substr(0, notation.find('[')));
    const auto raw = physics::registry_state_of(state);
    return block && raw && registry::block_of(*raw) == *block;
}

CIRCUIT_TEST("a structure block takes every field of an edit and shows its mode in the world") {
    for (const auto id : versions) {
        Bench b(id);
        b.step({b.cell(desk, "structure_block")});
        const auto fresh = b.structure();
        require(fresh.mode == ed::Mode::load && fresh.offset == BlockPos{0, 1, 0} && fresh.show_box && fresh.ignore_entities, "defaults");
        ed::Structure s;
        s.name = "t:x"; s.metadata = "hello"; s.offset = {1, 2, 3}; s.size = {4, 5, 6}; s.mode = ed::Mode::save;
        s.mirror = ed::Mirror::left_right; s.rotation = ed::Rotation::clockwise_90; s.integrity = .5f; s.seed = 77; s.show_box = false;
        require(b.press(ed::Action::update, s) == ed::Answer::none && b.structure() == s, "all fields");
        b.save();
        require(b.structure() == s, "after a restart");
        s.name.clear();
        require(b.press(ed::Action::update, s, "T:Abc") == ed::Answer::invalid_name && b.structure() == s, "a refused name empties the field");
        b.step({PlayerMode{alice, 0}, EditEditor{.player = alice, .pos = desk, .cell = ed::Record(ed::Structure{})}});
        require(b.structure() == s, "survival changes nothing");
    }
}

CIRCUIT_TEST("a structure save refuses an extra entity instead of truncating the template") {
    // Count the entities that the host can save, without ticking a crowded world.
    struct Room final : circuit::test::rules::RuleStub, TemplateHost {
        using RuleStub::RuleStub;
        Entity item;
        BlockEntity chest{.kind = BlockType::chest, .slots = {}};
        std::size_t count{ed::Template::max_actors + 1};
        Blob saved{std::vector<std::byte>{std::byte{1}}};
        BlockState load_block(BlockPos) override { return blocks::chest(); }
        const BlockEntity* peek_block_entity(BlockPos) override { return &chest; }
        std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override {
            std::vector<EntityId> ids;
            for (std::size_t i = 1; i <= count; ++i) ids.push_back({i});
            return ids;
        }
        const Entity* peek_entity(EntityId id) override { item.id = id; return &item; }
        const TemplateHost* template_host() const noexcept override { return this; }
        Blob save(DimensionId, std::span<const Entity* const> group) const override {
            return group.front()->id.value == 1 ? Blob{} : saved;
        }
        ed::TemplateHandle find(std::string_view) const override { unused(); }
        std::optional<BlockEntity> contents(BlockState, const Blob&) const override { unused(); }
        Blob save(BlockState, const BlockEntity&) const override { return saved; }
        std::optional<Entity> actor(DimensionId, const ed::Template::Actor&, const TemplatePose&, Tick) const override { unused(); }
    };
    for (const auto id : versions) {
        Room room(**BundleRegistry::select_for_replay(id, portal_rules));
        const auto full = editor_cell::collect(room, {}, {1, 1, 1}, true);
        require(full && full->actors.size() == ed::Template::max_actors, "an unsupported entity takes no space");
        ++room.count;
        require(!editor_cell::collect(room, {}, {1, 1, 1}, true), "the whole save fails");

        room.saved = Blob(std::vector<std::byte>(ed::Template::max_bytes / 32));
        room.count = 24;
        require(!editor_cell::collect(room, {}, {16, 1, 1}, true) && room.item.id.value < room.count,
                "blocks and entities share one budget and collection stops when it runs out");
        room.item.id = {};
        require(!editor_cell::collect(room, {}, {34, 1, 1}, true) && !room.item.id.value,
                "no entity is saved when the blocks alone are too large");
    }
}

CIRCUIT_TEST("a saved structure is loaded in two steps, turned and mirrored") {
    for (const auto id : versions) {
        Bench b(id);
        b.step({b.cell(desk, "structure_block"), place({5, 5, 4}, blocks::stone()), place({6, 5, 4}, blocks::redstone_block()),
                b.cell({5, 5, 5}, "jigsaw{name:\"t:me\",pool:\"t:next\",target:\"t:in\"}")});
        ed::Structure s;
        s.name = "t:one"; s.offset = {1, 1, 0}; s.size = {2, 1, 2}; s.mode = ed::Mode::save;
        require(b.press(ed::Action::save, s) == ed::Answer::save_success, "saved");
        b.save();
        const auto kept = b.strict->structure_templates().find("t:one");
        require(kept && kept->size == BlockPos{2, 1, 2} && kept->cells.size() == 4, "air belongs to it");
        s.mode = ed::Mode::corner;
        require(b.press(ed::Action::save, s) == ed::Answer::save_failure, "only the save mode saves");
        s.mode = ed::Mode::load; s.offset = {4, 0, 4}; s.size = {}; s.rotation = ed::Rotation::clockwise_90;
        require(b.press(ed::Action::load, s) == ed::Answer::load_prepare && b.structure().size == BlockPos{2, 1, 2} &&
                b.at({8, 4, 8}).is_air(), "the first press takes the size");
        s.size = {2, 1, 2};
        require(b.press(ed::Action::load, s) == ed::Answer::load_success, "the second press places it");
        require(b.at({8, 4, 8}) == blocks::stone() && b.at({8, 4, 9}) == blocks::redstone_block() && same(b.at({7, 4, 8}), "jigsaw") &&
                b.jigsaw({7, 4, 8}).pool == "t:next", "turned about its lowest corner with its contents");
        s.name = "t:nope";
        require(b.press(ed::Action::load, s) == ed::Answer::load_missing, "unknown");
        b.save();
    }
}

CIRCUIT_TEST("a rising edge saves and loads without a word") {
    for (const auto id : versions) {
        Bench b(id);
        constexpr BlockPos other{10, 4, 4};
        b.step({place({4, 5, 4}, blocks::stone()), b.cell(desk, "structure_block{mode:\"SAVE\",name:\"t:red\",posY:1,sizeX:1,sizeY:1,sizeZ:1}"),
                b.cell(other, "structure_block{mode:\"LOAD\",name:\"t:red\",posY:1}")});
        const auto quiet = [&] {
            for (const auto& e : b.strict->events()) require(e.kind != TraceKind::editor_answer, "no answer to anybody");
        };
        b.step({place({3, 4, 4}, blocks::redstone_block())});
        quiet();
        require(b.structure().powered && b.strict->structure_templates().find("t:red"), "saved in memory");
        b.save();
        b.step({place({9, 4, 4}, blocks::redstone_block())});
        quiet();
        require(b.at({10, 5, 4}) == blocks::stone() && b.structure(other).size == BlockPos{}, "placed at once, whatever size the block shows");
        b.step({place({10, 5, 4}, blocks::air())});
        b.step({place({11, 4, 4}, blocks::redstone_block())});
        require(b.at({10, 5, 4}).is_air(), "held power is no new edge");
    }
}

CIRCUIT_TEST("corner blocks of the same name give the size between them") {
    for (const auto id : versions) {
        Bench b(id);
        ed::Structure s;
        s.name = "t:sc"; s.mode = ed::Mode::save;
        b.step({b.cell(desk, "structure_block"), b.cell({9, 9, 9}, "structure_block{mode:\"CORNER\",name:\"t:other\"}")});
        require(b.press(ed::Action::scan, s) == ed::Answer::scan_failure, "no corner of this name");
        b.step({b.cell({8, 7, 9}, "structure_block{mode:\"CORNER\",name:\"t:sc\"}")});
        require(b.press(ed::Action::scan, s) == ed::Answer::scan_success, "one corner: the block itself is the other");
        require(b.structure().offset == BlockPos{1, 1, 1} && b.structure().size == BlockPos{3, 2, 4}, "the inside alone");
        b.step({b.cell({2, 10, 2}, "structure_block{mode:\"CORNER\",name:\"t:sc\"}")});
        require(b.press(ed::Action::scan, s) == ed::Answer::scan_success && b.structure().offset == BlockPos{-1, 4, -1} &&
                b.structure().size == BlockPos{5, 2, 6}, "two corners");
        s.mode = ed::Mode::load;
        require(b.press(ed::Action::scan, s) == ed::Answer::scan_failure, "only the save mode");
    }
}

CIRCUIT_TEST("a partial integrity keeps the recorded blocks") {
    struct Sample { float integrity; std::int64_t seed; std::string_view kept; }; // a byte per column of z, x before y
    constexpr std::array samples{
        Sample{.5f, 5, "ab1b1a399241b1fe99c05f0a82b80eef71e4bd5e129f30930f3063099637ecbc5b2ba132baf107539bd30eb16c05a278fbdc1b0613d5ce39e8d4456ed2b59829"},
        Sample{.9f, 12345, "f9ffffdff7febff9ebbdefebfffffbeef6fd9ffffffeffbf7ffefffffff7d7f7fbffbbfdbffffb67bdffff7fdffdffefffffffff7bdfdfffffffdfffdffbffff"},
        Sample{.5f, -1, "6322eab3e5fb1ae03d66057d5fefd5fa50d60105ef0ee46d9fec14d043bc3c03d3aa614f98832f34b3f711167903e844dde9da079dd699969b895181b0d2c6e7"}};
    ed::Template cube;
    cube.size = {8, 8, 8};
    cube.palettes = {{blocks::stone().raw()}};
    for (std::uint16_t y = 0; y < 8; ++y) for (std::uint16_t x = 0; x < 8; ++x) for (std::uint16_t z = 0; z < 8; ++z) cube.cells.push_back({x, y, z});
    const auto handle = std::make_shared<const ed::Template>(cube);
    for (const auto id : versions)
        for (const auto& sample : samples) {
            Bench b(id);
            b.step({b.cell(desk, "structure_block")});
            ed::Structure s;
            s.name = "t:cube"; s.size = {8, 8, 8}; s.offset = {2, 2, 2}; s.integrity = sample.integrity; s.seed = sample.seed;
            require(b.press(ed::Action::load, s, {}, handle) == ed::Answer::load_success, "from a file of the world");
            for (int x = 0; x < 8; ++x) for (int y = 0; y < 8; ++y) {
                const auto row = std::stoi(std::string(sample.kept.substr(static_cast<std::size_t>((x * 8 + y) * 2), 2)), nullptr, 16);
                for (int z = 0; z < 8; ++z)
                    require(b.at({6 + x, 6 + y, 6 + z}).is_air() == !(row >> z & 1), "the recorded blocks");
            }
        }
}

CIRCUIT_TEST("a jigsaw block asks for a structure in front of it") {
    for (const auto id : versions) {
        Bench b(id);
        b.step({b.cell(desk, "jigsaw[orientation=east_up]{name:\"t:me\",pool:\"t:next\",target:\"t:in\",joint:\"rollable\",final_state:\"minecraft:glass\"}")});
        auto fields = b.jigsaw();
        require(fields.pool == "t:next" && fields.target == "t:in" && fields.rollable && fields.final_state == "minecraft:glass", "fields of a command");
        b.save();
        fields.final_state = "nope"; fields.selection = -7; fields.rollable = false;
        b.step({EditEditor{.player = alice, .pos = desk, .cell = ed::Record(fields)}});
        require(b.jigsaw() == fields, "a final state is kept as it is given");
        const auto generate = [&](int levels) {
            b.pieces->asked.clear();
            b.step({EditEditor{.player = alice, .pos = desk, .action = ed::Action::generate, .levels = levels, .keep_jigsaws = true}});
        };
        generate(0);
        require(b.pieces->asked.empty(), "no level, no structure");
        generate(7);
        require(b.pieces->asked.size() == 2, "each engine asks once");
        for (const auto& r : b.pieces->asked)
            require(r.pool == "t:next" && r.target == "t:in" && r.depth == 7 && r.pos == BlockPos{5, 4, 4} && r.keep_jigsaws, "the request");
        require(b.at({5, 4, 4}) == blocks::stone(), "placed");
        fields.pool = "t:nope";
        b.step({EditEditor{.player = alice, .pos = desk, .cell = ed::Record(fields)}});
        b.step({place({5, 4, 4}, blocks::air())});
        generate(1);
        require(b.at({5, 4, 4}).is_air(), "a missing pool changes nothing");
    }
}

CIRCUIT_TEST("fields given by a command follow the version") {
    for (const auto id : versions) {
        Bench b(id);
        const bool modern = b.bundle.protocol == 772;
        b.step({b.cell(desk, "structure_block{mode:\"bogus\",integrity:2f,posX:100,sizeX:77}")});
        const auto s = b.structure();
        require(s.mode == ed::Mode::data && s.integrity == 2 && s.offset.x == 48 && s.size.x == 48, "limits and an unknown mode");
        require(s.offset.y == (modern ? 1 : 0) && s.ignore_entities == modern && s.show_box == modern, "missing fields");
        const auto words = host::command_words("setblock 4 4 4 jigsaw{name:\"Bad Name\"}");
        CommandQueue queue;
        require(bool(host::enqueue_placement(words, {}, b.bundle, queue)) == modern, std::format("1.21.4 refuses a bad name, {}", id));
    }
}

CIRCUIT_TEST("structure and jigsaw commands keep only text that fits a saved NBT string") {
    using circuit::protocol::nbt::Tag;
    std::string limit;
    for (int i = 0; i < 21'845; ++i) limit += "\u754c";
    for (const auto id : versions) {
        const auto protocol = (*BundleRegistry::select_for_replay(id, portal_rules))->protocol;
        for (const auto* field : {"author", "metadata", "final_state"}) {
            const auto state = std::string_view(field) == "final_state" ? registry_block("jigsaw") : editor_cell::with_mode(ed::Mode::load);
            auto tag = host::editor_data(editor_cell::initial(state), protocol);
            tag.set(field, Tag::string(limit));
            const auto read = host::read_editor_data(tag, state, protocol);
            require(read && host::editor_data(*read, protocol).find(field)->text() == limit, "65,535 bytes fit");
            tag.set(field, Tag::string(limit + "x"));
            require(!host::read_editor_data(tag, state, protocol), "one more byte cannot be saved");
        }
    }
}

CIRCUIT_TEST("a player in creative mode places both blocks") {
    for (const auto id : versions) {
        Bench b(id);
        const auto give = [&](std::string_view name) {
            const auto item = items::by_name(std::format("minecraft:{}", name));
            require(bool(item), "the item exists");
            return SetPlayerSlot{alice, 36, {*item, 1}};
        };
        b.step({place(desk, blocks::stone()), give("structure_block")});
        PlayerUse use{alice, 36, desk, Direction::up, Direction::south, Direction::south, false, true, 3, 3};
        b.step({use});
        require(b.at({4, 5, 4}).is_air(), "not in survival");
        use.survival = false;
        use.barred = true;
        for (const bool cooling : {false, true}) for (const bool spared : {false, true}) {
            use.cooling = cooling;
            use.spared = spared;
            b.step({use});
            require(b.at({4, 5, 4}).is_air(), "not without the rights");
        }
        use.spared = false;
        use.wear_stream = 0;
        b.step({use});
        require(b.at({4, 5, 4}).is_air(), "with every form of the command");
        use.wear_stream.reset();
        use.barred = use.cooling = false;
        b.step({use});
        const auto s = b.structure({4, 5, 4});
        require(s.mode == ed::Mode::load && s.author == "alice", "placed to load, with its author: " + s.author);
        b.step({PlayerBreak{alice, {4, 5, 4}, true}});
        require(same(b.at({4, 5, 4}), "structure_block"), "survival does not break it");
        b.step({PlayerBreak{alice, {4, 5, 4}}, give("jigsaw")});
        for (const auto& [face, facing, pose] : std::array{std::tuple{Direction::up, Direction::south, "up_north"}, std::tuple{Direction::up, Direction::west, "up_east"},
                                                           std::tuple{Direction::down, Direction::south, "down_north"}, std::tuple{Direction::east, Direction::south, "east_up"}}) {
            use.face = face; use.horizontal = facing;
            const auto pos = desk.relative(face);
            b.step({use});
            const auto raw = physics::registry_state_of(b.at(pos));
            require(raw && registry::properties(*raw) == std::vector<registry::Property>{{"orientation", pose}}, "orientation");
            b.step({PlayerBreak{alice, pos}});
        }
    }
}

CIRCUIT_TEST("a structure block keeps its author with command blocks off and no data packs") {
    for (const auto id : versions) {
        avatar::Host h(id, portal_rules, nullptr, 1, true, {}, false, 2, false, rt::server_engine_factory(),
                       std::numeric_limits<std::size_t>::max(), circuit::view::ChunkProjection::current, {}, {}, {}, {},
                       [](circuit::view::Sessions::Config& c) {
                           c.template_file = [](std::string_view) { return ed::TemplateHandle{}; };
                       });
        h.join();
        h.tick();
        const auto item = items::by_name("minecraft:structure_block").value();
        h.tick({place({0, 0, 1}, blocks::stone()), SetPlayerSlot{avatar::player, hotbar_first, {item, 1}}});
        h.tick();
        h.input(h.play("use_item_on").varint(0).position({0, 0, 1}).varint(1)
            .f32(.5f).f32(1.f).f32(.5f).boolean(false).boolean(false).varint(1).take());
        h.tick();
        const auto cell = h.engine->block_entity(DimensionId::overworld, {0, 1, 1});
        require(cell && *cell && (**cell).editor.structure() && (**cell).editor.structure()->author == "Alice",
                "the placed block names the operator");
    }
}

CIRCUIT_TEST("structure files keep a structure and stay below the world") {
    namespace fs = std::filesystem;
    const live::Directory dir;
    const auto& root = dir.path;
    for (const auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        ed::Template t;
        t.size = {2, 1, 1};
        t.palettes = {{blocks::stone().raw(), blocks::air().raw()}};
        t.cells = {{0, 0, 0, 0}, {1, 0, 0, 1}};
        require(host::store_template_file(bundle, root, "t:a/b", t).has_value(), "written");
        const auto back = host::find_template_file(bundle, root, "t:a/b");
        require(back && *back && (**back).size == t.size && (**back).palettes == t.palettes && (**back).cells == t.cells, "read again");
        ed::TemplateLibrary library;
        std::vector<std::string> notes;
        host::read_template_files(bundle, root, library, notes);
        require(library.find("t:a/b") && notes.empty(), "found in the world");
        for (const auto bad : {"t:../x", "t:a/../../x", "../t:x", "..:x", "t:/x", "t:a//b", "t:"})
            require(!host::template_path(root, bad), "no way out of the directory");
        fs::remove_all(root / "generated");
    }
}

// The names and bodies of the packets of an edit that a client received.
struct Heard { std::string names, bytes; };
Heard heard(live::Live& s, std::size_t& from) {
    Heard out;
    const auto& frames = s.network->delivered(s.id).frames;
    for (; from < frames.size(); ++from) {
        circuit::protocol::FrameDecoder decoder;
        decoder.set_compression(s.network->threshold());
        decoder.feed(frames.at(from)).value();
        const auto body = decoder.next().value().value();
        const auto id = circuit::protocol::open_packet(body)->id;
        for (const auto* name : {"system_chat", "block_update", "block_entity_data"}) {
            if (id != s.packets.packet(name)) continue;
            out.names += std::string(name) + ' ';
            for (const auto b : body) out.bytes += static_cast<char>(b);
        }
    }
    return out;
}

CIRCUIT_TEST("a repeater loading new jigsaw fields into the same block updates both viewers") {
    constexpr BlockPos target{10, 5, 4};
    for (const auto* version : live::releases) {
        live::Live s(version, nullptr);
        const auto bob = s.join({2, 6}, "Bob");
        s.command(R"(setblock 4 5 4 jigsaw{name:"t:me",target:"t:in",pool:"t:new"})");
        s.command(R"(setblock 10 5 4 jigsaw{name:"t:me",target:"t:in",pool:"t:old"})");
        s.command(R"(setblock 4 4 4 structure_block{mode:"SAVE",name:"t:red",posY:1,sizeX:1,sizeY:1,sizeZ:1})");
        s.command(R"(setblock 10 4 4 structure_block{mode:"LOAD",name:"t:red",posY:1})");
        s.turn();
        s.turn({place({3, 4, 4}, blocks::redstone_block()), place({9, 3, 4}, blocks::stone()),
                place({9, 4, 4}, blocks::repeater(Direction::east))});
        const auto& engine = s.world->read_engine();
        const auto fields = [&] { return engine.block_entity(DimensionId::overworld, target).value().value().editor; };
        const auto before = fields();
        require(before.jigsaw() && before.jigsaw()->pool == "t:old", "old pool before the pulse");
        auto alice_read = s.network->delivered(s.id).frames.size();
        auto bob_read = s.network->delivered(bob).frames.size();
        s.turn({place({8, 4, 4}, blocks::redstone_block())});
        bool scheduled{};
        for (int i = 0; i < 4; ++i) {
            s.turn();
            for (const auto& e : engine.events())
                if (e.key.phase == Phase::block_ticks && e.kind == TraceKind::editor_update && e.pos == target)
                    scheduled = true;
        }
        const auto after = fields();
        require(scheduled && after.jigsaw() && after.jigsaw()->pool == "t:new", "the repeater loaded the saved pool");
        const auto packet = s.packets.wire.block_entity_data({target.x, target.y, target.z}, 32,
            host::editor_data(after, s.config.bundle().protocol));
        for (const auto peer : {s.id, bob}) {
            const auto updates = s.selected(peer, peer == s.id ? alice_read : bob_read, "block_entity_data");
            require(std::ranges::count(updates, packet) == 1, "each watcher learns the new pool once");
        }
    }
}

CIRCUIT_TEST("an operator edits, saves and loads through the window of a structure block") {
    namespace fs = std::filesystem;
    constexpr BlockPos box{9, 0, 8};
    for (const auto* version : live::releases) {
        live::Live s(version, nullptr);
        s.command("gamemode creative");
        s.turn();
        s.command("setblock 9 0 8 structure_block");
        s.command("setblock 9 1 8 stone");
        s.turn();
        s.turn();
        std::size_t from = s.network->delivered(s.id).frames.size();
        const auto press = [&](BlockPos at, int action, int mode, std::string_view name, int side) {
            auto w = s.packets.play("set_structure_block");
            w.position({at.x, at.y, at.z}).varint(action).varint(mode).string(name, 32767);
            for (const int v : {0, 1, 0, side, side, side}) w.i8(static_cast<std::int8_t>(v));
            s.input(w.varint(0).varint(0).string("", 128).f32(1).varlong(0).u8(1).take());
            s.turn();
            s.turn();
            require(s.here(), "still connected");
            return heard(s, from);
        };
        auto answer = press(box, 1, 0, "t:a/one", 1);
        require(answer.names == "system_chat block_update block_entity_data " && answer.bytes.contains("structure_block.save_success") &&
                answer.bytes.contains("t:a/one"), "the answer, the block and its fields: " + answer.names);
        const auto file = s.dir.path / "generated/t/structures/a/one.nbt";
        require(fs::exists(file), "the button writes a file");
        fs::copy_file(file, s.dir.path / "generated/t/structures/two.nbt");
        for (const auto* bad : {"../../../x", "t:../../../x", "/etc/x", "t:a/../../x"}) {
            answer = press(box, 1, 0, bad, 1);
            require(answer.names.starts_with("system_chat") && !answer.bytes.contains("save_success"), "no file outside the directory");
        }
        s.command("setblock 9 1 8 air");
        s.turn();
        (void)heard(s, from);
        answer = press(box, 2, 1, "t:two", 0);
        require(answer.bytes.contains("structure_block.load_prepare"), "a file put there while the server runs");
        answer = press(box, 2, 1, "t:two", 1);
        require(answer.names.starts_with("system_chat block_update") && answer.bytes.contains("structure_block.load_success") &&
                s.world->read_engine().block(DimensionId::overworld, {9, 1, 8}) == blocks::stone(), "placed");
        s.restart(false);
        s.restart(true);
        from = s.network->delivered(s.id).frames.size();
        // Opening the window: only the fields and the state of the block.
        s.use(box);
        s.turn();
        answer = heard(s, from);
        require(answer.names.starts_with("block_entity_data") && !answer.names.contains("chat"), "the window opens in the client: " + answer.names);
        s.command("gamemode survival");
        s.turn();
        s.turn();
        (void)heard(s, from);
        answer = press(box, 0, 2, "t:q", 0);
        require(answer.names.empty(), "survival gets no answer");
        s.command("data get block 9 0 8 name");
        s.turn();
        require(heard(s, from).bytes.contains("t:two"), "and changes nothing");
        auto w = s.packets.play("set_structure_block");
        w.position({box.x, box.y, box.z}).varint(9).varint(0).string("", 32767);
        for (int n = 0; n < 6; ++n) w.i8(0);
        s.input(w.varint(0).varint(0).string("", 128).f32(1).varlong(0).u8(1).take());
        s.turn();
        require(!s.here(), "an unknown button ends the connection");
    }
}

// Pieces of three blocks to a side in a line, as in the recording, in a world
// of the same seed.
CIRCUIT_TEST("the button of a jigsaw block builds the recorded pieces") {
    for (const auto* version : live::releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto cube = [&](std::string_view name, std::initializer_list<std::tuple<BlockPos, std::string_view, ed::Jigsaw>> joints) {
            ed::Template t;
            t.size = {3, 3, 3};
            t.palettes = {{registry_block("dirt").raw()}};
            for (std::uint16_t y = 0; y < 3; ++y) for (std::uint16_t x = 0; x < 3; ++x) for (std::uint16_t z = 0; z < 3; ++z) {
                ed::Template::Cell c{x, y, z, 0, 0};
                for (const auto& [at, pose, fields] : joints)
                    if (at == BlockPos{x, y, z}) {
                        const std::vector<registry::Property> facing{{"orientation", std::string(pose)}};
                        const auto raw = registry::state_of(*registry::find_block("1.21.8", "jigsaw"), facing);
                        c.state = static_cast<std::uint16_t>(t.palettes[0].size());
                        t.palettes[0].push_back(BlockState::registered(*raw).raw());
                        auto tag = host::editor_data(ed::Record(fields), bundle.protocol);
                        tag.set("id", circuit::protocol::nbt::Tag::string("minecraft:jigsaw"));
                        circuit::protocol::Writer w;
                        circuit::protocol::nbt::write_network(w, tag);
                        t.data.emplace_back(w.take());
                        c.data = static_cast<std::uint32_t>(t.data.size());
                    }
                t.cells.push_back(c);
            }
            return std::pair{std::format("data/t/structure/{}.nbt", name), host::write_template_file(bundle, t).value()};
        };
        const auto joint = [](std::string name, std::string target, std::string pool, std::string left) {
            ed::Jigsaw j;
            j.name = std::move(name); j.target = std::move(target); j.pool = std::move(pool); j.final_state = std::move(left);
            j.rollable = false;
            return j;
        };
        DensityPack pack;
        circuit::test::jigsaw::spatial(pack, bundle);
        // The service needs a level whose structures are stages of the terrain.
        for (const auto* biome : {"data/minecraft/worldgen/biome/plains.json", "data/minecraft/worldgen/biome/desert.json"})
            pack.replace(biome, "[[],[],[],[],[],[],[],[],[],[],[]]", R"([[],[],[],[],[],[],[],[],[],["t:far"],[]])");
        pack.files["data/t/worldgen/placed_feature/far.json"] =
            R"({"feature":"t:block","placement":[{"type":"minecraft:fixed_placement","positions":[[4000,200,4000]]}]})";
        pack.files["data/t/worldgen/configured_feature/block.json"] = R"({"type":"minecraft:simple_block","config":{
            "to_place":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:gold_block"}}}})";
        pack.files.insert(cube("next", {{{0, 0, 1}, "west_up", joint("t:in", "minecraft:empty", "minecraft:empty", "minecraft:lapis_block")},
                                        {{2, 0, 1}, "east_up", joint("t:out", "t:in", "t:next", "minecraft:oak_planks")}}));
        {
            const std::string name = "next";
            // The service knows the pools that a structure of the level draws from.
            auto structure = pack.files.at("data/lab/worldgen/structure/beam.json");
            structure.replace(structure.find("lab:frame"), 9, "t:" + name);
            pack.files["data/t/worldgen/structure/" + name + ".json"] = std::move(structure);
            auto set = pack.files.at("data/lab/worldgen/structure_set/beam.json");
            set.replace(set.find("lab:beam"), 8, "t:" + name);
            pack.files["data/t/worldgen/structure_set/" + name + ".json"] = std::move(set);
            pack.files[std::format("data/t/worldgen/template_pool/{}.json", name)] = std::format(
                R"({{"fallback":"minecraft:empty","elements":[{{"weight":1,"element":{{"element_type":"minecraft:single_pool_element","location":"t:{}","projection":"rigid","processors":{{"processors":[]}}}}}}]}})", name);
        }
        pack.save();
        const auto packs = circuit::data::DataPacks::load(bundle, {{}, {pack.root}}, [&](std::string_view registry, std::string_view key)
                -> std::optional<bool> {
            if (registry != "block") return {};
            return key.empty() || registry::find_block(bundle.schema.content_release, key).has_value();
        }).value();
        constexpr std::uint64_t seed = 0;
        Bench b(version, host::world_generator(bundle, packs,
            host::read_spatial_preset(bundle, packs, "lab:hollow", seed, true, ClimateTies::column, true).value(), seed));
        constexpr BlockPos root{20, 5, 20};
        // Presses the button and lists what is not dirt or air in the box.
        const auto build = [&](std::string_view pose, std::string_view target, std::string_view pool, int levels, bool keep) {
            std::vector<CommandBody> clear;
            for (int x = 17; x < 24; ++x) for (int y = 3; y < 10; ++y) for (int z = 0; z < 24; ++z)
                if (!b.at({x, y, z}).is_air()) clear.push_back(place({x, y, z}, blocks::air()));
            b.step(std::move(clear));
            b.step({b.cell(root, std::format("jigsaw[orientation={}]", pose))});
            b.step({EditEditor{.player = alice, .pos = root, .cell = ed::Record(joint("t:me", std::string(target), std::string(pool), "minecraft:glass"))},
                    EditEditor{.player = alice, .pos = root, .action = ed::Action::generate, .levels = levels, .keep_jigsaws = keep}});
            std::string marks;
            int dirt{};
            for (int z = 0; z < 24; ++z) for (int y = 3; y < 10; ++y) for (int x = 17; x < 24; ++x) {
                const auto state = b.at({x, y, z});
                if (state.is_air()) continue;
                const auto raw = physics::registry_state_of(state).value();
                const auto name = registry::game_name(registry::block_of(raw).value());
                if (name == "dirt") ++dirt;
                else marks += std::format("{},{},{} {} ", x, y, z, name);
            }
            return std::format("{} {}", dirt, marks);
        };
        const auto expect = [&](const std::string& got, std::string_view wanted) { require(got == wanted, std::format("{}: {}", version, got)); };
        expect(build("east_up", "t:in", "t:next", 1, false), "50 21,4,15 oak_planks 21,4,17 lapis_block 21,4,18 oak_planks 21,4,20 lapis_block ");
        expect(build("east_up", "t:in", "t:next", 2, false),
               "75 21,4,12 oak_planks 21,4,14 lapis_block 21,4,15 oak_planks 21,4,17 lapis_block 21,4,18 oak_planks 21,4,20 lapis_block ");
        expect(build("south_up", "t:in", "t:next", 2, false),
               "75 20,4,13 oak_planks 20,4,15 lapis_block 20,4,16 oak_planks 20,4,18 lapis_block 20,4,19 oak_planks 20,4,21 lapis_block ");
        for (const auto& [target, pool, levels] : std::array{std::tuple{"t:nope", "t:next", 2}, std::tuple{"t:in", "t:nope", 2},
                                                            std::tuple{"t:in", "minecraft:empty", 2}, std::tuple{"t:in", "t:next", 0}})
            expect(build("east_up", target, pool, levels, false), "0 20,5,20 jigsaw ");
    }
}

circuit::net::Bytes window_edit(live::Live& s, BlockPos at, int action, int mode, std::string_view name, int side) {
    auto w = s.packets.play("set_structure_block");
    w.position({at.x, at.y, at.z}).varint(action).varint(mode).string(name, 32767);
    for (const int v : {0, 1, 0, side, side, side}) w.i8(static_cast<std::int8_t>(v));
    return w.varint(0).varint(0).string("", 128).f32(1).varlong(0).u8(1).take();
}

// The contents of a block as a template holds them.
Blob saved_contents(const circuit::protocol::nbt::Tag& tag) {
    circuit::protocol::Writer w;
    circuit::protocol::nbt::write_network(w, circuit::protocol::nbt::canonical(tag));
    return Blob(w.take());
}

CIRCUIT_TEST("a structure without a block palette still checks every entity before saving") {
    ed::Template t;
    t.size = {1, 1, 1};
    t.actors.push_back({{.5, 0., .5}, {}, saved_contents(circuit::protocol::nbt::Tag::compound())});
    ed::TemplateLibrary library;
    const auto saved = std::make_shared<const ed::Template>(t);
    require(library.store("t:room", saved) && ed::decode_template(ed::encode(t)) == t, "an entity alone survives");
    const auto refused = [&] {
        return !ed::decode_template(ed::encode(t)) && !library.store("t:room", std::make_shared<const ed::Template>(t)) &&
               library.find("t:room") == saved;
    };
    t.actors[0].at.x = std::numeric_limits<double>::infinity();
    require(refused(), "an invalid position leaves the saved structure intact");
    t.actors[0].at.x = .5;
    t.actors[0].data = {};
    require(refused(), "an empty record leaves the saved structure intact");
}

// 48 blocks to a side, each a sign with two full texts.
ed::Template signs() {
    using circuit::protocol::nbt::Tag;
    const auto text = [] {
        auto side = Tag::compound(), lines = Tag::list(circuit::protocol::nbt::TagType::string);
        for (int n = 0; n < 4; ++n) lines.push(Tag::string("\"\""));
        side.set("messages", std::move(lines));
        side.set("color", Tag::string("black"));
        side.set("has_glowing_text", Tag::boolean(false));
        return side;
    };
    auto sign = Tag::compound();
    sign.set("id", Tag::string("minecraft:sign"));
    sign.set("is_waxed", Tag::boolean(false));
    sign.set("front_text", text());
    sign.set("back_text", text());
    const auto contents = saved_contents(sign);
    ed::Template t;
    t.size = {48, 48, 48};
    t.palettes = {{registry_block("oak_sign").raw()}};
    for (std::uint16_t y = 0; y < 48; ++y) for (std::uint16_t x = 0; x < 48; ++x) for (std::uint16_t z = 0; z < 48; ++z) {
        t.data.push_back(contents);
        t.cells.push_back({x, y, z, 0, static_cast<std::uint32_t>(t.data.size())});
    }
    return t;
}

CIRCUIT_TEST("the largest structure of a button is read back with the contents of every block") {
    const live::Directory dir;
    for (const auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        auto t = signs();
        require(t.valid(), "within the limits");
        // Items in items in items: deeper than any structure of the game.
        auto deep = circuit::protocol::nbt::Tag::compound();
        for (int n = 0; n < 40; ++n) {
            auto outer = circuit::protocol::nbt::Tag::compound();
            outer.set("item", std::move(deep));
            deep = std::move(outer);
        }
        t.data.front() = saved_contents(deep);
        require(host::store_template_file(bundle, dir.path, "t:full", t).has_value(), "written");
        const auto back = host::find_template_file(bundle, dir.path, "t:full");
        require(back.has_value(), back ? "" : back.error());
        require(*back && (**back).size == t.size && (**back).cells.size() == t.cells.size() && (**back).data == t.data, "all of it");
        ed::TemplateLibrary library;
        require(library.store("t:full", *back), "the world keeps it");
    }
}

CIRCUIT_TEST("many presses of the load button fit into one record of the log") {
    for (const auto* version : live::releases) {
        live::Live s(version, nullptr);
        s.command("gamemode creative");
        s.turn();
        s.command("setblock 9 0 8 structure_block[mode=load]");
        s.turn();
        auto t = signs();
        t.data.clear();
        for (auto& c : t.cells) c.data = 0;
        require(host::store_template_file(s.config.bundle(), s.dir.path, "t:big", t).has_value(), "a file");
        for (int round = 0; round < 2; ++round) {
            for (int n = 0; n < 60; ++n) s.input(window_edit(s, {9, 0, 8}, 2, 1, "t:big", 0));
            s.turn();
            require(s.here(), "the server goes on");
        }
        require(s.world->read_engine().structure_templates().find("t:big") != nullptr, "loaded");
    }
}

CIRCUIT_TEST("a frozen clock does not hold up the edits of a structure block") {
    constexpr BlockPos box{9, 0, 8};
    for (const auto* version : live::releases) {
        live::Live s(version, nullptr);
        s.command("gamemode creative");
        s.turn();
        s.command("setblock 9 0 8 structure_block");
        s.command("setblock 9 1 8 stone");
        s.turn();
        s.turn();
        s.freeze();
        s.frozen_turn();
        std::size_t from = s.network->delivered(s.id).frames.size();
        const auto press = [&](int action, int mode, std::string_view name, int side) {
            s.input(window_edit(s, box, action, mode, name, side));
            require(s.frozen_turn() && s.here(), "nothing waits for the next tick");
            return heard(s, from);
        };
        auto answer = press(0, 2, "t:q", 0);
        require(answer.names == "block_update block_entity_data " && answer.bytes.contains("t:q"), "Done: " + answer.names);
        s.use(box);
        s.frozen_turn();
        answer = heard(s, from);
        require(answer.names.starts_with("block_entity_data") && answer.bytes.contains("t:q"), "the window shows the edit: " + answer.names);
        answer = press(1, 0, "t:a/one", 1);
        require(answer.names.contains("system_chat") && answer.names.contains("block_update block_entity_data") &&
                answer.bytes.contains("structure_block.save_success"), "Save: " + answer.names);
        answer = press(1, 0, "", 1);
        require(answer.bytes.contains("invalid_structure_name"), "a refused edit");
        s.freeze(false);
        s.turn();
        answer = heard(s, from);
        require(!answer.names.contains("system_chat"), "the tick does not answer again: " + answer.names);
        require(std::filesystem::exists(s.dir.path / "generated/t/structures/a/one.nbt"), "the file follows with the tick");
        s.restart(false);
    }
}

// The answer is out before the tick is, and a server that ends in between
// has only the log.
CIRCUIT_TEST("a structure that a frozen clock saved gets its file from the log") {
    constexpr BlockPos box{9, 0, 8};
    for (const auto* version : live::releases) for (const bool redstone : {false, true}) {
        live::Live s(version, nullptr);
        s.command("gamemode creative");
        s.turn();
        s.command("setblock 9 0 8 structure_block");
        s.command("setblock 9 1 8 stone");
        s.turn();
        s.turn();
        s.freeze();
        s.frozen_turn();
        std::size_t from = s.network->delivered(s.id).frames.size();
        s.input(window_edit(s, box, 1, 0, "t:a/one", 1));
        require(s.frozen_turn() && heard(s, from).bytes.contains("structure_block.save_success"), "saved");
        const auto file = s.dir.path / "generated/t/structures/a/one.nbt";
        const auto stone = [&] {
            const auto kept = s.world->template_file("t:a/one");
            return kept && kept->cells.size() == 1 && kept->palettes.at(0).at(kept->cells[0].state) == blocks::stone().raw();
        };
        if (redstone) {
            // The same tick saves another block under the same name.
            s.freeze(false);
            s.turn({place({9, 1, 8}, blocks::glass()), place({9, 0, 9}, blocks::redstone_block())});
            s.turn();
            const auto inside = s.world->read_engine().structure_templates().find("t:a/one");
            require(inside && inside->palettes.at(0).at(inside->cells.at(0).state) == blocks::glass().raw(), "redstone saved glass in the world");
            require(stone(), "the file has what the player saved");
            continue;
        }
        require(!std::filesystem::exists(file), "no file before the tick");
        s.sessions.reset();
        s.world.reset();
        s.world = std::make_unique<circuit::app::World>(s.config, *s.data, circuit::app::World::Open::existing);
        require(!std::filesystem::exists(file), "a world that is only read writes nothing");
        s.world.reset();
        s.open(circuit::app::World::Open::play);
        require(stone(), "the log still has the save");
    }
}

CIRCUIT_TEST("a creative player without rights neither places nor breaks the blocks of operators") {
    constexpr BlockPos box{9, 0, 8};
    for (const auto* version : live::releases) {
        live::Live s(version, nullptr);
        s.command("gamemode creative");
        s.turn();
        s.command("setblock 9 0 8 stone");
        s.command("setblock 7 0 8 chest");
        s.turn();
        s.turn();
        s.operators = false;
        s.restart(true);
        const auto at = [&](BlockPos p) { return s.world->read_engine().block(DimensionId::overworld, p).value_or(blocks::air()); };
        const auto hold = [&](std::string_view name) {
            const auto item = items::by_name(std::format("minecraft:{}", name));
            require(item.has_value(), "the item exists");
            s.turn({SetPlayerSlot{live::player, 36, {*item, 1}}});
            s.turn();
        };
        constexpr BlockPos chest{7, 0, 8};
        // The block comes from a chest into the hand and is used before the
        // click has run, so the session does not know the stack yet.
        std::size_t opened = s.network->delivered(s.id).frames.size();
        const auto take_and_place = [&](std::string_view name) {
            s.turn({SetPlayerSlot{live::player, 36, {}}, SetPlayerSlot{live::player, 9, {*items::by_name(std::format("minecraft:{}", name)), 1}}});
            s.turn();
            s.use(chest);
            s.turn();
            s.turn();
            const auto screens = s.selected(s.id, opened, "open_screen");
            require(screens.size() == 1, "the chest opens");
            const auto window = std::to_integer<int>(screens[0].at(1));
            s.input(s.packets.play("container_click").varint(window).varint(0).i16(27).i8(0).varint(2).varint(0).u8(0).take());
            s.use(box);
            s.turn();
            require(!s.slot(36).empty(), "the stack is in the hand");
            s.input(s.packets.play("container_close").varint(window).take());
            s.turn();
        };
        for (const auto* name : {"structure_block", "jigsaw", "command_block", "repeating_command_block", "chain_command_block"}) {
            hold(name);
            s.use(box);
            s.turn();
            require(at({9, 1, 8}).is_air(), std::format("{} is not placed", name));
            take_and_place(name);
            require(at({9, 1, 8}).is_air(), std::format("{} is not placed after a click", name));
        }
        // Other blocks are, also after a click.
        take_and_place("stone");
        require(at({9, 1, 8}) == blocks::stone(), "stone is placed");
        for (const auto* name : {"structure_block", "jigsaw", "command_block"}) {
            s.operators = true;
            s.restart(true);
            s.command(std::format("setblock 9 1 8 {}", name));
            s.turn();
            s.turn();
            s.operators = false;
            s.restart(true);
            const auto before = at({9, 1, 8});
            require(!before.is_air() && before != blocks::stone(), "a block to break");
            std::size_t from = s.network->delivered(s.id).frames.size();
            s.input(s.packets.play("player_action").varint(0).position({9, 1, 8}).u8(1).varint(++s.sequence).take());
            s.turn();
            const auto answer = heard(s, from);
            require(at({9, 1, 8}) == before, std::format("{} is not broken", name));
            require(answer.names == (std::string_view(name) == "command_block" ? "block_update " : "block_update block_entity_data "),
                    std::format("{} comes back: {}", name, answer.names));
        }
    }
}

CIRCUIT_TEST("a structure is not saved under a name that no file can have") {
    for (const auto id : versions) {
        Bench b(id);
        b.step({b.cell(desk, "structure_block"), place({5, 4, 4}, blocks::stone())});
        ed::Structure s;
        s.mode = ed::Mode::save;
        s.offset = {1, 0, 0};
        s.size = {1, 1, 1};
        const auto save = [&](std::string name) { s.name = std::move(name); return b.press(ed::Action::save, s); };
        require(save("t:a") == ed::Answer::save_success && save("t:a.nbt/b") == ed::Answer::save_failure &&
                save("t:d.nbt/b") == ed::Answer::save_success && save("t:d") == ed::Answer::save_failure &&
                save("t:d/e") == ed::Answer::save_success, "a file is no directory");
        require(save("t:" + std::string(251, 'x')) == ed::Answer::save_success &&
                save("t:" + std::string(252, 'x')) == ed::Answer::save_failure &&
                save("t:" + std::string(256, 'x') + "/b") == ed::Answer::save_failure, "255 bytes with the extension");
    }
}

// Recorded: a pillager of a raid that goes on takes part in it again. Without
// that raid only the number of the wave remains.
CIRCUIT_TEST("a raider from a structure belongs to its raid as long as there is one") {
    using circuit::protocol::nbt::Tag;
    for (const auto id : versions) for (const auto* kind : {"pillager", "witch"}) for (const bool raid : {false, true}) {
        Bench b(id);
        b.step({SetDifficulty{2}, b.cell(desk, "structure_block")});
        if (raid) {
            auto state = b.strict->dump();
            Raid r;
            r.id = 7;
            r.center = desk;
            r.groups = 2;
            r.waves = 3;
            r.started = true;
            state.raids.levels[0].last_id = 8;
            state.raids.levels[0].events.push_back(r);
            b.restore(state);
        }
        // The full record of the body as a saved structure holds it.
        Bench maker(id);
        SpawnGroundMob born;
        born.species = std::string_view(kind) == "witch" ? GroundSpecies::witch : GroundSpecies::pillager;
        born.position = {4.5, 7., 4.5};
        born.health = 20.f;
        if (born.species == GroundSpecies::pillager) born.equipment = EquipmentProfile::initial(born.species);
        born.no_ai = born.no_gravity = born.persistent = true;
        maker.step({SetDifficulty{2}, born});
        const auto source = maker.strict->dump();
        require(source.overworld().entities.size() == 1, "a body to save");
        const std::array<const Entity*, 1> group{&source.overworld().entities[0]};
        const auto blob = maker.options.templates->save(DimensionId::overworld, group);
        circuit::protocol::Reader fields(blob.bytes());
        auto body = circuit::protocol::nbt::read_network(fields).value();
        body.set("RaidId", Tag::int_(7));
        body.set("Wave", Tag::int_(1));
        auto t = std::make_shared<ed::Template>();
        t->size = {1, 1, 1};
        t->palettes = {{blocks::air().raw()}};
        t->cells = {{0, 0, 0, 0, 0}};
        t->actors.push_back({{.5, 0., .5}, {}, saved_contents(body)});
        ed::Structure s;
        s.name = "t:raid";
        s.mode = ed::Mode::load;
        s.offset = {2, 0, 0};
        s.size = {1, 1, 1};
        s.ignore_entities = false;
        require(b.press(ed::Action::load, s, {}, t) == ed::Answer::load_success, "loaded");
        const auto state = b.strict->dump();
        const auto& bodies = state.overworld().entities;
        require(bodies.size() == 1, std::format("one {}", kind));
        if (bodies[0].kind == EntityKind::pillager) {
            const auto& role = std::get<RaiderData>(bodies[0].mob().equipped().profile.data);
            require(role.raid == (raid ? 7 : 0) && role.wave == 1, std::format("raid {} wave {}", role.raid, role.wave));
        }
        if (raid) {
            const auto& events = state.raids.levels[0].events;
            require(events.size() == 1 && events[0].members.size() == (bodies[0].kind == EntityKind::pillager), "the raid counts it");
        }
        b.save();
        b.step();
    }
}
} // namespace
