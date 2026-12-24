// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/actor_action.hpp>
#include <deque>
#include "block_interpreter.hpp"
#include "command_data.hpp"
#include "item_predicate.hpp"
#include "item_text.hpp"
#include "../view/title.hpp"
#include "../view/message_text.hpp"
#include "wire.hpp"
#include "world_codec.hpp"
#include "../view/data_command.hpp"
#include "../view/storage_draft.hpp"
#include <memory>
#include "server_data.hpp"
#include <circuit/contracts/uuid_text.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/runtime/engine.hpp>
#include <algorithm>
#include <charconv>
#include <format>
#include <stdexcept>

namespace circuit::server {
namespace {
using namespace contracts;
using runtime::BlockSource;
using gameplay::command_cell::Reply;
using protocol::nbt::Tag;

// The ordinary command source reads a published Engine. During a
// scheduled root that snapshot would be stale. Supply live reads only,
// bounded by the active level and the already loaded columns.
class ScheduledReads final : public runtime::Engine {
    gameplay::RuleContext& ctx;
    [[noreturn]] static void invalid() { throw std::logic_error("non-query operation during block command"); }
public:
    explicit ScheduledReads(gameplay::RuleContext& source) : ctx(source) {}
    void advance(const std::vector<Command>&) override { invalid(); }
    Tick time() const override { return ctx.now(); }
    const std::vector<TraceRecord>& trace() const override { invalid(); }
    gameplay::WorldDump dump() const override { invalid(); }
    runtime::Globals globals() const override { invalid(); }
    const gameplay::MapData* map(std::int32_t id) const override { return ctx.peek_map(id); }
    const runtime::ChangeFeed& changes() const override { invalid(); }
    const std::vector<TraceRecord>& events() const override { invalid(); }
    const runtime::PersistenceChanges& persistence() const override { invalid(); }
    const std::vector<ChunkKey>& light_candidates() const override { invalid(); }
    std::optional<runtime::ColumnSnapshot> column(ChunkKey) const override { return {}; }
    std::optional<gameplay::Motion> piston_motion_at_start(DimensionId, BlockPos) const override { return {}; }

