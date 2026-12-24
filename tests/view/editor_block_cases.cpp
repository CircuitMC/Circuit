// SPDX-License-Identifier: AGPL-3.0-only
// Structure blocks and jigsaw blocks in both engines. The expected values come
// from recordings of the official servers of 1.21.4 and 1.21.8.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "live_world.hpp"
#include "../../src/server/block_interpreter.hpp"
#include "../../src/server/editor_data.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/world_generator.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <array>
#include <filesystem>
#include <format>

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

    explicit Bench(std::string_view id) : bundle(**BundleRegistry::select_for_replay(id, portal_rules)) {
        options.templates = host::template_host(bundle, nullptr, {}, nullptr);
        options.generator = pieces;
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
} // namespace
