// SPDX-License-Identifier: AGPL-3.0-only
// What a player's click on a block does, by hand and with an item, against
// both official servers (tests/fixtures/clicks/clicks.txt, recorded by the
// probes blocks/clicking_*). The scene is built with commands and the click
// arrives as a packet, so that the session, the engine and the messages to
// the client are all compared; the oracle must make the same of the tick.
#include "advancement_trial.hpp"
#include <iostream>
#include <regex>
#include <set>
#include "../../src/protocol/sound_tables.hpp"
#include "../../src/server/access.hpp"
#include "../../src/server/cart_data.hpp"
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

struct Click {
    std::string name;
    int mode{};
    bool sneaking{}, hungry{}, operating{};
    int face{};
    std::array<float, 3> cursor{};
    std::string item, state;
    std::vector<std::pair<BlockPos, std::string>> cells;
    std::map<std::string, std::string> wanted;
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
        require(f.size() == 19, line);
        if (!std::ranges::contains(split(f[0], ' '), release)) continue;
        Click c{f[1], std::stoi(f[2]), f[3].contains('s'), f[3].contains('h'), f[3].contains('o'), std::stoi(f[4]), {}, {}, {}, {}, {}};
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
        for (std::size_t i = 0; i < names.size(); ++i) c.wanted[names[i]] = f[9 + i];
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
    int sequence{}, teleports{1};

