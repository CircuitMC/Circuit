// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/functions.hpp"
#include "../../src/server/registries.hpp"
#include "../../src/server/text_admission.hpp"
#include "live_world.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <chrono>
#include <fstream>
#include <set>
#include <sstream>

// Data that one client puts into the world and that every save, restart and
// other client has to take.
namespace circuit::test {
namespace {
using namespace live;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
constexpr std::size_t mebibyte = 1u << 20;
constexpr BlockPos ground{9, 0, 8}, above{9, 1, 8};

Bytes network_form(const Tag& tag) {
    protocol::Writer w;
    protocol::nbt::write_network(w, tag);
    return w.take();
}

Tag strings(const std::vector<Tag>& parts) {
    auto list = Tag::list(TagType::string);
    for (const auto& part : parts) list.push(part);
    return list;
}

// Letters that do not compress well.
std::string noise(std::size_t length, std::uint64_t seed) {
    constexpr std::string_view letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";
    gameplay::Rng random(seed);
    std::string text(length, ' ');
    for (auto& c : text) c = letters[random.next() >> 58];
    return text;
}

// The network form of `count` banner layers.
Bytes layers(std::int32_t count) {
    protocol::Writer w;
    w.varint(count);
    for (std::int32_t i = 0; i < count; ++i) w.varint(1 + i % 20).varint(i % 16);
    return w.take();
}

std::uint16_t kind(std::string_view name) { return items::by_name("minecraft:" + std::string(name)).value(); }

const BlockEntity* record(const WorldDump& state, BlockPos at) {
    const auto& all = state.levels.at(0).block_entities;
    const auto it = std::ranges::find(all, at, [](const auto& e) { return e.first; });
    return it == all.end() ? nullptr : &it->second;
}

CIRCUIT_TEST("a creative banner with more layers than a banner has is refused and the world still saves and opens") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        s.turn({place(ground, blocks::stone())});
        s.take(36, kind("white_banner"), "banner_patterns", layers(32'700));
        s.turn();
        (void)s.selected(s.id, s.read, "block_update");
        s.use(ground);
        s.turn();
        require(s.here() && s.world->read_engine().block(DimensionId::overworld, above) == blocks::air(), "no such banner is placed");
        require(!s.selected(s.id, s.read, "block_update").empty(), "the client's own guess is corrected");
        s.take(36, kind("white_banner"), "banner_patterns", layers(256));
        s.turn();
        s.use(ground);
        s.turn();
        const auto state = s.world->read_engine().dump();
        require(record(state, above) && !record(state, above)->saved.empty(), "256 layers are kept");
        s.restart(false);
        s.restart(true);
        require(s.here(), "the player returns");
    }
}

CIRCUIT_TEST("a banner record larger than new ones may be opens again and is shown without its data") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        const auto& bundle = s.config.bundle();
        s.take(36, kind("white_banner"), "banner_patterns", layers(1));
        s.turn({place(ground, blocks::stone())});
        s.use(ground);
        s.turn();
        auto state = s.world->read_engine().dump();
        auto& all = state.levels.at(0).block_entities;
        const auto it = std::ranges::find(all, above, [](const auto& e) { return e.first; });
        require(it != all.end() && !it->second.saved.empty(), "a banner has a record");
        // As a save of an earlier build or another program can hold it.
        protocol::Reader reader(it->second.saved.bytes());
        auto saved = protocol::nbt::read_network(reader).value();
        auto bulk = Tag::compound();
        for (int i = 0; i < 30; ++i) bulk.set(std::format("part{}", i), Tag::string(noise(60'000, static_cast<std::uint64_t>(i) + 1)));
        auto components = Tag::compound();
        components.set("minecraft:custom_data", std::move(bulk));
        saved.set("components", std::move(components));
        it->second.saved = Blob(network_form(saved));
        require(it->second.saved.bytes().size() > mebibyte, "a record beyond the limit for new ones");
        const storage::Checkpoint c{std::string(bundle.id), std::string(portal_rules), 7, state, {}};
        const auto decoded = storage::decode_checkpoint(storage::encode_checkpoint(c), {.expected_entity_namespace = state.entity_namespace});
        require(decoded && decoded->state == state, "the checkpoint opens");
        Host h(version, portal_rules, &decoded->state, 1);
        h.join();
        for (int i = 0; i < 3; ++i) h.tick();
        const auto chunks = h.selected({h.packet("level_chunk_with_light")});
        require(!chunks.empty(), "the columns arrive");
        for (const auto& p : chunks) require(p.size() < mebibyte / 4, "without the bulk of the record");
    }
}

CIRCUIT_TEST("many large banners in one column do not keep a second client from entering") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        const bool modern = s.config.bundle().protocol == 772;
        // The item name of 1.21.4 is saved as one string, that of 1.21.8 can
        // be as large as a creative stack.
        const int count = modern ? 4 : 48;
        for (int i = 0; i < count; ++i) {
            const BlockPos floor{5 + i % 7, 0, 5 + i / 7}, top{floor.x, 1, floor.z};
            std::vector<Tag> parts;
            for (int k = 0; k < (modern ? 14 : 1); ++k) parts.push_back(Tag::string(noise(60'000, static_cast<std::uint64_t>(100 * i + k) + 7)));
            auto name = parts.front();
            if (modern) {
                name = Tag::compound();
                name.set("text", Tag::string(""));
                name.set("extra", strings(parts));
            }
            s.take(36, kind("white_banner"), "item_name", network_form(name));
            s.turn({place(floor, blocks::stone())});
            s.use(floor);
            s.turn();
            const auto state = s.world->read_engine().dump();
            const auto* box = record(state, top);
            require(box && box->saved.bytes().size() > 60'000, "the banner and its name are placed");
        }
        s.turn();
        (void)s.selected(s.id, s.read, "block_update");
        const auto peer = s.join({2, 6}, "Bob");
        for (int i = 0; i < 4; ++i) s.turn();
        std::size_t offset{};
        bool found{};
        for (const auto& p : s.selected(peer, offset, "level_chunk_with_light")) {
            require(p.size() < 2 * mebibyte, "a column stays within a frame");
            protocol::Reader r(p);
            (void)r.varint();
            const auto x = r.i32(), z = r.i32();
            found |= x == 0 && z == 0;
        }
        require(found && s.sessions->find(peer) && !s.network->delivered(peer).kicked, "the column with the banners arrives");
    }
}

CIRCUIT_TEST("a damage counter beside other components survives a save and a restart") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        // A zero on an item without wear, and more than the item's limit.
        for (const auto* line : {"give @s stone[damage=0]", "give @s bow[damage=385]", "give @s shulker_box[damage=0]"}) {
            s.command(line);
            for (int i = 0; i < 3; ++i) s.turn();
        }
        s.take(40, items::stone, "damage", protocol::Writer().varint(0).take());
        for (int i = 0; i < 3; ++i) s.turn();
        std::map<std::uint16_t, ItemStack> held;
        const auto inventory = s.world->read_engine().player(player)->slots;
        for (const auto& stack : inventory) if (!stack.empty()) held[stack.item] = stack;
        require(held.size() == 3 && gameplay::items::raw_damage(held.at(items::stone)) == 0 &&
                gameplay::items::raw_damage(held.at(kind("bow"))) == 385 &&
                gameplay::items::raw_damage(inventory[40]) == 0, "the counters are kept as given: " + s.replies());
        s.turn({place(ground, blocks::chest()), InsertItem{ground, 0, held.at(items::stone)}, InsertItem{ground, 1, held.at(kind("bow"))},
                SpawnItem{{9.5, 3, 9.5}, {}, held.at(kind("bow")), 32767}, SpawnItem{{8.5, 3, 9.5}, {}, held.at(items::stone), 32767},
                place({7, 0, 8}, blocks::stone()), SetPlayerSlot{player, 36, held.at(kind("shulker_box"))}});
        s.use({7, 0, 8});
        s.turn();
        const auto state = s.world->read_engine().dump();
        require(record(state, {7, 1, 8}), "the box is placed");
        s.restart(false);
        s.restart(true);
        require(gameplay::items::raw_damage(s.slot(40)) == 0, "and read back");
    }
}

CIRCUIT_TEST("a command block refuses a command beyond an NBT string and the world saves and opens") {
    for (auto version : releases) {
        Live s(version, nullptr);
        CommandQueue queue;
        require(server::enqueue_placement(server::command_words("setblock 9 0 8 command_block"), {}, s.config.bundle(), queue), "a command block");
        s.turn({std::move(queue.drain().front().body)});
        const auto edit = [&](int count) {
            std::string text = "say ";
            for (int i = 0; i < count; ++i) text += "\xE4\xBD\xA0";
            s.input(s.packets.play("set_command_block").position({ground.x, ground.y, ground.z}).string(text, 32767).varint(2).u8(0).take());
            s.turn();
            s.turn();
            require(s.here(), "the player and the world stay");
            const auto state = s.world->read_engine().dump();
            return record(state, ground)->program->command.size();
        };
        // The packet takes 32,767 of these characters, a string of NBT 65,535 bytes.
        require(edit(21'843) == 65'533, "the longest command is kept");
        require(edit(21'844) == 65'533, "one more character is refused");
        s.restart(false);
        s.restart(true);
        require(edit(1) == 7, "and the block can still be edited");
    }
}

struct Observation {
    bool kept{};
    std::string component, name;
    Bytes value;
};
std::vector<Observation> observations(std::int32_t protocol) {
    std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/component_admission/" + std::to_string(protocol) + ".tsv");
    std::vector<Observation> out;
    for (std::string line; std::getline(file, line);) {
        if (line.empty() || line.front() == '#') continue;
        std::istringstream fields(line);
        std::string outcome, hex;
        Observation o;
        std::getline(fields, outcome, '\t');
        std::getline(fields, o.component, '\t');
        std::getline(fields, o.name, '\t');
        std::getline(fields, hex, '\t');
        o.kept = outcome == "kept";
        for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
            o.value.push_back(static_cast<std::byte>(std::stoi(hex.substr(i, 2), nullptr, 16)));
        out.push_back(std::move(o));
    }
    require(out.size() > 300, "recorded components");
    return out;
}

CIRCUIT_TEST("creative names retain the recorded dialog references and plain notices only on 772") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.protocol);
        std::vector<server::RegistryEntries> entries;
        if (bundle.protocol == 772)
            entries.push_back({"minecraft:dialog", {"minecraft:custom_options", "minecraft:quick_actions", "minecraft:server_links"}});
        const auto context = server::component_context(bundle, std::move(entries));
        int checked{};
        for (const auto& o : observations(bundle.protocol)) {
            if (!o.name.starts_with("click dialog")) continue;
            protocol::Reader in(o.value);
            const auto name = protocol::nbt::read_network(in).value();
            const auto admitted = server::admit_text(name, codec, context);
            require(admitted.has_value() == o.kept && (!admitted || *admitted == name), o.name);
            ++checked;
        }
        require(checked == 4, "known and unknown references, valid and invalid inline dialogs");
    }
}

CIRCUIT_TEST("creative dialog clicks survive the input log and a checkpoint without losing the event") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        int slot = hotbar_first;
        for (const auto& o : observations(s.config.bundle().protocol)) {
            if (!o.name.starts_with("click dialog")) continue;
            s.take(slot, items::stone, o.component, o.value);
            s.turn();
            const auto stack = s.slot(slot++);
            require(s.here() && stack.empty() != o.kept, o.name);
            if (!o.kept) continue;
            const auto added = stack.components.added();
            require(added.size() == 1, o.name);
            protocol::Reader actual(added.front().value), expected(o.value);
            const auto name = protocol::nbt::canonical(protocol::nbt::read_network(expected).value());
            require(protocol::nbt::read_network(actual).value() == name, o.name);
        }
        require(slot == hotbar_first + 4, "all recorded dialog clicks");
        s.restart(false);
        s.restart(true);
    }
}

