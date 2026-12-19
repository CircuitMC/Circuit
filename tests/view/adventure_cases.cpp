// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"

namespace circuit::test::avatar {
namespace {
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};
constexpr BlockPos target{1, 0, 2}, top{1, 1, 2};

struct Adventure : Host {
    explicit Adventure(const char* version, const WorldDump* state = nullptr, std::uint8_t mode = 2,
                       std::shared_ptr<const server::ServerData> data = {})
        : Host(version, portal_rules, state, mode, false, std::move(data), false, 2, false, engine_under_test()) {
        join();
        tick();
    }

    void hold(ItemStack stack, BlockState base) {
        tick({place(target, base), SetPlayerSlot{player, 36, stack}});
        require(engine->block(level, target) == base && engine->player(player)->slots[36] == stack, "fixture");
        selected({});
    }
    void dig(int status, int sequence) {
        input(play("player_action").varint(status).position({target.x, target.y, target.z}).i8(1).varint(sequence).take());
    }
    void click(int sequence) {
        input(play("use_item_on").varint(0).position({target.x, target.y, target.z}).varint(1).f32(.5f).f32(1).f32(.5f)
                  .boolean(false).boolean(false).varint(sequence).take());
    }
    void use(int sequence) { input(play("use_item").varint(0).varint(sequence).f32(0).f32(45).take()); }
    BlockState registered(std::string_view name) const {
        const auto block = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(registry::block(block).default_state);
    }
    Bytes update(BlockPos at, BlockState state) const {
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};
        return wire.block_update({at.x, at.y, at.z}, palette.wire(state));
    }
    // The single-block predicates observed on the two item stacks
    // originate from a diamond pickaxe on stone and a stone stack on dirt.
    ItemStack permitted(std::uint16_t type, std::uint8_t block) const {
        std::vector<std::byte> value{std::byte{1}, std::byte{1}, std::byte{2}, std::byte{block}, std::byte{}, std::byte{}};
        if (bundle.protocol == 769) value.push_back(std::byte{1});
        else value.resize(8);
        ItemStack stack = type == 12 ? ItemStack{items::diamond_pickaxe, 1} : ItemStack{items::stone, 2};
        stack.components = ComponentPatch::make(bundle.protocol, {{type, std::move(value)}}, {}, {});
        return stack;
    }
};

CIRCUIT_TEST("adventure login and saved reentry keep survival abilities and a distinct mode request") {
    for (auto version : versions) {
        for (auto rules : {identity_rules, player_rules}) {
            bool refused{};
            try { Host old(version, rules, nullptr, 2); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "older rules reject initial adventure");
        }
        Adventure h(version);
        require(h.sessions.find(h.id)->profile.game_mode == 2 && h.engine->player(player)->avatar->game_mode == 2,
                "the accepted body and profile both start in adventure");
        require(h.selected({h.packet("player_abilities")}) == std::vector<Bytes>{h.wire.player_abilities(0, .05f, .1f)},
                "no flight, creative or invulnerable flag");
        h.give(36, items::stone);
        h.tick();
        require(h.engine->player(player)->slots[36].empty(), "creative inventory actions stay disabled");
        auto saved = h.engine->dump();
        Adventure restored(version, &saved, 1);
        require(restored.sessions.find(restored.id)->profile.game_mode == 2 &&
                    restored.engine->player(player)->avatar->game_mode == 2, "saved mode takes precedence");
        restored.tick({PlayerMode{player, 0}});
        restored.tick({PlayerMode{player, 2}});
        require(restored.sessions.find(restored.id)->profile.game_mode == 0, "the historic unmarked value is still refused");
        restored.tick({PlayerMode{player, 2, true}});
        require(restored.sessions.find(restored.id)->profile.game_mode == 2, "an explicit adventure command applies");
    }
}

