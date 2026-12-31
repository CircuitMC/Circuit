// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../../app/world.hpp"
#include "../../src/view/command_help.hpp"
#include "../support/density_pack.hpp"
#include "avatar_fixture.hpp"
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// A saved world with sessions, driven through the calls of the server's loop:
// an exception that leaves one of them would have stopped the server.
namespace circuit::test::live {
using namespace avatar;
inline constexpr const char* releases[]{"java-1.21.4", "java-1.21.8"};

// In the middle of a column, with every block in reach inside it.
inline constexpr Vec3 middle{8.5, 0., 8.5};

inline const char* jar_of(std::string_view version) {
    return official_jar(version == "java-1.21.4" ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
}

struct Directory {
    std::filesystem::path path;
    Directory() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-live-XXXXXX").string();
        require(::mkdtemp(name.data()), "create world");
        path = name;
    }
    Directory(const Directory&) = delete;
    Directory& operator=(const Directory&) = delete;
    ~Directory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

struct Live {
    Directory dir;
    app::Config config;
    std::shared_ptr<const server::ServerData> data;
    Host packets; // builds packets, its own world is not used
    std::unique_ptr<app::World> world;
    std::unique_ptr<view::Sessions> sessions;
    std::unique_ptr<MemoryNetwork> network;
    std::unique_ptr<MemoryOutbox> out;
    net::ConnId id{};
    std::size_t read{};
    int sequence{};
    std::string console{}; // what the console was told
    bool operators{true};  // whether everyone has the rights of an operator, from the next restart on

protected:
    Live(const char* version, app::Config settings) : config(std::move(settings)), packets(version, portal_rules, nullptr, 1) {
        config.version = version;
        config.world = dir.path;
    }

public:
    Live(const char* version, const char* jar, const DensityPack* pack = nullptr)
        : Live(version, app::parse_config("player-rules=v15\nentity-namespace=6514614b-38ea-4024-b27d-e4754881f540\n"
                                         "seed=41\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=1000\n")) {
        config.omit_pristine_columns = true;
        config.command_blocks = true;
        if (jar) config.packs.vanilla_jar = jar;
        if (pack) config.packs.packs = {pack->root};
        data = app::load_world_data(config);
        open(app::World::Open::play);
        turn({SetGameRule{"randomTickSpeed", 0}});
    }
    void open(app::World::Open mode) {
        world = std::make_unique<app::World>(config, *data, mode);
        view::Sessions::Config options{4, 2, 1, 64, world->next_ticket(), [](const auto&) { return middle; }, 1};
        options.data = data;
        options.template_file = [this](std::string_view name) { return world->template_file(name); };
        const auto menu = view::operator_menu(config.bundle(), 2, true, true, {.recipes = bool(data->recipe_book), .items = true,
            .give = true, .data = true, .player_data = true, .storage = true, .entity_data = true});
        options.allow_local_commands = operators;
        options.command_blocks = true;
        options.command_help = menu.help;
        options.console_reply = [this](std::string_view text) { console += std::string(text) + "\n"; };
        attach(std::move(options));
    }
    void attach(view::Sessions::Config options) {
        sessions = std::make_unique<view::Sessions>(config.bundle(), options, world->commands());
        sessions->restore(world->session_state());
        network = std::make_unique<MemoryNetwork>();
        out = std::make_unique<MemoryOutbox>(*network);
        read = 0;
        id = join(player, "Alice");
    }
    net::ConnId join(PlayerKey key, std::string name) {
        const auto peer = network->connect(config.bundle().protocol);
        network->admit({peer, {protocol::Uuid{key.hi, key.lo}.text(), std::move(name), false, {}}, "en_us", 2, 127, 1});
        network->receive(peer->id(), packets.play("accept_teleportation").varint(1).take());
        turn();
        return peer->id();
    }
    void turn(std::vector<CommandBody> extra = {}) {
        sessions->process(*network, *out, world->read_engine(), {}, view::Sessions::Clock::time_point{});
        for (auto& body : extra) require(world->commands().admit(std::move(body)).has_value(), "admitted");
        sessions->prepare_tick(world->read_engine());
        world->advance();
        sessions->publish(world->read_engine(), *out);
        out->flush();
    }
    // The clock stands still. A turn then runs what the players do and no tick,
    // and tells whether it ran any command.
    void freeze(bool on = true) { sessions->ticking({20, on, 0}, view::Sessions::TickNotice::none, *out); }
    bool frozen_turn() {
        sessions->process(*network, *out, world->read_engine(), {}, view::Sessions::Clock::time_point{});
        sessions->prepare_frozen();
        if (world->can_tick_frozen_players()) sessions->prepare_frozen_players(world->read_engine());
        const auto group = world->apply_frozen(sessions->next_ticket());
        if (group) sessions->commit_prefix(group->admitted, group->receipt);
        sessions->publish(world->read_engine(), *out);
        out->flush();
        return group.has_value();
    }
    void input(Bytes packet) { network->receive(id, std::move(packet)); }
    void command(std::string_view text) { input(packets.play("chat_command").string(text, 32767).take()); }
    bool here() const { return sessions->find(id) && !network->delivered(id).kicked; }
    // Leaves without a save, or after one, and opens the world again.
    void restart(bool save) {
        if (save) world->save(world->next_ticket());
        const auto before = world->read_engine().dump();
        sessions.reset();
        world.reset();
        world = std::make_unique<app::World>(config, *data, app::World::Open::existing);
        const auto after = world->read_engine().dump();
        require(after.levels.size() == before.levels.size() && after.levels[0].block_entities == before.levels[0].block_entities &&
                after.levels[0].entities == before.levels[0].entities && after.players == before.players, "the same world");
        world.reset();
        open(app::World::Open::play);
    }
    // Fills a slot of the hotbar as a creative client does.
    void take(int slot, std::uint16_t kind, std::string_view component, const Bytes& value) {
        const auto type = protocol::ComponentCodec::for_protocol(config.bundle().protocol)->type_id(component).value();
        auto w = packets.play("set_creative_mode_slot");
        w.i16(static_cast<std::int16_t>(slot)).varint(1).varint(packets.item(kind)).varint(1).varint(0).varint(type);
        if (config.bundle().protocol >= 770) w.varint(static_cast<std::int32_t>(value.size()));
        input(w.raw(value).take());
    }
    // Uses the item in the hand on the top of a block.
    void use(BlockPos at) {
        input(packets.play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(1).f32(.5f).f32(1.f).f32(.5f)
                  .boolean(false).boolean(false).varint(++sequence).take());
    }
    ItemStack slot(int n) const { return world->read_engine().player(player)->slots[static_cast<std::size_t>(n)]; }
    // The chat lines so far, for the message of a failed check.
    std::string replies() {
        std::string out;
        std::size_t from{};
        for (const auto& p : selected(id, from, "system_chat"))
            for (const auto b : p) if (const auto c = static_cast<char>(b); c >= ' ' && c <= '~') out += c;
        return out.substr(0, 2000);
    }
    std::vector<Bytes> selected(net::ConnId peer, std::size_t& offset, std::string_view name) {
        std::vector<Bytes> result;
        const auto type = packets.packet(name);
        const auto& frames = network->delivered(peer).frames;
        while (offset < frames.size()) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(network->threshold());
            decoder.feed(frames.at(offset++)).value();
            auto body = decoder.next().value().value();
            if (protocol::open_packet(body)->id == type) result.push_back(std::move(body));
        }
        return result;
    }
};
} // namespace circuit::test::live