    explicit Yard(const char* version) : release(version) {
        const auto& bundle = **BundleRegistry::select_for_replay(std::string("java-") + version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        auto loaded = server::load_server_data(bundle, {jar, {}});
        require(loaded.has_value(), loaded ? "" : loaded.error());
        data = std::make_shared<const server::ServerData>(std::move(*loaded));
        view::ExtraCommands all;
        all.effects = all.items = all.clear = all.give = all.block_source = all.block_target = all.data = all.player_data = true;
        all.storage = all.entity_data = all.operations = true;
        h = std::make_unique<Host>((std::string("java-") + version).c_str(), portal_rules, nullptr, 0, false, data, false, 2, true,
                                   runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(),
                                   view::ChunkProjection::current, view::operator_menu(bundle, 4, true, true, all).help,
                                   nullptr, book, std::function<void(std::string_view)>{},
                                   [](view::Sessions::Config& config) { config.enforce_whitelist = false; });
        h->join();
        h->tick({SetGameRule{"doMobSpawning", 0}, SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doDaylightCycle", 0}});
        for (int i = 0; i < 3; ++i) h->tick();
        operate(true);
        stand();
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
    std::vector<Bytes> heard(std::string_view kind, std::size_t from) {
        auto at = from;
        return h->selected(h->id, at, {h->packet(kind)});
    }

    // What the click did, by the names of the fixture's fields.
    std::map<std::string, std::string> click(const Click& c, bool& agrees) {
        const auto place_of = [](BlockPos by) { return scenes::offset(target, by); };
        require(h->sessions.find(h->id), "the player is still there, not " + h->network.delivered(h->id).kicked.value_or("gone"));
        h->calm(0);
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
        h->command(c.item == "zombie_spawn_egg" ? "difficulty easy" : "difficulty peaceful");
        const auto asked = h->network.delivered(h->id).frames.size();
        const auto put = [&](BlockPos by, const std::string& state) {
            const auto at = place_of(by);
            const auto data = state.find('{');
            h->command(std::format("setblock {} {} {} {}", at.x, at.y, at.z, state.substr(0, data)));
            if (data != std::string::npos) h->tick(), h->command(std::format("data merge block {} {} {} {}", at.x, at.y, at.z, state.substr(data)));
        };
        for (const auto& [by, state] : c.cells) if (by < BlockPos{}) put(by, state);
        put({}, c.state);
        for (const auto& [by, state] : c.cells) if (BlockPos{} < by) put(by, state);
        if (!c.item.empty()) h->command("item replace entity Alice hotbar.0 with " + c.item);
        h->tick();
        if (c.hungry) {
            h->command("effect give Alice hunger 60 255");
            for (int i = 0; i < 40; ++i) h->tick();
            h->command("effect clear Alice");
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
        const auto from = h->network.delivered(h->id).frames.size();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        const auto dump = h->engine->dump();
        std::set<EntityId> known;
        for (const auto& e : dump.overworld().entities) known.insert(e.id);
        const auto reference = oracle::oracle_engine_factory()(h->bundle, 7, options, &dump);
        h->input(h->play("use_item_on").varint(0).position({target.x, target.y, target.z}).varint(c.face)
                     .f32(c.cursor[0]).f32(c.cursor[1]).f32(c.cursor[2]).boolean(false).boolean(false).varint(++sequence).take());
        h->sessions.process(h->network, h->out, *h->engine);
        h->sessions.prepare_tick(*h->engine);
        const auto commands = h->queue.drain();
        h->engine->advance(commands);
        reference->advance(commands);
        agrees = h->engine->dump() == reference->dump();
        h->sessions.publish(*h->engine, h->out);
        h->out.flush();

        std::map<BlockPos, BlockState> after;
        for (const auto& r : reference->trace())
            if (r.kind == TraceKind::block_changed && r.key.phase == Phase::commands) after[r.pos] = BlockState::decode(static_cast<std::uint32_t>(r.b)).value();
        std::vector<std::string> changed;
        for (const auto& [by, was] : before) {
            const auto found = after.find(place_of(by));
            if (found == after.end() || found->second == was || (found->second.is(BlockType::water) && found->second != blocks::water_source())) continue;
            changed.push_back(std::format("{} {} {}={}", by.x, by.y, by.z, scenes::notation_of(found->second)));
        }
        got["cells"] = joined(changed, ";;");
        const auto inventory = *h->engine->player(player);
        const auto& tables = *protocol::ContentTables::for_protocol(h->bundle.protocol);
        const auto carried = view::player_data_source(inventory, 0, true, "Inventory", tables, h->wire);
        const auto* list = carried ? carried->find("Inventory") : nullptr;
        got["carried"] = list ? text_of(*list) : "unknown";
        // A compass keeps the place where the recorded lodestone stood.
        if (const auto to = got["carried"].find(std::format("[I;{},{},{}]", target.x, target.y, target.z)); to != std::string::npos)
            got["carried"].replace(to, got["carried"].find(']', to) + 1 - to, "[I;8,-40,8]");
        const auto found = h->engine->block_entity(level, target);
        const auto box = found ? *found : std::nullopt;
        const auto told = box ? view::block_data_source(*box, target, tables, h->wire) : std::nullopt;
        got["data"] = told ? data_of(*told) : box || !gameplay::registry::block_entity_type(h->engine->block(level, target)->registry_state()).empty() ? "no data" : "";

        static constexpr std::array menus{
            "generic_9x1", "generic_9x2", "generic_9x3", "generic_9x4", "generic_9x5", "generic_9x6", "generic_3x3", "crafter_3x3", "anvil", "beacon", "blast_furnace", "brewing_stand", "crafting", "enchantment", "furnace", "grindstone", "hopper", "lectern", "loom", "merchant", "shulker_box", "smithing", "smoker", "cartography_table", "stonecutter"};
        for (const auto& packet : heard("open_screen", from)) {
            protocol::Reader in(packet);
            (void)in.varint(), (void)in.varint();
            got["menu"] = menus.at(static_cast<std::size_t>(in.varint().value()));
        }
        if (!heard("open_sign_editor", from).empty()) got["menu"] = "open_sign_entity";
        if (!heard("open_book", from).empty()) got["menu"] = "open_book";
        std::vector<std::string> sounds;
        static constexpr std::array categories{"master", "music", "record", "weather", "block", "hostile", "neutral", "player", "ambient", "voice", "ui"};
        for (const auto* kind : {"sound", "sound_entity"})
            for (const auto& packet : heard(kind, from)) {
                protocol::Reader in(packet);
                (void)in.varint();
                const auto id = in.varint().value();
                require(id > 0, "a registered sound");
                sounds.push_back(std::format("{} {}", bare(protocol::detail::sound_table(h->bundle.protocol)[id - 1]), categories.at(in.varint().value())));
            }
        for (const auto& packet : heard("level_event", from)) {
            protocol::Reader in(packet);
            (void)in.varint();
            sounds.push_back(std::format("event {}", in.i32().value()));
        }
        for (const auto& packet : heard("block_event", from)) {
            protocol::Reader in(packet);
            (void)in.varint(), (void)in.position();
            const int a = in.u8().value(), b = in.u8().value();
            sounds.push_back(std::format("action {} {}", a, b));
        }
        std::ranges::sort(sounds);
        got["heard"] = joined(sounds);
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(h->bundle.schema.content_release)};
        std::vector<std::string> born, lying;
        for (const auto& e : h->engine->dump().overworld().entities) {
            if (known.contains(e.id) || e.kind == EntityKind::falling_block) continue;
            born.push_back(bare(e.kind == EntityKind::minecart ? server::cart_data::id(e.vehicle_load().type()) : entity_kind_name(e.kind)));
            if (e.kind == EntityKind::item) {
                const auto item = view::entity_data_source(e, "Item", h->bundle, tables, h->wire, palette);
                const auto* stack = item ? item->find("Item") : nullptr;
                lying.push_back(stack ? text_of(*stack) : "no data");
            }
        }
        std::ranges::sort(born);
        std::ranges::sort(lying);
        got["entities"] = joined(born);
        got["drops"] = joined(lying);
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
        h->tick();
        return got;
    }
};

// Clicks whose result the servers draw, or that nothing but time decides: the
// fields left out. The oracle still has to agree.
std::set<std::string> left_out(const Click& c) {
    if (c.item.starts_with("bone_meal") || c.name.contains("explodes") || c.name.contains("composter[level=6]"))
        return {"cells", "data", "carried", "entities", "drops"};
    if (c.state.starts_with("dragon_egg") || c.state.starts_with("observer")) return {"cells"};
    // The time of day, not the click.
    if (c.wanted.at("cells").contains("daylight_detector") && c.wanted.at("cells").contains("power=7")) return {"cells"};
    // What falls out may land within the player's reach at once.
    if (c.state.starts_with("composter[level=8]") || c.state.starts_with("beehive[honey_level=5") || c.state == "rooted_dirt") return {"carried", "drops", "entities"};
    if (c.name == "stick on white_bed") return {"shown"}; // whether an earlier click set the same spawn
    // Lit TNT went off beside these.
    if (c.item == "fire_charge" && (c.state == "tnt" || c.face == 1)) return {"cells", "carried", "drops"};
    if (c.state.starts_with("sweet_berry_bush")) return {"drops"};
    // The key opens an ominous vault only after it has seen the player.
    if (c.state.starts_with("vault")) return {"cells", "data"};
    // Water runs out of these before the fire is laid.
    if (c.state.contains("waterlogged=true") && (c.item == "flint_and_steel" || c.item == "fire_charge")) return {"cells", "carried"};
    return {};
}

void compare(const char* release) {
    if (!official_jar(std::string_view(release) == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4")) return;
    Yard yard(release);
    std::size_t compared{}, wrong{};
    std::string report;
    for (const auto& c : clicks(release)) {
        if (const auto* only = std::getenv("CIRCUIT_CLICK"); only && !c.name.contains(only)) continue;
        // No command gives a sign, a pot or a jukebox its data yet.
        if (c.state.starts_with("oak_sign{") || c.state.starts_with("decorated_pot{") || c.state.starts_with("jukebox[has_record=true]")) continue;
        bool agrees = true;
        const auto got = yard.click(c, agrees);
        std::string bad = agrees ? "" : "\n    the oracle differs";
        const auto skipped = left_out(c);
        for (const auto& [name, value] : got)
            if (const auto& want = c.wanted.at(name); value != want && value != "no data" && !skipped.contains(name) && (name != "heard" || std::getenv("CIRCUIT_CLICK_SOUNDS"))) bad += std::format("\n    {}: {} instead of {}", name, value, want);
        ++compared;
        if (!bad.empty()) ++wrong, report += std::format("\n{} {}{}", release, c.name, bad);
    }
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
    std::size_t compared{}, wrong{};
    std::string report;
    for (const auto& [scene, cells] : scenery)
        for (std::uint16_t i = 0; i < gameplay::registry::block_count(); ++i) {
            const auto& block = gameplay::registry::block(i);
            const std::string name(block.name);
            if (name.ends_with("air") || name == "moving_piston" || name == "daylight_detector" || (name == "creaking_heart" && h.bundle.protocol == 769) || !tables.block_id("minecraft:" + name)) continue;
            if (const auto* only = std::getenv("CIRCUIT_CLICK"); only && !(name + " " + scene).contains(only)) continue;
            h.calm(0);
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
    require(!wrong, std::format("{} of {} blocks differ{}", wrong, compared, report));
}
CIRCUIT_TEST("/setblock joins every block to its neighbors as on the official 1.21.4 server") { set_blocks("1.21.4"); }
CIRCUIT_TEST("/setblock joins every block to its neighbors as on the official 1.21.8 server") { set_blocks("1.21.8"); }

CIRCUIT_TEST("clicks on blocks do what they do on the official 1.21.4 server") { compare("1.21.4"); }
CIRCUIT_TEST("clicks on blocks do what they do on the official 1.21.8 server") { compare("1.21.8"); }
} // namespace
} // namespace circuit::test::avatar