CIRCUIT_TEST("a creative slot takes the text and data that the official servers take") {
    // Refused here only: NBT text in place of a compound, which no client
    // sends, and a lock whose item filter has predicates.
    const std::set<std::string> stricter{"data string", "lock predicates"};
    // Kept here without the part that the official servers refuse: an event
    // that names an unreadable item, and the options of a selector.
    const std::set<std::string> repaired{"hover item bad comps", "hover item bad name", "hover item legacy bad",
        "selector @e[type=zz]", "selector @e[foo=1]", "selector @e[limit=0]", "selector @a[type=pig]", "selector @s[gamemode=zz]",
        "click dialog inline bad"};
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        const auto protocol = s.config.bundle().protocol;
        std::string wrong;
        for (const auto& o : observations(protocol)) {
            protocol::Writer w;
            std::string component = o.component;
            std::uint16_t item = items::stone;
            if (component == "lore") w.varint(1).raw(o.value);
            else if (component == "book") {
                component = "written_book_content";
                item = kind("written_book");
                // Title, author, generation, one page and the resolved flag.
                w.string("t").u8(0).string("a").varint(0).varint(1).raw(o.value).u8(0).u8(0);
            } else w.raw(o.value);
            s.input(s.packets.play("set_creative_mode_slot").i16(36).varint(0).take());
            s.turn();
            s.take(36, item, component, w.take());
            s.turn();
            require(s.here(), "a refused component does not cost the connection: " + o.name);
            const bool kept = !s.slot(36).empty();
            if (kept != o.kept && !(o.kept ? stricter : repaired).contains(o.name))
                wrong += std::format("\n  {} {} is {}", o.component, o.name, kept ? "kept" : "refused");
        }
        require(wrong.empty(), std::format("{}:{}", version, wrong));
    }
}