CIRCUIT_TEST("adventure denied mining corrects only the actor on start and acknowledges finish and cancel") {
    for (auto version : versions) {
        Adventure h(version);
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto viewer = peer->id();
        h.network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(viewer, h.play("accept_teleportation").varint(1).take());
        const std::vector kinds{h.packet("block_update"), h.packet("block_changed_ack")};
        std::size_t offset{};
        h.hold({items::diamond_pickaxe, 1}, blocks::stone());
        h.selected(viewer, offset, {});
        h.dig(0, 1);
        h.tick();
        require(h.selected(kinds) == std::vector<Bytes>{h.update(target, blocks::stone()), h.wire.block_changed_ack(1)},
                "one start correction before the receipt");
        for (int sequence : {2, 3}) {
            h.dig(sequence == 2 ? 2 : 1, sequence);
            h.tick();
            require(h.selected(kinds) == std::vector<Bytes>{h.wire.block_changed_ack(sequence)}, "receipt alone");
        }
        for (int i = 0; i < 40; ++i) h.tick();
        require(h.engine->block(level, target) == blocks::stone() && h.engine->player(player)->slots[36].damage == 0 &&
                    h.selected(kinds).empty() && h.selected(viewer, offset, kinds).empty(), "no delayed break or observer traffic");
    }
}

CIRCUIT_TEST("adventure tools observe both block predicates and the selected hand throughout a delayed dig") {
    for (auto version : versions) {
        Adventure h(version);
        const auto pick = h.permitted(12, 1);
        const auto dirt = h.registered("dirt");
        h.hold(pick, blocks::stone());
        h.dig(0, 1);
        h.dig(2, 2);
        h.tick();
        require(h.engine->block(level, target) == blocks::stone(), "dig started but not yet complete");
        h.input(h.play("set_carried_item").i16(1).take());
        for (int i = 0; i < 40; ++i) h.tick();
        require(h.engine->block(level, target) == blocks::stone(), "no permission in the new hand");
        h.input(h.play("set_carried_item").i16(0).take());
        for (int i = 0; i < 10; ++i) h.tick();
        require(h.engine->block(level, target) == blocks::stone(), "a canceled dig cannot resume");
        h.dig(0, 3);
        for (int i = 0; i < 32; ++i) h.tick();
        h.dig(2, 4);
        h.tick();
        require(h.engine->block(level, target) == blocks::air() && h.engine->player(player)->slots[36].damage == 1,
                "a new matching dig breaks stone and charges the actual tool");
        h.hold(pick, dirt);
        h.dig(0, 5);
        h.dig(2, 6);
        for (int i = 0; i < 40; ++i) h.tick();
        require(h.engine->block(level, target) == dirt && h.engine->player(player)->slots[36] == pick,
                "the same tool is denied against a different target");
    }
}

CIRCUIT_TEST("adventure digging resolves the current pack's block tag before accepting the start") {
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {}).value());
        auto game = std::make_shared<GameData>();
        game->block_tag_protocol = bundle.protocol;
        game->block_tags["test:mine"] = {registry::find_block(bundle.game_version, "stone").value()};
        data->game = game;
        Adventure h(version, nullptr, 2, data);
        const std::vector kinds{h.packet("block_update"), h.packet("block_changed_ack")};
        auto equip = [&](std::string_view tag) {
            auto raw = protocol::Writer{}.varint(1).boolean(true).varint(0).string(tag, 32)
                .boolean(false).boolean(false).take();
            if (bundle.protocol == 769) raw.push_back(std::byte{1});
            else raw.resize(raw.size() + 2);
            ItemStack pick{items::diamond_pickaxe, 1};
            pick.components = ComponentPatch::make(bundle.protocol, {{12, std::move(raw)}}, {}, {});
            h.hold(pick, blocks::stone());
        };
        equip("test:unknown");
        h.dig(0, 1);
        h.tick();
        require(h.selected(kinds) == std::vector<Bytes>{h.update(target, blocks::stone()), h.wire.block_changed_ack(1)},
                "a missing tag cannot begin a dig");
        equip("test:mine");
        h.dig(0, 2);
        h.tick();
        require(h.selected(kinds) == std::vector<Bytes>{h.wire.block_changed_ack(2)},
                "matching stone starts without a rejection correction");
    }
}

