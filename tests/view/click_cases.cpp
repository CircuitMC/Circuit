// SPDX-License-Identifier: AGPL-3.0-only
// What a player's click on a block does, by hand and with an item, against
// both official servers (tests/fixtures/clicks/clicks.txt, recorded by the
// probes blocks/clicking_*). The scene is built with commands and the click
// arrives as a packet, so that the session, the engine and the messages to
// the client are all compared; the oracle must make the same of the tick.
#include "advancement_trial.hpp"
#include <iostream>
#include <cmath>
#include <regex>
#include <set>
#include "../../src/protocol/sound_tables.hpp"
#include "../../src/server/access.hpp"
#include "../../src/server/cart_data.hpp"
#include "../../src/server/block_interpreter.hpp"
#include "../../src/server/editor_data.hpp"
#include "../../src/server/predicate_snbt.hpp"
#include "../../src/view/data_command.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/placement_scenes.hpp"

namespace circuit::test::avatar {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using scenes::split;

constexpr BlockPos target{8, 1, 0};
constexpr Vec3 feet{8.5, 1, 3.5};

// How many of each kind lie there: whether two piles have become one by then
// depends on where they fell.
std::string in_piles(const std::vector<std::string>& lying) {
    std::map<std::string, int> kinds;
    static const std::regex count{"\"count\":([0-9]+)"};
    for (const auto& one : lying) {
        std::smatch found;
        if (std::regex_search(one, found, count)) kinds[std::regex_replace(one, count, "\"count\":*")] += std::stoi(found[1]);
        else ++kinds[one];
    }
    std::string out;
    for (const auto& [kind, n] : kinds) out += std::format("{}{} x {}", out.empty() ? "" : ";", kind, n);
    return out;
}

struct Click {
    std::string name;
    int mode{};
    bool sneaking{}, hungry{}, operating{};
    int face{};
    std::array<float, 3> cursor{};
    std::string item, state;
    std::vector<std::pair<BlockPos, std::string>> cells;
    std::vector<std::string> asides; // see tools/probe/clicking_fixture.py
    std::map<std::string, std::string> wanted;
    [[nodiscard]] std::optional<std::string> aside(std::string_view kind) const {
        for (const auto& one : asides)
            if (one.starts_with(kind) && one.size() > kind.size() && one[kind.size()] == ' ') return one.substr(kind.size() + 1);
        return std::nullopt;
    }
};

std::vector<std::string> fields(const std::string& line, const std::string& by) {
    std::vector<std::string> out;
    if (line.empty()) return out;
    for (const auto part : std::views::split(line, by)) out.emplace_back(part.begin(), part.end());
    return out;
}

std::vector<Click> clicks(std::string_view release) {
    std::ifstream in(std::filesystem::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/clicks/clicks.txt");
    require(in.is_open(), "clicks.txt");
    std::vector<Click> out;
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line.front() == '#') continue;
        const auto f = split(line, '\t');
        require(f.size() == 20, line);
        if (!std::ranges::contains(split(f[0], ' '), release)) continue;
        Click c{f[1], std::stoi(f[2]), f[3].contains('s'), f[3].contains('h'), f[3].contains('o'), std::stoi(f[4]), {}, {}, {}, {}, fields(f[9], ";;"), {}};
        std::istringstream at(f[5]);
        require(bool(at >> c.cursor[0] >> c.cursor[1] >> c.cursor[2]), line);
        c.item = f[6];
        c.state = f[7];
        std::map<BlockPos, std::string> cells{{{0, 0, -1}, "stone"}};
        for (int x = -1; x <= 1; ++x)
            for (int z = -1; z <= 1; ++z) cells[{x, -1, z}] = "stone";
        for (const auto& part : fields(f[8], ";;")) cells[scenes::cell(part.substr(0, part.find('=')))] = part.substr(part.find('=') + 1);
        c.cells.assign(cells.begin(), cells.end());
        static constexpr std::array names{"cells", "carried", "data", "menu", "heard", "entities", "drops", "shown", "food", "witness"};
        for (std::size_t i = 0; i < names.size(); ++i) c.wanted[names[i]] = f[10 + i];
        out.push_back(std::move(c));
    }
    return out;
}

std::string in_quotes(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) (c == '"' || c == '\\' ? out += '\\' : out) += c;
    return out + '"';
}

// The form of tools/probe/clicking_fixture.py: sorted keys and no spaces.
std::string text_of(const Tag& tag) {
    if (tag.type() == TagType::string) return in_quotes(tag.text());
    if (tag.type() == TagType::compound) {
        std::map<std::string, std::string> parts;
        for (const auto& key : tag.keys()) parts[key] = text_of(*tag.find(key));
        std::string out = "{";
        for (const auto& [key, value] : parts) out += (out.size() > 1 ? "," : "") + in_quotes(key) + ":" + value;
        return out + "}";
    }
    if (tag.type() == TagType::list) {
        std::string out = "[";
        for (const auto& part : tag.items()) out += (out.size() > 1 ? "," : "") + text_of(part);
        return out + "]";
    }
    auto text = server::macro_snbt(tag, true).value_or("?");
    std::erase(text, ' ');
    if (text.starts_with('[') && text.size() > 2 && text[2] == ';') // arrays print their type once
        std::erase_if(text, [n = 0](char c) mutable { return n++ > 1 && (c == 'B' || c == 'L'); });
    return text;
}

// The clicked block's data without what names it or its place and what only
// counts time, as the fixture leaves it out.
std::string data_of(const Tag& tag) {
    static const std::map<std::string, std::string> unsaid{
        {"id", ""}, {"x", ""}, {"y", ""}, {"z", ""}, {"components", "{}"}, {"Delay", ""}, {"CookingTimes", ""}, {"SpawnData", R"({"entity":{}})"}, {"ticks_since_song_started", ""}};
    auto rest = Tag::compound();
    for (const auto& key : tag.keys()) {
        const auto found = unsaid.find(key);
        if (found == unsaid.end() || (!found->second.empty() && text_of(*tag.find(key)) != found->second)) rest.set(key, *tag.find(key));
    }
    return text_of(rest);
}