CIRCUIT_TEST("a stack with text that a client cannot read never reaches another client") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        const auto peer = s.join({2, 6}, "Bob");
        const bool modern = s.config.bundle().protocol == 772;
        // An event below an event: an item in the hover text of an item name.
        auto inner = Tag::compound();
        inner.set("text", Tag::string("x"));
        inner.set("color", Tag::string("RED"));
        auto parts = Tag::compound();
        parts.set("minecraft:custom_name", modern ? inner : Tag::string(R"({"text":"x","color":"RED"})"));
        auto shown = Tag::compound();
        shown.set("id", Tag::string("minecraft:stone"));
        shown.set("components", parts);
        auto hover = modern ? shown : Tag::compound();
        hover.set("action", Tag::string("show_item"));
        if (!modern) hover.set("contents", shown);
        auto name = Tag::compound();
        name.set("text", Tag::string("name"));
        name.set(modern ? "hover_event" : "hoverEvent", hover);
        std::size_t offset{};
        (void)s.selected(peer, offset, "set_equipment");
        s.take(36, items::stone, "custom_name", network_form(name));
        s.turn();
        s.turn();
        for (const auto& p : s.selected(peer, offset, "set_equipment")) {
            const std::string_view bytes(reinterpret_cast<const char*>(p.data()), p.size());
            require(!bytes.contains("RED"), "the observer is not sent the unreadable part");
        }
        require(s.here(), "the sender stays");
    }
}