CIRCUIT_TEST("adventure block use allows switches and menus while placement and tools require permission") {
    for (auto version : versions) {
        Adventure h(version);
        const std::vector kinds{h.packet("block_update"), h.packet("block_changed_ack")};
        const auto dirt = h.registered("dirt");
        const auto rejected = [&](ItemStack item, BlockState at, int sequence) {
            h.hold(item, at);
            h.click(sequence);
            h.tick();
            require(h.selected(kinds) == std::vector<Bytes>{h.update(target, at), h.update(top, blocks::air()),
                        h.wire.block_changed_ack(sequence)}, "both private prediction cells, then the receipt");
            require(h.engine->block(level, target) == at && h.engine->block(level, top) == blocks::air() &&
                        h.engine->player(player)->slots[36] == item, "unchanged blocks, count and wear");
        };
        rejected({items::stone, 5}, blocks::stone(), 1);
        rejected({items::flint_and_steel, 1}, blocks::stone(), 2);
        rejected({items::iron_axe, 1}, h.registered("oak_log"), 3);
        rejected({items::iron_hoe, 1}, dirt, 4);
        rejected(h.permitted(11, 101), dirt, 5); // glass only
        const ItemStack stone{items::stone, 5};
        const auto lever = [](bool on) { return blocks::lever(on, Direction::south, blocks::LeverFace::floor); };
        h.hold(stone, lever(false));
        h.click(6);
        h.tick();
        const auto changed = h.update(target, lever(true));
        require(h.selected(kinds) == std::vector<Bytes>{changed, h.update(top, blocks::air()), changed,
                    h.wire.block_changed_ack(6)} && h.engine->player(player)->slots[36] == stone,
                "a switch changes without using the held block");
        h.hold(h.permitted(11, 9), dirt);
        h.click(7);
        h.tick();
        require(h.engine->block(level, top) == blocks::stone() && h.engine->player(player)->slots[36].count == 1,
                "permission refers to the clicked support");
        h.tick({place(top, blocks::air())});
        h.hold(stone, blocks::barrel(Direction::north));
        h.click(8);
        h.tick();
        require(h.selected({h.packet("open_screen")}).size() == 1 && h.engine->player(player)->slots[36] == stone,
                "barrel interaction takes precedence over placement");
    }
}

CIRCUIT_TEST("adventure uses hunger and consumes the accepted food once") {
    for (auto version : versions) {
        Adventure h(version);
        const auto events = std::vector{h.packet("entity_event")};
        h.hold({items::apple, 1}, blocks::stone());
        h.use(1);
        for (int i = 0; i < 34; ++i) h.tick();
        require(h.engine->player(player)->slots[36].count == 1 && h.selected(events).empty(), "full appetite");
        auto saved = h.engine->dump();
        // Match the normal-difficulty observation. On peaceful the
        // avatar passively recovers a food point every ten living ticks.
        saved.difficulty = 2;
        auto& hungry = *saved.players.at(0).avatar;
        hungry.food = 10;
        hungry.saturation = 0;
        Adventure restored(version, &saved);
        restored.selected({});
        restored.use(2);
        for (int i = 0; i < 34; ++i) restored.tick();
        require(restored.engine->player(player)->slots[36].empty() && restored.engine->player(player)->avatar->food == 14 &&
                    restored.selected(events) == std::vector<Bytes>{restored.wire.entity_event(1, 9)}, "ordinary food after reentry");
        h.hold({items::golden_apple, 2}, blocks::stone());
        h.use(3);
        for (int i = 0; i < 34; ++i) h.tick();
        require(h.engine->player(player)->slots[36].count == 1 &&
                    h.selected(events) == std::vector<Bytes>{h.wire.entity_event(1, 9)}, "always-edible food at full hunger");
    }
}

CIRCUIT_TEST("adventure ignores a flight claim and enforces the normal hover deadline") {
    for (auto version : versions) {
        Adventure h(version);
        h.input(h.play("player_abilities").u8(2).take());
        const auto hover = [&] { h.input(h.play("move_player_pos").f64(.5).f64(5).f64(.5).u8(1).take()); };
        hover();
        h.tick();
        hover();
        for (int i = 0; i < 80; ++i) h.tick();
        require(h.sessions.find(h.id) && !h.network.delivered(h.id).kicked, "still connected after 80 ticks");
        h.tick();
        require(!h.sessions.find(h.id) && h.network.delivered(h.id).kicked == "translate:multiplayer.disconnect.flying",
                "a claimed ability cannot suppress the flight check");
    }
}
} // namespace
} // namespace circuit::test::avatar