std::string bare(std::string_view name) { return std::string(name.starts_with("minecraft:") ? name.substr(10) : name); }

std::string joined(std::vector<std::string> parts, std::string_view by = ";") {
    std::string out;
    for (const auto& part : parts) out += (out.empty() ? "" : std::string(by)) + part;
    return out;
}

// The longest key of a translated line, or its text.
std::string line_of(const Tag& tag) {
    if (tag.type() == TagType::string) return tag.text();
    if (const auto* key = tag.find("translate")) return key->text();
    if (const auto* text = tag.find("text")) return text->text();
    return {};
}

struct Yard {
    const char* release;
    std::unique_ptr<Host> h;
    std::shared_ptr<server::access::Book> book = std::make_shared<server::access::Book>();
    std::shared_ptr<const server::ServerData> data;
    int sequence{}, teleports{1}, bob_teleports{2};
    net::ConnId bob{};
    std::size_t bob_pings{};

    std::unique_ptr<server::Wire> names; // knows the enchantments by name

    explicit Yard(const char* version) : release(version) {
        const auto& bundle = **BundleRegistry::select_for_replay(std::string("java-") + version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        auto loaded = server::load_server_data(bundle, {jar, {}});
        require(loaded.has_value(), loaded ? "" : loaded.error());
        data = std::make_shared<const server::ServerData>(std::move(*loaded));
        names = std::make_unique<server::Wire>(bundle.protocol, data->components);
        view::ExtraCommands all;
        all.effects = all.items = all.clear = all.give = all.block_source = all.block_target = all.data = all.player_data = true;
        all.storage = all.entity_data = all.operations = true;
        const auto factory = [&](const VersionBundle& game, std::uint64_t seed, runtime::EngineOptions options, const WorldDump* state) {
            options.block_interpreter = server::command_interpreter(*data);
            if (data->packs) options.templates = server::template_host(game, &*data->packs, data->components, data->game);
            return runtime::server_engine_factory()(game, seed, options, state);
        };
        h = std::make_unique<Host>((std::string("java-") + version).c_str(), portal_rules, nullptr, 0, false, data, false, 2, true,
                                   factory, std::numeric_limits<std::size_t>::max(),
                                   view::ChunkProjection::current, view::operator_menu(bundle, 4, true, true, all).help,
                                   nullptr, book, std::function<void(std::string_view)>{},
                                   [](view::Sessions::Config& config) { config.enforce_whitelist = false; });
        h->join();
        h->tick({SetGameRule{"doMobSpawning", 0}, SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doDaylightCycle", 0}});
        for (int i = 0; i < 3; ++i) h->tick();
        operate(true);
        stand();
        // A bystander, two blocks aside.
        const auto peer = h->network.connect(h->bundle.protocol);
        bob = peer->id();
        h->network.admit({peer, {protocol::Uuid{8, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h->network.receive(bob, h->play("accept_teleportation").varint(1).take());
        h->tick();
        h->command("gamemode spectator Bob");
        h->command(std::format("tp Bob {} {} {}", feet.x + 2, feet.y + 1, feet.z));
        h->tick();
        h->network.receive(bob, h->play("accept_teleportation").varint(2).take());
        h->tick();
    }
    void operate(bool on) { h->sessions.console_admin(on ? "op Alice" : "deop Alice", h->out); }
    void stand() {
        h->command(std::format("tp Alice {} {} {} 180 30", feet.x, feet.y, feet.z));
        h->tick();
        h->confirm(++teleports);
        h->tick();
        const auto at = h->engine->player(player).value().avatar->position;
        require(at == feet && h->engine->block(level, target).has_value(), std::format("the player stands at {} {} {}", at.x, at.y, at.z));
    }
    std::vector<Bytes> heard(std::string_view kind, std::size_t from) { return heard(h->id, kind, from); }
    std::vector<Bytes> heard(net::ConnId who, std::string_view kind, std::size_t from) {
        auto at = from;
        return h->selected(who, at, {h->packet(kind)});
    }
    void calm() {
        h->calm(0);
        for (const auto& ping : h->selected(bob, bob_pings, {h->packet("keep_alive")})) {
            protocol::Reader in(ping);
            (void)in.varint();
            h->network.receive(bob, h->play("keep_alive").i64(in.i64().value()).take());
        }
    }
    // The sounds and events a player is sent, a drawn pitch as "~" where
    // `wanted` says so.
    std::string sounds(net::ConnId who, std::size_t from, const std::string& wanted) {
        std::vector<std::string> out;
        const auto asked = split(wanted, ';');
        static constexpr std::array categories{"master", "music", "record", "weather", "block", "hostile", "neutral", "player", "ambient", "voice", "ui"};
        for (const auto* kind : {"sound", "sound_entity"})
            for (const auto& packet : heard(who, kind, from)) {
                protocol::Reader in(packet);
                (void)in.varint();
                const auto id = in.varint().value();
                std::string name;
                if (id == 0) {
                    name = in.string(32767).value();
                    if (in.boolean().value()) (void)in.f32();
                } else name = protocol::detail::sound_table(h->bundle.protocol)[id - 1];
                const std::string category = categories.at(in.varint().value());
                if (std::string_view(kind) == "sound") (void)in.i32(), (void)in.i32(), (void)in.i32();
                else (void)in.varint();
                const auto volume = in.f32().value(), pitch = in.f32().value();
                const auto start = std::format("{} {} {:.4g}", bare(name), category, volume);
                const bool drawn = std::ranges::contains(asked, start + " ~") && pitch >= .4f && pitch <= 1.6f;
                out.push_back(drawn ? start + " ~" : std::format("{} {:.4g}", start, pitch));
            }
        for (const auto& packet : heard(who, "level_event", from)) {
            protocol::Reader in(packet);
            (void)in.varint();
            const auto event = in.i32().value();
            (void)in.position();
            out.push_back(std::format("event {} {}", event, in.i32().value()));
        }
        for (const auto& packet : heard(who, "block_event", from)) {
            protocol::Reader in(packet);
            (void)in.varint(), (void)in.position();
            const int a = in.u8().value(), b = in.u8().value();
            out.push_back(std::format("action {} {}", a, b));
        }
        std::ranges::sort(out);
        return joined(out);
    }

    // Empties the yard of blocks and entities.
    void empty() {
        std::vector<CommandBody> clear;
        for (int dy = 4; dy >= -2; --dy)
            for (int dx = -3; dx <= 3; ++dx)
                for (int dz = -3; dz <= 2; ++dz) clear.push_back(place(scenes::offset(target, {dx, dy, dz}), blocks::air()));
        clear.push_back(place(scenes::offset(target, {0, -1, 3}), blocks::stone()));
        h->tick(std::move(clear));
        h->command("kill @e[type=!player]");
        for (int i = 0; i < 25; ++i) h->tick();
    }
    void set(BlockPos by, std::string_view state) {
        const auto at = scenes::offset(target, by);
        h->command(std::format("setblock {} {} {} {}", at.x, at.y, at.z, state));
    }
    void use(BlockPos by, int face, std::array<float, 3> cursor) {
        const auto at = scenes::offset(target, by);
        h->input(h->play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(face)
                     .f32(cursor[0]).f32(cursor[1]).f32(cursor[2]).boolean(false).boolean(false).varint(++sequence).take());
        h->tick();
    }
    struct Ears { std::size_t alice, bob; };
    Ears ears() { return {h->network.delivered(h->id).frames.size(), h->network.delivered(bob).frames.size()}; }

    // What the click did, by the names of the fixture's fields.
    std::map<std::string, std::string> click(const Click& c, bool& agrees) {
        const auto place_of = [](BlockPos by) { return scenes::offset(target, by); };
        require(h->sessions.find(h->id), "the player is still there, not " + h->network.delivered(h->id).kicked.value_or("gone"));
        calm();
        operate(true);
        std::vector<CommandBody> clear;
        for (int dy = 4; dy >= -2; --dy)
            for (int dx = -3; dx <= 3; ++dx)
                for (int dz = -3; dz <= 2; ++dz) clear.push_back(place(place_of({dx, dy, dz}), blocks::air()));
        clear.push_back(place(place_of({0, -1, 3}), blocks::stone()));
        static constexpr std::array modes{"survival", "creative", "adventure", "spectator"};
        h->command(std::format("gamemode {} Alice", modes.at(static_cast<std::size_t>(c.mode))));
        h->tick(std::move(clear));
        h->command("kill @e[type=!player]");
        h->tick();
        // The dead lie for a second, and a dump numbers all entities anew.
        for (int i = 0; i < 50 && !h->engine->dump().overworld().entities.empty(); ++i) {
            if (i % 5 == 4) h->command("kill @e[type=!player]");
            h->tick();
        }
        h->command("clear Alice");
        // A peaceful world would take the monster away at once.
        const bool monsters = c.item == "zombie_spawn_egg" || (c.aside("summon") && !c.aside("difficulty"));
        h->command(monsters ? "difficulty easy" : "difficulty " + c.aside("difficulty").value_or("peaceful"));
        const auto asked = h->network.delivered(h->id).frames.size();
        const auto put = [&](BlockPos by, const std::string& state) {
            const auto at = place_of(by);
            const auto data = state.find('{');
            if (data != std::string::npos && (state.starts_with("oak_sign{") || state.starts_with("chiseled_bookshelf") ||
                state.starts_with("lectern[has_book=true]") || state.starts_with("beacon{") ||
                state.starts_with("spawner{SpawnData:"))) {
                h->tick();
                h->command(std::format("setblock {} {} {} {}", at.x, at.y, at.z, state));
                h->tick();
                return;
            }
            // Put the remaining named blocks down by hand.
            if (const auto quote = state.find("{CustomName:"); quote != std::string::npos) {
                h->command(std::format("setblock {} {} {} short_grass", at.x, at.y, at.z));
                // Its state is the default one, as the recording's command set it.
                const auto name = state.substr(0, state.find_first_of("[{"));
                const auto whole = scenes::notation_of(BlockState::registered(registry::block(registry::find_block(release, name).value()).default_state));
                std::string kept;
                if (const auto open = whole.find('['); open != std::string::npos)
                    for (const auto& part : split(whole.substr(open + 1, whole.size() - open - 2), ','))
                        kept += std::format("{}{}:\"{}\"", kept.empty() ? "" : ",", part.substr(0, part.find('=')), part.substr(part.find('=') + 1));
                // A shulker box gives the component back with its item.
                kept = name == "shulker_box" ? "" : std::format(",block_state={{{}}}", kept);
                h->command(std::format("item replace entity Alice hotbar.0 with {}[custom_name={}{}]", name,
                                       state.substr(quote + 12, state.size() - quote - 13), kept));
                h->tick();
                use(by, 1, {.5f, 1.f, .5f});
                h->command("clear Alice");
                return;
            }
            h->command(std::format("setblock {} {} {} {}", at.x, at.y, at.z, state.substr(0, data)));
            if (data != std::string::npos) h->tick(), h->command(std::format("data merge block {} {} {} {}", at.x, at.y, at.z, state.substr(data)));
        };
        const bool hung = c.aside("dig") && c.name.ends_with(" below"); // it needs the block above first
        if (hung) put({}, c.state);
        for (const auto& [by, state] : c.cells) if (by < BlockPos{}) put(by, state);
        if (!hung) put({}, c.state);
        for (const auto& [by, state] : c.cells) if (BlockPos{} < by) put(by, state);
        if (!c.item.empty()) h->command("item replace entity Alice hotbar.0 with " + c.item);
        h->tick();
        if (c.hungry) {
            h->command("effect give Alice hunger 60 255");
            for (int i = 0; i < 40; ++i) h->tick();
            h->command("effect clear Alice");
        }
        const auto stand_at = [&](const std::string& text) { // "<mode or kind> <cell> [data]"
            std::istringstream in(text);
            std::string kind, rest;
            int x{}, y{}, z{};
            in >> kind >> x >> y >> z;
            std::getline(in, rest);
            // The recorded ones were held still, which not every kind here can be.
            for (const std::string held : {"NoAI:1b", "NoGravity:1b", "Silent:1b"}) {
                // A suspended stand does not tread on a plate placed at its feet.
                if (kind == "armor_stand" && held == "NoGravity:1b") continue;
                // See below.
                if (kind == "falling_block" && held == "NoGravity:1b") continue;
                for (const auto& text : {held + ",", "," + held, held})
                    if (const auto cut = rest.find(text); cut != std::string::npos) rest.erase(cut, text.size());
            }
            if (rest == " {}") rest.clear();
            const auto at = place_of({x, y, z});
            return std::tuple{kind, std::format("{} {} {}", at.x + .5, at.y, at.z + .5), rest};
        };
        for (const auto& one : c.asides)
            if (one.starts_with("summon ")) {
                const auto [kind, at, extra] = stand_at(one.substr(7));
                // Without its NoGravity, which no entity of this kind keeps yet, it would land in the grass.
                if (kind != "falling_block" || !extra.contains("NoGravity:1b")) h->command("summon " + kind + " " + at + extra);
            }
        if (const auto guest = c.aside("guest")) {
            const auto [mode, at, extra] = stand_at(*guest);
            h->command("gamemode " + mode + " Bob");
            h->command("tp Bob " + at);
            h->tick();
            h->network.receive(bob, h->play("accept_teleportation").varint(++bob_teleports).take());
        }
        if (std::getenv("CIRCUIT_CLICK_ANSWERS"))
            for (const auto& packet : heard("system_chat", asked)) {
                protocol::Reader in(packet);
                (void)in.varint();
                if (const auto line = protocol::nbt::read_network(in); line && !text_of(*line).contains("setblock.success")) std::cerr << c.name << ": " << text_of(*line) << "\n";
            }
        h->tick();
        operate(c.operating);
        const auto sneak = [&](bool held) {
            if (h->bundle.protocol < 770) h->input(h->play("player_command").varint(1).varint(held ? 0 : 1).varint(0).take());
            else h->input(h->play("player_input").u8(held ? 0x20 : 0).take());
        };
        const auto cells = [&] {
            std::map<BlockPos, BlockState> out;
            for (int dx = -3; dx <= 3; ++dx)
                for (int dy = -3; dy <= 3; ++dy)
                    for (int dz = -3; dz <= 3; ++dz) out[{dx, dy, dz}] = h->engine->block(level, place_of({dx, dy, dz})).value_or(BlockState::unloaded_sentinel());
            return out;
        };
        const auto before = cells();
        std::map<std::string, std::string> got;
        if (before.at({}).is_air()) {
            got["cells"] = "the block does not stand";
            for (const auto& packet : heard("system_chat", asked)) {
                protocol::Reader in(packet);
                (void)in.varint();
                if (const auto line = protocol::nbt::read_network(in); line) got["cells"] += " " + text_of(*line);
            }
            return got;
        }
        sneak(c.sneaking);
        h->tick();
        const auto dig = c.aside("dig");
        // Who does not stand digs five times as slowly.
        if (dig) h->input(h->play("move_player_status_only").u8(1).take()), h->tick();
        const auto mine = [&](int status) {
            const auto at = place_of(scenes::cell(*dig));
            h->input(h->play("player_action").varint(status).position({at.x, at.y, at.z}).u8(1).varint(++sequence).take());
        };
        const auto at_once = [&](BlockState s) {
            return gameplay::destroy_progress(s, h->engine->player(player)->slots[36], true, false, data->game.get(), {}) >= 1.f;
        };
        if (dig && c.mode == 0) {
            const auto stood = h->engine->block(level, place_of(scenes::cell(*dig)));
            if (!at_once(*stood)) {
                mine(0);
                for (int i = 0; i < 120; ++i) h->tick();
            }
        }
        const auto from = h->network.delivered(h->id).frames.size(), bob_from = h->network.delivered(bob).frames.size();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        const auto dump = h->engine->dump();
        std::set<EntityId> known;
        for (const auto& e : dump.overworld().entities) known.insert(e.id);
        const auto reference = oracle::oracle_engine_factory()(h->bundle, 7, options, &dump);
        if (dig) mine(c.mode == 0 && !at_once(*h->engine->block(level, place_of(scenes::cell(*dig)))) ? 2 : 0);
        else h->input(h->play("use_item_on").varint(0).position({target.x, target.y, target.z}).varint(c.face)
                     .f32(c.cursor[0]).f32(c.cursor[1]).f32(c.cursor[2]).boolean(false).boolean(false).varint(++sequence).take());
        h->sessions.process(h->network, h->out, *h->engine);
        h->sessions.prepare_tick(*h->engine);
        const auto commands = h->queue.drain();
        h->engine->advance(commands);
        reference->advance(commands);
        agrees = h->engine->dump() == reference->dump();
        h->sessions.publish(*h->engine, h->out);
        h->out.flush();
        // The first stroke of a brush is heard some ticks later.
        // What lost its hold by the blow may break by a block tick.
        if (dig) for (int i = 0; i < 6; ++i) h->tick();
        if (c.item == "brush") for (int i = 0; i < 6; ++i) h->tick();

        std::map<BlockPos, BlockState> after;
        for (const auto& r : reference->trace())
            if (r.kind == TraceKind::block_changed && r.key.phase == Phase::commands) after[r.pos] = BlockState::decode(static_cast<std::uint32_t>(r.b)).value();
        std::vector<std::string> changed;
        for (const auto& [by, was] : before) {
            const auto found = after.find(place_of(by));
            if (dig) {
                const auto now = h->engine->block(level, place_of(by)).value();
                if (now != was && !(now.is(BlockType::water) && now != blocks::water_source())) changed.push_back(std::format("{} {} {}={}", by.x, by.y, by.z, scenes::notation_of(now)));
                continue;
            }
            if (found == after.end() || found->second == was || (found->second.is(BlockType::water) && found->second != blocks::water_source())) continue;
            changed.push_back(std::format("{} {} {}={}", by.x, by.y, by.z, scenes::notation_of(found->second)));
        }
        got["cells"] = joined(changed, ";;");
        const auto inventory = *h->engine->player(player);
        const auto& tables = *protocol::ContentTables::for_protocol(h->bundle.protocol);
        const auto carried = view::player_data_source(inventory, 0, true, "Inventory", tables, *names);
        const auto* list = carried ? carried->find("Inventory") : nullptr;
        got["carried"] = list ? text_of(*list) : "unknown";
        // A compass keeps the place where the recorded lodestone stood.
        if (const auto to = got["carried"].find(std::format("[I;{},{},{}]", target.x, target.y, target.z)); to != std::string::npos)
            got["carried"].replace(to, got["carried"].find(']', to) + 1 - to, "[I;8,-40,8]");
        const auto found = h->engine->block_entity(level, target);
        const auto box = found ? *found : std::nullopt;
        const auto told = box ? view::block_data_source(*box, *h->engine->block(level, target), target, tables, *names) : std::nullopt;
        got["data"] = told ? data_of(*told) : box || !gameplay::registry::block_entity_type(h->engine->block(level, target)->registry_state()).empty() ? "no data" : "";

        static constexpr std::array menus{
            "generic_9x1", "generic_9x2", "generic_9x3", "generic_9x4", "generic_9x5", "generic_9x6", "generic_3x3", "crafter_3x3", "anvil", "beacon", "blast_furnace", "brewing_stand", "crafting", "enchantment", "furnace", "grindstone", "hopper", "lectern", "loom", "merchant", "shulker_box", "smithing", "smoker", "cartography_table", "stonecutter"};
        // Compare missing windows too for spectators and lectern clicks.
        if (c.mode == 3 || c.state.starts_with("lectern")) got["menu"] = "";
        for (const auto& packet : heard("open_screen", from)) {
            protocol::Reader in(packet);
            (void)in.varint(), (void)in.varint();
            got["menu"] = menus.at(static_cast<std::size_t>(in.varint().value()));
        }
        if (!heard("open_sign_editor", from).empty()) got["menu"] = "open_sign_entity";
        if (!heard("open_book", from).empty()) got["menu"] = "open_book";
        const auto& told_to_bob = c.wanted.at("witness") == "=" ? c.wanted.at("heard") : c.wanted.at("witness");
        // The creatures were kept still and quiet in the recordings.
        const auto quiet = [&](const std::string& all) {
            auto each = split(all, ';');
            if (c.aside("summon")) std::erase_if(each, [](const std::string& one) { return one.starts_with("entity.") && !one.starts_with("entity.arrow"); });
            return joined(each);
        };
        got["heard"] = quiet(sounds(h->id, from, c.wanted.at("heard")));
        const auto witness = quiet(sounds(bob, bob_from, told_to_bob));
        got["witness"] = witness == told_to_bob ? c.wanted.at("witness") : witness;
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(h->bundle.schema.content_release)};
        std::vector<std::string> born, lying;
        const auto now = h->engine->dump();
        for (const auto& e : now.overworld().entities) {
            if (known.contains(e.id) || e.kind == EntityKind::falling_block) continue;
            born.push_back(bare(e.kind == EntityKind::minecart ? server::cart_data::id(e.vehicle_load().type()) : entity_kind_name(e.kind)));
            if (e.kind == EntityKind::item) {
                const auto item = view::entity_data_source(e, "Item", h->bundle, tables, *names, palette);
                const auto* stack = item ? item->find("Item") : nullptr;
                lying.push_back(stack ? text_of(*stack) : "no data");
            }
        }
        std::ranges::sort(born);
        std::ranges::sort(lying);
        got["entities"] = joined(born);
        got["drops"] = in_piles(split(joined(lying), ';'));
        std::vector<std::string> said;
        for (const auto& packet : heard("system_chat", from)) {
            protocol::Reader in(packet);
            (void)in.varint();
            const auto line = protocol::nbt::read_network(in);
            if (line && !line_of(*line).starts_with("chat.type.advancement")) said.push_back(line_of(*line));
        }
        got["shown"] = joined(said);
        got["food"] = "";
        for (const auto& packet : heard("set_health", from)) {
            protocol::Reader in(packet);
            (void)in.varint(), (void)in.f32();
            if (const auto food = in.varint().value(); food != 20) got["food"] = std::to_string(food);
        }
        if (c.sneaking) sneak(false);
        if (c.aside("guest")) {
            operate(true);
            h->command("gamemode spectator Bob");
            h->command(std::format("tp Bob {} {} {}", feet.x + 2, feet.y + 1, feet.z));
            h->tick();
            h->network.receive(bob, h->play("accept_teleportation").varint(++bob_teleports).take());
        }
        h->tick();
        return got;
    }
};

// Clicks whose result the servers draw, or that nothing but time decides: the
// fields left out. The oracle still has to agree.
std::set<std::string> left_out(const Click& c) {
    // Compare the separate name and component map on heads, tables and
    // banners, and both components alongside the sign's two faces.
    if (c.item.contains("custom_data") && !c.item.starts_with("skeleton_skull[") && !c.item.starts_with("player_head[") &&
        !c.item.starts_with("enchanting_table[") && !c.item.starts_with("white_banner[") && !c.item.starts_with("oak_sign["))
        return {"data"};
    if (c.name.starts_with("filled_campfire")) return {"carried", "drops"}; // picked up when the recording looked
    // Of trees there is no generator here, and a dripleaf's height is drawn.
    if (c.item.starts_with("bone_meal") && (c.state == "azalea" || c.state == "brown_mushroom" || c.state == "small_dripleaf"))
        return {"cells", "data", "carried", "entities", "drops", "heard", "witness"};
    if (c.item.starts_with("bone_meal")) return {"cells", "data", "entities", "drops"};
    if (c.name.contains("composter[level=6]")) return {"cells", "data", "carried", "entities", "drops", "heard", "witness"};
    if (c.name.contains("explodes")) return {"cells", "data", "carried", "entities", "drops"};
    if (c.state.starts_with("dragon_egg") || c.state.starts_with("observer")) return {"cells"};
    // The time of day, not the click.
    if (c.wanted.at("cells").contains("daylight_detector") && c.wanted.at("cells").contains("power=7")) return {"cells", "witness"};
    // What falls out may land within the player's reach at once.
    if (c.state.starts_with("composter[level=8]") || c.state.starts_with("beehive[honey_level=5") || c.state == "rooted_dirt") return {"carried", "drops", "entities"};
    if (c.aside("dig")) {
        // Experience is drawn, silverfish run off, and a slow world lets a cell pass unseen.
        if (c.state.starts_with("spawner") || c.state.starts_with("sculk_") || c.state == "infested_stone") return {"cells", "entities"};
        if (c.state == "frosted_ice") return {"cells"};
        if (c.name.contains("dead_bush")) return {"entities", "drops"}; // its sticks are drawn
        // A hanging tip had fallen before the recording's click; what falls
        // beside the player may have been picked up when it looked.
        for (const auto* gone : {"pointed_dripstone[vertical_direction=down] below", "vine[up=true] below", "mangrove_propagule[hanging=true] below"})
            if (c.name.ends_with(gone)) return {"cells", "drops", "entities", "heard", "witness"};
        if (c.name.contains("coral_wall_fan")) return {"cells", "drops", "carried"}; // when it dies is drawn
        if ((c.state.starts_with("tall_grass") || c.state.starts_with("large_fern")) && c.mode == 0 && c.item != "shears")
            return {"drops", "entities"}; // seeds are drawn
        if (c.state.starts_with("decorated_pot")) return {"drops", "entities"}; // piles meet
        if (c.name.ends_with(" below") || c.name.ends_with(" beside")) return {"drops", "carried"};
        if (c.state.starts_with("daylight_detector{")) return {"witness"}; // the time of day
        if (c.state.starts_with("player_head{") || c.state.starts_with("skeleton_skull{")) return {"drops", "witness"}; // it hangs on the wall here
        if (c.wanted.at("drops").empty() && c.wanted.at("entities").contains("item")) return {"drops"};
    }
    // Some kinds cannot be held in the air here, the bat flies and the slime jumps.
    if (c.name.ends_with("pig above") || c.name.ends_with("minecart above") || c.name.ends_with("bat there") || c.name.ends_with("slime there")) return {"cells", "carried", "witness", "data", "entities"};
    if (c.name.ends_with("glow_item_frame there")) return {"entities", "drops"}; // it finds no hold
    if (c.name.ends_with("arrow above")) return {"heard", "witness"}; // it was held in the air
    // A triggered crafter still checks its surroundings immediately.
    if (c.name.starts_with("crafter{triggered:") && c.name.contains(" on short_grass"))
        return {"cells", "heard", "witness", "data"};
    if (c.item.starts_with("vault")) return {"data"}; // when it saw the player
    if (c.name.ends_with(" on bubble_column")) return {"cells"}; // whether the column above was seen to go
    if (c.aside("difficulty")) return {"drops"}; // the wither was killed before they were counted
    if (c.item.starts_with("furnace[container=") && c.item.contains("coal")) return {"cells", "data"}; // it burns on
    if (c.name == "stick on white_bed") return {"shown"}; // whether an earlier click set the same spawn
    // Lit TNT went off beside these.
    if (c.item == "fire_charge" && (c.state == "tnt" || c.face == 1)) return {"cells", "carried", "drops", "heard", "witness"};
    if (c.state.starts_with("sweet_berry_bush")) return {"drops"};
    // The key opens an ominous vault only after it has seen the player.
    if (c.state.starts_with("vault")) return {"cells", "data"};
    // Water runs out of these before the fire is laid.
    if (c.state.contains("waterlogged=true") && (c.item == "flint_and_steel" || c.item == "fire_charge")) return {"cells", "carried", "heard", "witness"};
    return {};
}

void compare(const char* release) {
    if (!official_jar(std::string_view(release) == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4")) return;
    Yard yard(release);
    // The former inventory-only reader returned "no data" for these
    // blocks. Compare the newly visible field separately in both directions.
    std::ifstream marks(CIRCUIT_SOURCE_DIR "/tests/view/click_data_gaps.txt");
    require(marks.is_open(), "click_data_gaps.txt");
    std::set<std::string> gaps;
    const auto prefix = std::string(release) + " ";
    for (std::string line; std::getline(marks, line);)
        if (line.starts_with(prefix)) require(gaps.insert(line.substr(prefix.size())).second, line);
    std::size_t compared{}, wrong{};
    std::string report;
    for (const auto& c : clicks(release)) {
        if (const auto* only = std::getenv("CIRCUIT_CLICK"); only && !c.name.contains(only)) continue;
        // A sign face with no messages cannot be loaded as editable text.
        if (c.state == "oak_sign{front_text:{has_glowing_text:1b}}" || c.state.starts_with("decorated_pot{") ||
            c.state.starts_with("jukebox[has_record=true]")) continue;
        if (c.aside("dig") && c.state.starts_with("moving_piston")) continue;
        if (c.name.starts_with("jukebox{has_record") || c.name.starts_with("wrong_furnace")) continue; // refused (docs/SIMULATION.md)
        bool agrees = true;
        const auto got = yard.click(c, agrees);
        std::string bad = agrees ? "" : "\n    the oracle differs";
        const auto skipped = left_out(c);
        for (const auto& [name, value] : got) {
            const auto& want = c.wanted.at(name);
            if (name == "data" && gaps.erase(c.name)) {
                if (value == "no data") bad += "\n    lost access to block data";
                else if (value == want) bad += "\n    block data no longer a gap";
                else if (std::getenv("CIRCUIT_TALK_GAPS"))
                    std::cerr << std::format("{} {} data: {} instead of {}\n", release, c.name, value, want);
            } else if (value != (name == "drops" ? in_piles(split(want, ';')) : want) && !skipped.contains(name) &&
                       (value != "no data" || (name == "data" && (c.item.contains("custom_data") || c.state.starts_with("oak_sign{")))))
                bad += std::format("\n    {}: {} instead of {}", name, value, want);
        }
        ++compared;
        if (!bad.empty()) ++wrong, report += std::format("\n{} {}{}", release, c.name, bad);
    }
    if (!std::getenv("CIRCUIT_CLICK") && !gaps.empty()) require(false, "missing data gap " + *gaps.begin());
    require(compared > 0, "clicks to compare");
    require(!wrong, std::format("{} of {} clicks differ{}", wrong, compared, report));
}

// `/setblock` of every block's default state among other blocks
// (tests/fixtures/clicks/setting.txt).
void set_blocks(const char* release) {
    if (!official_jar(std::string_view(release) == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4")) return;
    std::ifstream in(std::filesystem::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/clicks/setting.txt");
    require(in.is_open(), "setting.txt");
    std::map<std::pair<std::string, std::string>, std::pair<std::string, std::string>> wanted;
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line.front() == '#') continue;
        const auto f = scenes::split(line, '\t');
        if (std::ranges::contains(scenes::split(f.at(0), ','), release)) wanted[{f.at(1), f.at(2)}] = {f.at(3), f.at(4)};
    }
    const std::map<std::string, std::vector<std::pair<BlockPos, std::string>>> scenery{
        {"on stone", {{{0, -1, 0}, "stone"}}},
        {"in stone", {{{0, -1, 0}, "stone"}, {{0, 1, 0}, "stone"}, {{0, 0, -1}, "stone"}, {{0, 0, 1}, "stone"}, {{-1, 0, 0}, "stone"}, {{1, 0, 0}, "stone"}}},
        {"on end stone", {{{0, -1, 0}, "end_stone"}}},
        {"on dirt", {{{0, -1, 0}, "dirt"}}},
        {"between its kind", {{{0, -1, 0}, "stone"}, {{0, 0, -1}, ""}, {{1, 0, 0}, ""}}},
        {"under stone", {{{0, 1, 0}, "stone"}}}};
    Yard yard(release);
    auto& h = *yard.h;
    h.command("gamemode spectator Alice");
    h.tick();
    // Kelp and vines draw their age.
    const auto told = [](BlockState s) {
        static const std::regex drawn(R"((,?)age=\d+(,?))");
        auto text = scenes::notation_of(s);
        if (text.starts_with("kelp") || text.starts_with("cave_vines") || text.starts_with("twisting") || text.starts_with("weeping"))
            text = std::regex_replace(text, drawn, "");
        if (text.ends_with("[]")) text.resize(text.size() - 2);
        return text;
    };
    const auto& tables = *protocol::ContentTables::for_protocol(h.bundle.protocol);
    std::size_t compared{}, wrong{}, hearts{};
    std::string report;
    for (const auto& [scene, cells] : scenery)
        for (std::uint16_t i = 0; i < gameplay::registry::block_count(); ++i) {
            // The two creaking hearts have one command name and different default states.
            const std::string name(gameplay::registry::game_name(i));
            if (gameplay::registry::find_block(release, name) != i) continue;
            if (name.ends_with("air") || name == "moving_piston" || name == "daylight_detector" || !tables.block_id("minecraft:" + name)) continue;
            const auto& block = gameplay::registry::block(i);
            if (const auto* only = std::getenv("CIRCUIT_CLICK"); only && !(name + " " + scene).contains(only)) continue;
            yard.calm();
            std::vector<CommandBody> clear;
            for (int pass = 0; pass < 2; ++pass)
                for (int dy = 2; dy >= -2; --dy)
                    for (int dx = -2; dx <= 2; ++dx)
                        for (int dz = -2; dz <= 2; ++dz) clear.push_back(place(scenes::offset(target, {dx, dy, dz}), blocks::air()));
            h.tick(std::move(clear));
            h.command("kill @e[type=!player]");
            h.tick();
            for (const auto& [by, state] : cells) {
                const auto at = scenes::offset(target, by);
                h.command(std::format("setblock {} {} {} {}", at.x, at.y, at.z, state.empty() ? name : state));
            }
            h.command(std::format("setblock {} {} {} {}", target.x, target.y, target.z, name));
            h.sessions.process(h.network, h.out, *h.engine);
            h.sessions.prepare_tick(*h.engine);
            h.engine->advance(h.queue.drain());
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            const auto found = wanted.find({scene, name});
            const auto want = found == wanted.end() ? told(BlockState::registered(block.default_state)) : found->second.first;
            if (name == "creaking_heart") {
                // setting.txt omits defaults. Check the release's state independently
                // against the upright heart in placement/placement-*.txt.
                require(want == (h.bundle.protocol == 769 ? "creaking_heart[active=false,axis=y,natural=false]"
                                                          : "creaking_heart[axis=y,creaking_heart_state=uprooted,natural=false]"),
                        "the heart default for this release");
                ++hearts;
            }
            const auto differences = [&] {
                std::string bad;
                const auto state = [&](BlockPos by) { return told(h.engine->block(level, scenes::offset(target, by)).value()); };
                if (const auto got = state({}); got != want) bad += std::format("\n    {} instead of {}", got, want);
                if (found != wanted.end() && !found->second.second.empty())
                    for (const auto& other : scenes::split(found->second.second, ';')) {
                        const auto cut = other.find('=');
                        if (const auto got = state(scenes::cell(other.substr(0, cut))); got != other.substr(cut + 1)) bad += std::format("\n    beside: {} instead of {}", got, other);
                    }
                return bad;
            };
            auto bad = differences();
            // The recorded state is the first one sent, after the block ticks
            // of the tick the command ran in: a plant may be gone by then.
            for (int i = 0; i < 2 && !bad.empty(); ++i) {
                h.tick();
                if (differences().empty()) bad.clear();
            }
            ++compared;
            if (!bad.empty()) ++wrong, report += std::format("\n{} {} {}{}", release, name, scene, bad);
        }
    require(compared > 0, "blocks to set");
    if (!std::getenv("CIRCUIT_CLICK")) require(hearts == scenery.size(), "one creaking heart per setblock scene");
    require(!wrong, std::format("{} of {} blocks differ{}", wrong, compared, report));
}
CIRCUIT_TEST("/setblock joins every block to its neighbors as on the official 1.21.4 server") { set_blocks("1.21.4"); }
CIRCUIT_TEST("/setblock joins every block to its neighbors as on the official 1.21.8 server") { set_blocks("1.21.8"); }

// What is heard when a block is put down, powered, pressed and trodden on
// (tests/fixtures/clicks/hearing.txt).
void hear(const char* release) {
    if (!official_jar(std::string_view(release) == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4")) return;
    Yard yard(release);
    struct Scene { BlockPos click; int face; std::vector<std::pair<BlockPos, std::string>> cells; };
    static constexpr std::array faces{"down", "up", "north", "south", "west", "east"};
    std::vector<Scene> settings;
    std::ifstream file(std::filesystem::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/clicks/hearing.txt");
    std::size_t compared{}, wrong{};
    std::string report;
    const auto expect = [&](const std::string& what, const std::string& got, const std::string& want) {
        ++compared;
        if (got != want) ++wrong, report += std::format("\n    {}: {} instead of {}", what, got, want);
    };
    // Events and block actions are the click fixture's.
    const auto sounds = [&](net::ConnId who, std::size_t from, const std::string& want) {
        auto all = split(yard.sounds(who, from, want), ';');
        std::erase_if(all, [](const std::string& s) { return s.starts_with("event") || s.starts_with("action"); });
        return joined(all);
    };
    for (std::string line; std::getline(file, line);) {
        if (line.starts_with('#')) continue;
        const auto part = fields(line, "\t");
        if (part[0] == "scene") {
            Scene s{scenes::cell(part[2]), static_cast<int>(std::ranges::find(faces, part[3]) - faces.begin()), {}};
            for (const auto& cell : fields(part[4], ";;")) {
                const auto by = cell.find('=');
                s.cells.emplace_back(scenes::cell(cell.substr(0, by)), cell.substr(by + 1));
            }
            std::ranges::sort(s.cells, {}, [](const auto& c) { return c.first.y; });
            settings.push_back(std::move(s));
            continue;
        }
        if (!part[1].contains(release)) continue;
        if (const auto* only = std::getenv("CIRCUIT_CLICK"); only && !line.contains(only)) continue;
        yard.calm();
        yard.empty();
        auto& h = *yard.h;
        const auto name = part[0] + " " + part[2];
        if (part[0] == "put") {
            const auto& scene = settings.at(static_cast<std::size_t>(std::stoi(part[3])));
            for (const auto& [by, state] : scene.cells) yard.set(by, state);
            h.command("clear Alice");
            h.command("item replace entity Alice hotbar.0 with " + part[2]);
            h.tick();
            const auto from = yard.ears();
            std::array<float, 3> cursor{.5f, .5f, .5f};
            cursor[scene.face < 2 ? 1 : scene.face < 4 ? 2 : 0] = scene.face % 2 ? 1.f : 0.f;
            yard.use(scene.click, scene.face, cursor);
            expect(name, sounds(yard.bob, from.bob, part[4]), part[4]);
            continue;
        }
        yard.set({0, -1, 0}, "stone");
        yard.set({}, part[2] + (part[0] == "press" ? "[face=floor]" : ""));
        h.tick();
        const auto first = yard.ears();
        const auto at = scenes::offset(target, {});
        if (part[0] == "power") yard.set({0, 0, 1}, "redstone_block"), h.tick();
        else if (part[0] == "press") yard.use({}, 1, {.5f, .1f, .5f});
        else {
            h.command(std::format("summon armor_stand {} {} {}", at.x + .5, at.y + .1, at.z + .5));
            for (int i = 0; i < 3; ++i) h.tick();
        }
        expect(name + ", first, bystander", sounds(yard.bob, first.bob, part[3]), part[3]);
        // The client of the one who presses has played the sound itself.
        expect(name + ", first, player", sounds(h.id, first.alice, part[3]), part[0] == "press" ? "" : part[3]);
        const auto last = yard.ears();
        if (part[0] == "power") yard.set({0, 0, 1}, "air"), h.tick();
        else {
            if (part[0] == "tread") h.command("kill @e[type=armor_stand]");
            for (int i = 0; i < 60; ++i) h.tick();
        }
        expect(name + ", last, bystander", sounds(yard.bob, last.bob, part[4]), part[4]);
        expect(name + ", last, player", sounds(h.id, last.alice, part[4]), part[4]);
    }
    require(compared > 0, "sounds to compare");
    require(!wrong, std::format("{} of {} sounds of blocks differ{}", wrong, compared, report));
}
CIRCUIT_TEST("blocks sound as on the official 1.21.4 server") { hear("1.21.4"); }
CIRCUIT_TEST("blocks sound as on the official 1.21.8 server") { hear("1.21.8"); }

// Two players act in one tick: the one puts obsidian where grass stands, the
// other strikes the grass. The blow was not for the obsidian.
void strike_after_placing(const char* release) {
    if (!official_jar(std::string_view(release) == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4")) return;
    Yard yard(release);
    auto& h = *yard.h;
    h.command("gamemode survival Alice");
    h.command("gamemode survival Bob");
    h.command("clear Alice");
    for (const auto* item : {"obsidian", "torch"}) {
        yard.empty();
        yard.set({0, -1, 0}, "grass_block");
        yard.set({}, "short_grass");
        h.command(std::string("item replace entity Alice hotbar.0 with ") + item);
        for (int i = 0; i < 5; ++i) h.tick();
        h.input(h.play("use_item_on").varint(0).position({target.x, target.y, target.z}).varint(1)
                    .f32(.5f).f32(.5f).f32(.5f).boolean(false).boolean(false).varint(++yard.sequence).take());
        h.network.receive(yard.bob, h.play("player_action").varint(0).position({target.x, target.y, target.z}).u8(1).varint(1).take());
        h.tick();
        const auto now = h.engine->block(level, target).value();
        // A torch goes at one blow, as grass does.
        const auto want = item == std::string("obsidian") ? blocks::obsidian() : blocks::air();
        require(now == want, std::format("{} was put down, now {}", item, scenes::notation_of(now)));
    }
}
CIRCUIT_TEST("a block put down is not mined by a blow meant for the grass before it (1.21.4)") { strike_after_placing("1.21.4"); }
CIRCUIT_TEST("a block put down is not mined by a blow meant for the grass before it (1.21.8)") { strike_after_placing("1.21.8"); }

CIRCUIT_TEST("clicks on blocks do what they do on the official 1.21.4 server") { compare("1.21.4"); }
CIRCUIT_TEST("clicks on blocks do what they do on the official 1.21.8 server") { compare("1.21.8"); }
} // namespace
} // namespace circuit::test::avatar