Bytes enchantment_list(int protocol, std::initializer_list<std::pair<int, int>> tail, int repeats = 0, int id = 0) {
    protocol::Writer w;
    w.varint(repeats + static_cast<int>(tail.size()));
    for (int i = 0; i < repeats; ++i) w.varint(id).varint(1 + i % 3);
    for (const auto& [other, level] : tail) w.varint(other).varint(level);
    if (protocol == 769) w.boolean(true);
    return w.take();
}

CIRCUIT_TEST("an enchantment that a client names many times counts once and an anvil stays quick") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        const auto protocol = s.config.bundle().protocol;
        const auto& codec = *protocol::ComponentCodec::for_protocol(protocol);
        const auto levels = [&](const ItemStack& stack) { return codec.enchantments_of(stack.components, false); };
        using List = std::vector<std::pair<std::uint32_t, std::int32_t>>;
        const auto plate = kind("diamond_chestplate");
        s.take(36, plate, "enchantments", enchantment_list(protocol, {{3, 5}, {4, 1}, {3, 2}}));
        s.turn();
        require(levels(s.slot(36)) == List{{3, 2}, {4, 1}}, "the last level counts");
        require(s.slot(36).components.value_bytes() < 16, "the stack holds each once");
        for (const int slot : {36, 37}) {
            s.take(slot, plate, "enchantments", enchantment_list(protocol, {{3, 2}}, 43'000, 3));
            s.turn();
            require(!s.slot(slot).empty(), "a long list is taken");
        }
        s.turn({place({ground.x, ground.y - 1, ground.z}, blocks::stone()), place(ground, registry_block("anvil"))});
        const auto began = std::chrono::steady_clock::now();
        s.turn({ContainerClick{player, ground, 30, 0, 1, false, {}, {}}});
        s.turn({ContainerClick{player, ground, 31, 0, 1, false, {}, {}}});
        const auto took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        const auto inventory = s.world->read_engine().player(player).value();
        require(!inventory.anvil[0].empty() && !inventory.anvil[1].empty(), "both plates lie in the anvil");
        require(levels(inventory.anvil[2]) == List{{3, 3}}, "two plates of level 2 make level 3");
        require(took < 5, std::format("the anvil took {:.1f} s", took));
    }
}