    Result<gameplay::BlockState> block(DimensionId level, BlockPos pos) const override {
        if (level != ctx.dimension() || !ctx.chunk_generation(chunk_of(pos))) return std::unexpected(ErrorCode::unloaded_chunk);
        if (!gameplay::in_world(ctx.world(), pos)) return std::unexpected(ErrorCode::out_of_bounds);
        return ctx.block(pos);
    }
    std::string_view biome_at(DimensionId level, BlockPos pos) const override {
        return level == ctx.dimension() ? ctx.biome_at(pos) : std::string_view{};
    }
    Result<std::optional<gameplay::BlockEntity>> block_entity(DimensionId level, BlockPos pos) const override {
        if (auto ok = block(level, pos); !ok) return std::unexpected(ok.error());
        if (auto* be = ctx.peek_block_entity(pos)) return std::optional{*be};
        return std::optional<gameplay::BlockEntity>{};
    }
    std::optional<gameplay::PlayerInventory> player(PlayerKey key) const override {
        if (auto* inv = ctx.peek_player(key)) return *inv;
        return {};
    }
    std::optional<gameplay::Entity> entity(DimensionId level, EntityId id) const override {
        const gameplay::CommandActorLevel scope(ctx, level);
        if (auto* actor = ctx.peek_entity(id)) return *actor;
        return {};
    }
    std::pair<std::uint8_t, std::uint8_t> light(DimensionId level, BlockPos pos) const override {
        if (!block(level, pos)) return {};
        return {ctx.sky_light(pos), ctx.block_light(pos)};
    }
    bool visit_loaded_entities(DimensionId level, const std::function<void(const gameplay::Entity&)>& visit) const override {
        const gameplay::CommandActorLevel scope(ctx, level);
        const auto ids = ctx.entities_in_cells({-world_border, -4096, -world_border}, {world_border, 4095, world_border});
        for (const auto id : ids) if (auto* actor = ctx.peek_entity(id)) visit(*actor);
        return true;
    }
};

struct Roster {
    std::deque<std::string> names;
    std::vector<CommandPlayer> players;
    explicit Roster(gameplay::RuleContext& ctx) {
        for (const auto level : level_order) {
            const gameplay::CommandActorLevel scope(ctx, level);
            add(ctx);
        }
    }
    void add(gameplay::RuleContext& ctx) {
        const auto present = ctx.presences();
        players.reserve(players.size() + present.size());
        for (const auto& p : present) {
            const auto* inv = ctx.peek_player(p.player);
            if (!inv || !inv->avatar) continue;
            const auto& v = *inv->avatar;
            const auto& name = names.emplace_back(inv->profile.command_name.empty()
                ? uuid_text(p.player.hi, p.player.lo) : inv->profile.command_name);
            auto& player = players.emplace_back(p.player, name, v.position, v.game_mode);
            player.dimension = ctx.dimension();
            player.adventure = true;
            player.yaw = v.yaw;
            player.pitch = v.pitch;
            player.pose = ctx.player_pose(p.player);
            player.xp_level = inv->xp_level;
        }
    }
};

Reply reply(const BlockSource& source, const CommandMemory& memory, int success, std::string_view message) {
    Reply out{success};
    if (memory.track && !message.empty()) {
        // Never read the host's wall clock as part of the simulation.
        // Output is a versioned text component in the command memory.
        const auto body = source.world.bundle().protocol == 769
            ? std::format("\"{}\"", message) : std::string(message);
        out.output = command_text(Tag::string(body));
    }
    return out;
}

Tag author(const CommandMemory& memory, bool modern) {
    if (!memory.name.empty()) {
        protocol::Reader r(memory.name.bytes());
        auto name = protocol::nbt::read_network(r);
        if (name && !r.remaining()) {
            if (modern) return std::move(*name);
            if (const auto json = auth::Json::parse(name->text())) return item_metadata::display_text(*json, 769);
        }
    }
    return Tag::string("@");
}

} // namespace

std::optional<std::int32_t> prepare_message(const CommandSource& source, const ScoreSource& context,
                                             const std::optional<EntityTarget>& entity,
                                             std::string_view command, runtime::BlockEffects& effects) {
    const auto words = command_words(command);
    if (words.empty() || !source.message_wire) return {};
    const auto& wire = source.message_wire();
    using Kind = Wire::CommandChat;
    const auto root = words.front();
    const bool broadcast = root == "say" || root == "me";
    const bool whisper = root == "tell" || root == "msg" || root == "w";
    if (!broadcast && !whisper && root != "tellraw" && root != "title") return {};
    const bool modern = source.bundle.protocol == 772;
    const auto offset = broadcast ? 1u : 2u;
    if (words.size() <= offset) return {};
    const auto cursor = static_cast<std::size_t>(words[offset].data() - command.data());
    const auto payload = command.substr(cursor);
    runtime::BlockMessage effect;
    effect.broadcast = broadcast;
    const auto targets = [&](std::string_view token) {
        if (!token.starts_with('@')) {
            std::vector<std::string_view> names;
            if (const auto* named = command_player_named(token, context.online)) names.push_back(named->name);
            return names;
        }
        return select_player_names(token, context.player, context.online, true, context.allow_position, context.origin,
                                   context.scores, context.dimension);
    };
    const auto display = [&](const CommandPlayer& player) {
        return view::command_feedback::display_player({player.key.hi, player.key.lo}, std::string(player.name), modern);
    };
    const auto actor = std::ranges::find(context.online, context.player, &CommandPlayer::name);
    std::vector<const CommandPlayer*> recipients;
    if (!broadcast) {
        for (const auto name : targets(words[1])) {
            const auto target = std::ranges::find(context.online, name, &CommandPlayer::name);
            if (target == context.online.end()) continue;
            effect.audience.push_back(target->key);
            recipients.push_back(&*target);
        }
        if (effect.audience.empty()) return 0;
    }
    const auto count = broadcast ? 1 : static_cast<std::int32_t>(effect.audience.size());
    if (root == "tellraw") {
        const auto component = view::command_component(payload, cursor, modern);
        if (!component) return {};
        effect.packet = wire.system_chat(*component);
    } else if (root == "title") {
        auto title = view::title_update(wire, payload, cursor);
        if (!title) return {};
        effect.packet = std::move(*title);
    } else {
        auto name = actor != context.online.end() ? display(*actor)
            : source.message_author ? author(*source.message_author, modern) : Tag::string("Server");
        if (entity) {
            const auto& ref = *entity;
            const auto mob = source.engine.entity(ref.dimension, ref.id);
            if (!mob || mob->uuid != ref.uuid) return {};
            auto kind = command_entity_type(*mob, source.bundle.protocol);
            if (!kind.starts_with("minecraft:")) return {};
            name = view::command_feedback::entity_name({ref.uuid.high, ref.uuid.low}, kind.substr(10), modern);
        }
        std::string text;
        std::size_t consumed{};
        for (const auto word : std::span(words).subspan(offset)) {
            if (!word.starts_with('@') || !valid_player_selector(word, true)) continue;
            const auto start = static_cast<std::size_t>(word.data() - payload.data());
            text.append(payload.substr(consumed, start - consumed));
            consumed = start + word.size();
            bool first = true;
            for (const auto player : targets(word)) {
                if (!first) text.append(", ");
                text.append(player);
                first = false;
                if (text.size() > 65535) return {};
            }
        }
        text.append(payload.substr(consumed));
        if (protocol::nbt::to_modified_utf8(text).size() > 65535) return {};
        const auto body = Tag::string(std::move(text));
        const auto kind = whisper ? Kind::incoming : root == "say" ? Kind::announce : Kind::action;
        effect.packet = wire.command_chat(kind, body, name);
        effect.minimal = wire.system_chat(view::message_text::minimal(kind, body, name, nullptr));
        if (whisper && actor != context.online.end()) {
            runtime::BlockEffects staged;
            for (const auto* target : recipients) {
                auto label = display(*target);
                runtime::BlockMessage echo;
                echo.audience.push_back(actor->key);
                echo.packet = wire.command_chat(Kind::outgoing, body, name, &label);
                echo.minimal = wire.system_chat(view::message_text::minimal(Kind::outgoing, body, name, &label));
                if (!staged.send(std::move(echo))) return {};
            }
            if (!staged.send(std::move(effect))) return {};
            if (!effects.append_messages(std::move(staged))) return {};
            return count;
        }
    }
    if (!effects.send(std::move(effect))) return {};
    return count;
}

namespace {
// Lazy, per engine. Queries never prepare the block palette or
// materialize a copy of command storage unless the command reads it.
struct Codecs {
    std::optional<Wire> wire;
    std::optional<BlockPalette> palette;
};

Reply invoke(const ServerData& data, BlockSource& source, const CommandMemory& memory, Codecs& codecs) {
    std::string_view command = memory.command;
    if (command.starts_with('/')) command.remove_prefix(1);
    if (command.starts_with("minecraft:")) command.remove_prefix(10);
    const auto words = command_words(command);
    if (words.empty()) return {};
    auto& world = source.world;
    ScheduledReads engine(world);
    CommandQueue queue;
    const Roster roster(world);
    const auto pos = source.pos;
    CommandSource caller{pos, world.bundle(), data.fingerprint(), source.rules, engine, source.day_time,
                         queue.next_admission(), false, world.dimension(), &source.scores, {true, {}, roster.players}};
    caller.block_source = true;
    caller.settings = caller.allow_default_mode = true;
    caller.force_game_mode = world.force_game_mode();
    caller.allow_spawnpoint = caller.allow_experience = true;
    caller.allow_transport = true;
    caller.world_spawn_column = world.world_spawn_column();
    caller.allow_modes = caller.allow_effects = caller.allow_kill = true;
    caller.difficulty = world.difficulty();
    caller.sender.origin = Vec3{pos.x + .5, pos.y + .5, pos.z + .5};
    caller.sender.dimension = world.dimension();
    if (source.vehicle.value) {
        const auto* cart = world.peek_entity(source.vehicle);
        if (!cart || cart->kind != gameplay::EntityKind::minecart ||
            cart->minecart().load.type() != gameplay::CartType::command) return {};
        caller.vehicle = EntityTarget{world.dimension(), source.vehicle, cart->uuid};
        caller.vehicle_yaw = cart->minecart().yaw;
        caller.sender.origin = cart->position;
    }
    caller.packs = data.packs ? &*data.packs : nullptr;
    caller.components = &data.components;
    caller.inventory_data = world.data();
    using Field = CommandSource::DataField;
    const bool modern = world.bundle().protocol == 772;
    const auto& tables = *protocol::ContentTables::for_protocol(world.bundle().protocol);
    const auto wire = [&]() -> const Wire& {
        if (!codecs.wire) codecs.wire.emplace(world.bundle().protocol, data.components);
        return *codecs.wire;
    };
    if (command.contains("summon") || command.contains("function") || command.contains("give") ||
        command.contains("clear") || command.contains("item") || command.contains("loot"))
        caller.summon_wire = &wire();
    caller.message_wire = wire;
    caller.message_author = &memory;
    caller.inventory_access = {true, true, true, true, true, true};
    caller.open_inventory = [&](PlayerKey key, gameplay::PlayerInventory& result) {
        const auto* inventory = world.peek_player(key);
        if (!inventory || !world.presence_of(key)) return false;
        result = *inventory;
        return true;
    };
    caller.read_block = [&](const gameplay::BlockEntity& box, BlockPos p, std::string_view key) -> Field {
        auto root = view::block_data_source(box, p, tables, wire());
        if (!root) return {};
        const bool loot_field = (gameplay::is_container(box.kind) || box.pot_sherds) &&
            (key == "LootTable" || key == "LootTableSeed" || (box.loot && key == "Items"));
        if (!key.empty() && !root->find(key) && !box.program && key != "components" && !loot_field) return {};
        return root;
    };
    caller.read_player = [&](PlayerKey key, std::string_view field) -> Field {
        const auto* inv = world.peek_player(key);
        if (!inv || !inv->avatar || !world.presence_of(key)) return {};
        return view::player_data_source(*inv, inv->avatar->held, true, field, tables, wire());
    };
    caller.read_entity = [&](const gameplay::Entity& actor, std::string_view field) -> Field {
        const auto* mapping = evidence::ContentMapping::for_game_version(world.bundle().schema.content_release);
        if (!mapping) return {};
        if (!codecs.palette) codecs.palette.emplace(tables, *mapping);
        return view::entity_data_source(actor, field, world.bundle(), tables, wire(), *codecs.palette);
    };
    caller.inspect = [&](PlayerKey player, const ItemSlots& slots, const ItemMatcher& match) -> std::optional<int> {
        const auto* inv = world.peek_player(player);
        if (!inv || !inv->avatar || inv->drag_stage || inv->viewing) return {};
        return slots.count(*inv, inv->avatar->held, match);
    };
    view::StorageView documents;
    std::optional<view::StorageDraft> draft;
    const auto edits = [&]() -> view::StorageDraft& {
        if (!draft) {
            if (!documents.restore(source.storage.image())) throw std::logic_error("invalid live storage");
            draft.emplace(documents, modern, 0);
        }
        return *draft;
    };
    caller.answer_data = [](const DataAnswer&) { return true; };
    caller.answer_structure = [](const StructureAnswer&) { return true; };
    caller.read_storage = [&](std::string_view id) { return edits().read(id); };
    caller.store_numeric = [&](std::string_view id, std::string_view path, Tag value, std::uint64_t admission) {
        return edits().assign(id, path, std::move(value), admission);
    };
    caller.modify_storage = [&](const storage_syntax::Instruction& op, Field field, std::uint64_t admission, bool)
        -> CommandSource::StorageAttempt {
        auto result = view::storage::evaluate(op, modern, edits().values(), std::move(field));
        if (!result && result.error().reason.type() == protocol::nbt::TagType::string)
            return std::unexpected("Unsupported storage operation.");
        CommandSource::StorageOutcome answer;
        if (result) {
            answer.count = result->modified;
            auto write = edits().record(*result, admission);
            if (!write) return std::unexpected(std::move(write.error()));
            answer.write = std::move(*write);
        }
        return answer;
    };
    auto planned = data.functions.execute(command, caller, queue);
    if (!planned) return reply(source, memory, 0, "Unknown or incomplete command");
    // Validate the complete audience and budget before publishing any
    // writes. Messages retain execution order, even under nested forks.
    if (!source.effects.append_messages(std::move(planned->notifications)))
        return reply(source, memory, 0, "Too many messages");
    const auto writes = queue.drain();
    std::size_t applied{};
    auto successes = static_cast<std::int32_t>(planned->block_tests);
    const auto apply_until = [&](std::size_t end) {
        bool changed{};
        while (applied < end) changed |= source.apply(writes.at(applied++)).success;
        return changed;
    };
    for (const auto& branch : planned->block_branches) {
        const auto changed = apply_until(branch.admissions);
        successes += branch.success.value_or(changed);
    }
    apply_until(writes.size());
    if (planned->silent_return) return Reply{successes};
    return reply(source, memory, successes, successes ? "Command completed" : "Command failed");
}
} // namespace

runtime::BlockInterpreter command_interpreter(const ServerData& data) {
    return [&data, codecs = Codecs{}](BlockSource& source, const CommandMemory& memory) mutable {
        return invoke(data, source, memory, codecs);
    };
}
} // namespace circuit::server