CIRCUIT_TEST("the longest cooldown group a client may name starts its timer") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        for (const int size : {32'757, 32'758, 32'767, 32'768}) {
            Live s(version, jar);
            protocol::Writer w;
            w.f32(1).boolean(true).varint(size).raw(protocol::as_bytes(std::string(static_cast<std::size_t>(size), 'a')));
            s.take(36, kind("snowball"), "use_cooldown", w.take());
            s.turn();
            require(s.slot(36).empty() == (size > 32'767), "the official servers take up to 32,767 characters");
            if (size > 32'767) continue;
            s.input(s.packets.play("set_carried_item").i16(0).take());
            std::size_t from{};
            s.selected(s.id, from, "cooldown");
            s.input(s.packets.play("use_item").varint(0).varint(++s.sequence).f32(0).f32(-90).take());
            s.turn();
            s.turn();
            require(s.here(), "the player and the world stay");
            const auto timers = s.selected(s.id, from, "cooldown");
            require(timers.size() == 1, "one timer");
            protocol::Reader in(timers[0]);
            (void)in.varint();
            const auto group = in.string().value();
            require(group.size() <= 32'767 && group.ends_with(std::string(static_cast<std::size_t>(size), 'a')), "the group is named");
            s.restart(false);
            s.restart(true);
        }
    }
}

// The components of a filled map: its number and `count` marks of its own.
Bytes marked_map(const Live& s, int slot, int first, int count) {
    const auto& codec = *protocol::ComponentCodec::for_protocol(s.config.bundle().protocol);
    auto marks = Tag::compound();
    for (int i = first; i < first + count; ++i) {
        auto mark = Tag::compound();
        mark.set("type", Tag::string("minecraft:red_marker"));
        mark.set("x", Tag::double_(8));
        mark.set("z", Tag::double_(8));
        mark.set("rotation", Tag::float_(0));
        marks.set("m" + std::to_string(i), std::move(mark));
    }
    auto w = s.packets.play("set_creative_mode_slot");
    w.i16(static_cast<std::int16_t>(slot)).varint(1).varint(s.packets.item(items::filled_map)).varint(2).varint(0);
    const auto part = [&](std::string_view name, const Bytes& value) {
        w.varint(codec.type_id(name).value());
        if (codec.protocol() >= 770) w.varint(static_cast<std::int32_t>(value.size()));
        w.raw(value);
    };
    part("map_id", protocol::Writer().varint(0).take());
    part("map_decorations", network_form(marks));
    return w.take();
}

CIRCUIT_TEST("marks that clients put on map items stay within a limit for the map") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        s.turn({SetPlayerSlot{player, 36, {items::map, 1}}});
        s.input(s.packets.play("set_carried_item").i16(0).take());
        s.input(s.packets.play("use_item").varint(0).varint(++s.sequence).f32(0).f32(-90).take());
        s.turn();
        s.turn();
        require(s.world->read_engine().map(0), "a map: " + s.replies());
        std::size_t from{};
        std::int32_t most = 0;
        for (int i = 0; i < 6; ++i) {
            s.input(marked_map(s, 37 + i % 3, i * 1000, 1000));
            s.turn();
            require(!s.slot(37 + i % 3).empty(), "the item is taken");
            s.turn();
            for (const auto& p : s.selected(s.id, from, "map_item_data")) {
                protocol::Reader in(p);
                (void)in.varint();
                (void)in.varint();
                (void)in.raw(2);
                if (in.boolean().value()) most = std::max(most, in.varint().value());
            }
            require(i != 0 || most >= 1000, "marks of an ordinary amount are shown");
        }
        require(most <= 4200, "marks on one map: " + std::to_string(most));
    }
}

CIRCUIT_TEST("one player keeps a bounded number of cooldown timers") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        s.input(s.packets.play("set_carried_item").i16(0).take());
        std::size_t from{};
        s.selected(s.id, from, "cooldown");
        std::size_t timers = 0;
        const auto fire = [&](int group) {
            protocol::Writer w;
            w.f32(1000).boolean(true).string("lab:g" + std::to_string(group));
            s.take(36, kind("snowball"), "use_cooldown", w.take());
            s.input(s.packets.play("use_item").varint(0).varint(++s.sequence).f32(0).f32(-90).take());
            s.turn();
            timers += s.selected(s.id, from, "cooldown").size();
        };
        for (int i = 0; i < 10; ++i) fire(i);
        s.turn();
        timers += s.selected(s.id, from, "cooldown").size();
        require(timers == 10, "each group starts its timer, not " + std::to_string(timers));
        for (int i = 10; i < 300; ++i) fire(i);
        s.turn();
        timers += s.selected(s.id, from, "cooldown").size();
        require(timers == 256, "timers of one player: " + std::to_string(timers));
        require(s.here(), "the player stays");
    }
}

CIRCUIT_TEST("a console transfer to a host that is no text is refused") {
    for (auto version : releases) {
        Live s(version, nullptr);
        for (const std::string& host : {std::string("\"\xff\""), std::string("\"a\xc3\""), '"' + std::string(40'000, 'a') + '"'}) {
            s.console.clear();
            s.sessions->console_transfer("transfer " + host + " 25565 Alice", *s.out);
            require(s.console == "Invalid transfer arguments\n", "the console is told: " + s.console.substr(0, 200));
        }
        s.console.clear();
        s.sessions->console_transfer("transfer \"\xc3\xa4.example\" 25565 Alice", *s.out);
        require(s.console.starts_with("Transferring Alice"), "other text is a host: " + s.console);
    }
}
} // namespace
} // namespace circuit::test
