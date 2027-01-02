// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/actor_action.hpp>
#include <deque>
#include "block_interpreter.hpp"
#include "operation_line.hpp"
#include "terrain_noise.hpp"
#include <bit>
#include "../view/command_error.hpp"
#include "../view/inventory_line.hpp"
#include "../view/operation_feedback.hpp"
#include "../gameplay/editor_tick.hpp"
#include "entity_data.hpp"
#include "text_component.hpp"
#include "command_data.hpp"
#include "item_predicate.hpp"
#include "item_text.hpp"
#include "../view/title.hpp"
#include "../view/calendar_feedback.hpp"
#include "../view/command_echo.hpp"
#include "../view/command_error.hpp"
#include "../view/command_help.hpp"
#include "../view/command_node.hpp"
#include "../view/operation_feedback.hpp"
#include <circuit/gameplay/placement.hpp>
#include <circuit/protocol/nbt_text.hpp>
#include "../view/message_text.hpp"
#include "../view/named_message.hpp"
#include "../view/seed_reply.hpp"
#include "../view/player_label.hpp"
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
#include <functional>
#include <ranges>
#include <set>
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
    bool early;
    [[noreturn]] static void invalid() { throw std::logic_error("non-query operation during block command"); }
public:
    ScheduledReads(gameplay::RuleContext& source, bool early) : ctx(source), early(early) {}
    void advance(const std::vector<Command>&) override { invalid(); }
    Tick time() const override { return ctx.now() - early; }
    const std::vector<TraceRecord>& trace() const override { invalid(); }
    gameplay::WorldDump dump() const override { invalid(); }
    // What predicates ask for: the sky and the border of this moment.
    runtime::Globals globals() const override {
        const auto sky = ctx.sky();
        runtime::Globals result;
        result.weather.raining = sky.raining;
        result.weather.thundering = sky.thundering;
        result.weather.rain_level = sky.raining ? 1.f : 0.f;
        result.weather.thunder_level = sky.thundering ? 1.f : 0.f;
        result.day_time = sky.day_time;
        result.border = ctx.world_border();
        return result;
    }
    const gameplay::MapData* map(std::int32_t id) const override { return ctx.peek_map(id); }
    std::optional<gameplay::RandomSequence> random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) const override {
        return ctx.preview_random_sequence(id, hash);
    }
    const runtime::ChangeFeed& changes() const override { invalid(); }
    const std::vector<TraceRecord>& events() const override { invalid(); }
    const runtime::PersistenceChanges& persistence() const override { invalid(); }
    const std::vector<ChunkKey>& light_candidates() const override { invalid(); }
    std::optional<runtime::ColumnSnapshot> column(ChunkKey) const override { return {}; }
    std::optional<gameplay::Motion> piston_motion_at_start(DimensionId, BlockPos) const override { return {}; }

    Result<gameplay::BlockState> block(DimensionId level, BlockPos pos) const override {
        const gameplay::CommandActorLevel scope(ctx, level);
        if (!ctx.chunk_generation(chunk_of(pos))) return std::unexpected(ErrorCode::unloaded_chunk);
        if (!gameplay::in_world(ctx.world(), pos)) return std::unexpected(ErrorCode::out_of_bounds);
        return ctx.block(pos);
    }
    std::string_view biome_at(DimensionId level, BlockPos pos) const override {
        const gameplay::CommandActorLevel scope(ctx, level);
        return ctx.biome_at(pos);
    }
    Result<std::optional<gameplay::BlockEntity>> block_entity(DimensionId level, BlockPos pos) const override {
        if (auto ok = block(level, pos); !ok) return std::unexpected(ok.error());
        const gameplay::CommandActorLevel scope(ctx, level);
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
        const gameplay::CommandActorLevel scope(ctx, level);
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

// The player of a command, as operators read them.
Tag speaker(gameplay::RuleContext& world, PlayerKey player) {
    const auto* inventory = world.peek_player(player);
    return Tag::string(inventory && !inventory->profile.command_name.empty() ? inventory->profile.command_name
                                                                             : uuid_text(player.hi, player.lo));
}

// A text component as the JSON that 1.21.4 stores.
std::string component_json(const Tag& value) {
    using protocol::nbt::TagType;
    const auto quoted = [](std::string_view text) {
        std::string out = "\"";
        for (const char c : text) {
            if (c == '"' || c == '\\') (out += '\\') += c;
            else if (static_cast<unsigned char>(c) < 0x20) out += std::format("\\u{:04x}", static_cast<int>(c));
            else out += c;
        }
        return out + '"';
    };
    std::string out;
    switch (value.type()) {
    case TagType::string: return quoted(value.text());
    case TagType::byte_: return value.integer() ? "true" : "false"; // styles only
    case TagType::compound:
        if (value.keys().size() == 1 && value.keys().front().empty()) return component_json(value.items().front());
        // Content comes first, then the parts, then the style with the color last.
        for (const int part : {0, 1, 2, 3, 4})
            for (std::size_t i = 0; i < value.keys().size(); ++i) {
                const auto& key = value.keys()[i];
                if (part != (key == "text" || key == "translate" ? 0 : key == "with" ? 1 : key == "extra" ? 2 : key == "color" ? 4 : 3)) continue;
                out += (out.empty() ? "" : ",") + quoted(key) + ":" + component_json(value.items()[i]);
            }
        return "{" + out + "}";
    case TagType::list:
        for (const auto& item : value.items()) out += (out.empty() ? "" : ",") + component_json(item);
        return "[" + out + "]";
    case TagType::int_array:
        for (const auto item : value.array()) out += (out.empty() ? "" : ",") + std::to_string(item);
        return "[" + out + "]";
    default: return std::to_string(value.integer());
    }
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
                                             std::string_view command, runtime::BlockEffects& effects,
                                             const text::Source* text_source, CommandFailure* failure) {
    const auto words = command_words(command);
    if (words.empty() || !source.message_wire) return {};
    const auto& wire = source.message_wire();
    using Kind = Wire::CommandChat;
    const auto root = words.front();
    const bool broadcast = root == "say" || root == "me";
    const bool whisper = root == "tell" || root == "msg" || root == "w";
    const bool team = root == "teammsg" || root == "tm";
    if (!team && !broadcast && !whisper && root != "tellraw" && root != "title") return {};
    const bool modern = source.bundle.protocol == 772;
    const auto offset = broadcast || team ? 1u : 2u;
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
    if (team) {
        if (!context.scores || !text_source || !text_source->names) return {};
        const auto* group = context.scores->team_for(context.player);
        if (actor == context.online.end() || !group) {
            if (failure) failure->key = "commands.teammsg.failed.noteam";
            return 0;
        }
        const auto& tables = *protocol::ContentTables::for_protocol(source.bundle.protocol);
        auto text = view::expand_message(command, cursor, tables, [&](std::string_view token, const auto&) {
            return text_source->names(token);
        });
        if (!text) {
            if (failure) *failure = std::move(text.error());
            return 0;
        }
        const auto body = text->value_or(Tag::string(std::string(payload)));
        const auto name = view::player_label(context.scores, {actor->key.hi, actor->key.lo}, std::string(actor->name), modern);
        const auto label = view::team_text::label(context.scores->membership(context.player), *group, modern, true);
        runtime::BlockEffects staged;
        const auto send = [&](Kind kind, std::vector<PlayerKey> audience) {
            runtime::BlockMessage line{.audience = std::move(audience)};
            line.packet = wire.command_chat(kind, body, name, &label);
            line.minimal = wire.system_chat(view::message_text::minimal(kind, body, name, &label));
            return staged.send(std::move(line));
        };
        std::vector<PlayerKey> peers;
        for (const auto& player : context.online)
            if (player.key != actor->key && group->members.contains(player.name)) peers.push_back(player.key);
        const auto size = static_cast<std::int32_t>(peers.size() + 1);
        if (!send(Kind::team_outgoing, {actor->key}) ||
            (!peers.empty() && !send(Kind::team_incoming, std::move(peers))) ||
            !effects.append_messages(std::move(staged))) return {};
        return size;
    }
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
    if (root == "tellraw" || root == "title") {
        const auto& tables = *protocol::ContentTables::for_protocol(source.bundle.protocol);
        // A score of the holder "*" reads each receiver's own value.
        const CommandPlayer* viewer = recipients.empty() ? nullptr : recipients.front();
        bool personal{}, unavailable{};
        const view::ResolveText resolve = [&](const Tag& text) -> std::expected<Tag, view::command_feedback::CommandError> {
            personal |= text::personal(text);
            auto view_source = text_source ? *text_source : text::Source{};
            if (view_source.score && viewer)
                view_source.score = [&](std::string_view holder, std::string_view objective) {
                    return text_source->score(holder == "*" ? viewer->name : holder, objective);
                };
            auto shown = text::resolve(text, view_source, tables);
            if (shown) return std::move(*shown);
            if (shown.error().empty()) unavailable = true;
            else if (failure) failure->key = shown.error();
            return std::unexpected(view::command_feedback::CommandError{});
        };
        const auto build = [&]() -> std::optional<protocol::Bytes> {
            if (root == "title") {
                auto title = view::title_update(wire, payload, cursor, &resolve);
                return title ? std::optional(std::move(*title)) : std::nullopt;
            }
            const auto component = view::command_component(payload, cursor, modern, &resolve);
            return component ? std::optional(wire.system_chat(*component)) : std::nullopt;
        };
        auto packet = build();
        if (!packet) {
            if (failure && !failure->key.empty() && !unavailable) return 0;
            return {};
        }
        if (!personal) effect.packet = std::move(*packet);
        else {
            runtime::BlockEffects staged;
            for (const auto* target : recipients) {
                viewer = target;
                packet = build();
                runtime::BlockMessage own;
                own.audience.push_back(target->key);
                if (!packet) return {};
                own.packet = std::move(*packet);
                if (!staged.send(std::move(own))) return {};
            }
            if (!effects.append_messages(std::move(staged))) return {};
            return count;
        }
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
    std::shared_ptr<const view::CommandHelp> help;
    std::set<std::string, std::less<>> roots; // of the commands a block may use
};

// Runs the lines of functions one after the other, so each one sees what the
// ones before it did. The calls under way are data: a function may call itself
// as often as the lines of the chain last.
struct Script;
struct LineResult {
    std::optional<std::pair<bool, std::int32_t>> answer{}; // the line returns
    bool stopped{};                                        // or ends its function without a result
    bool cut{};                                            // at the end of the chain
    std::vector<CommandReport::Call> calls{};              // run before the next line
};
struct Receipt {
    std::shared_ptr<const Suspension> stores;
    bool success{};
    std::int32_t value{};
};
struct Caller {
    bool quiet{};
    const CallFrame* start{}; // instead of the block or the server
    Script* script{}; // whose line this is
    LineResult* result{};
    const Receipt* receipt{}; // store this in place of running the line
};
Reply invoke(const ServerData&, BlockSource&, const CommandMemory&, Codecs&, Caller = {});

struct Script {
    struct Exit {
        bool success{};
        std::int32_t value{};
    };
    using Call = CommandReport::Call;
    // Bounds the memory of calls that wait and of expanded macro lines.
    static constexpr std::size_t max_calls = 131072, max_expanded = std::size_t{1} << 25;

    const ServerData& data;
    BlockSource& source;
    Codecs& codecs;
    const Blob& speaker;
    CommandSource::Chain chain;
    bool cut{}; // by the work of all functions of the tick

    static std::string_view called(std::span<const std::string_view> words) {
        return words.size() == 2 && words[0] == "function" ? words[1] : std::string_view();
    }
    static std::string named(std::string_view id) {
        const bool tag = id.starts_with('#');
        if (tag) id.remove_prefix(1);
        return (tag ? "#" : "") + (id.contains(':') ? std::string(id) : "minecraft:" + std::string(id));
    }

    // `heard` learns what each function of the first call returned.
    std::optional<Exit> run(Call first, const std::function<void(const std::string&, Exit)>& heard = {}) {
        std::vector<Running> stack;
        std::size_t expanded{};
        const auto push = [&](Call call) {
            expanded += size(call);
            stack.push_back({std::move(call)});
        };
        push(std::move(first));
        // The function at the top ends, with or without a result.
        const auto leave = [&](std::optional<Exit> answer) {
            auto& top = stack.back();
            auto& members = top.call.members;
            if (answer && heard && stack.size() == 1) heard(members[top.member].name, *answer);
            ++top.member;
            top.next = top.macro = 0;
            if (!answer) return;
            if (top.call.forwards) {
                // The first result of a tag is the one to forward.
                top.result = answer;
                top.member = members.size();
            } else if (members.size() > 1) {
                const auto sum = std::uint32_t(top.result ? top.result->value : 0) + std::uint32_t(answer->value);
                top.result = Exit{true, std::bit_cast<std::int32_t>(sum)};
            } else top.result = answer;
        };
        while (!stack.empty()) {
            auto& top = stack.back();
            if (top.member == top.call.members.size()) {
                const auto done = std::move(top);
                stack.pop_back();
                expanded -= size(done.call);
                const bool failed = done.call.incomplete && !(done.call.forwards && done.result);
                const auto result = failed ? std::optional(Exit{}) : done.result;
                if (result && done.call.receipt) {
                    const Receipt receipt{done.call.receipt, result->success, result->value};
                    CommandMemory memory;
                    memory.command = "function";
                    memory.name = speaker;
                    memory.track = false;
                    (void)invoke(data, source, memory, codecs, {true, done.call.start ? &*done.call.start : nullptr, this, {}, &receipt});
                }
                if (stack.empty()) return result;
                if (done.call.forwards) leave(failed ? std::nullopt : std::optional(result.value_or(Exit{})));
                continue;
            }
            const auto& body = top.call.members[top.member];
            if (!top.counted) { // also without a line
                if (!chain.left) return {};
                --chain.left;
                top.counted = true;
            }
            if (top.next == body.lines->size()) {
                leave({});
                continue;
            }
            if (!chain.left || stack.size() > max_calls || expanded > max_expanded) return {};
            if (cut = source.work.spent(); cut) return {};
            source.work.take(1);
            const auto* line = &(*body.lines)[top.next];
            if (body.expanded && top.macro < body.expanded->size() && (*body.expanded)[top.macro].first == top.next)
                line = &(*body.expanded)[top.macro++].second;
            ++top.next;
            const auto words = command_words(*line);
            if (words.size() == 2 && words.front() == "return") {
                const auto text = words[1];
                Exit exit;
                if (text != "fail") {
                    exit.success = true;
                    std::from_chars(text.data(), text.data() + text.size(), exit.value);
                }
                leave(exit);
                continue;
            }
            if (const auto id = called(words); !id.empty())
                if (auto members = data.functions.members(named(id)); !members.empty()) {
                    push({.members = std::move(members), .start = top.call.start});
                    continue;
                }
            CommandMemory memory;
            memory.command = *line;
            memory.name = speaker;
            memory.track = false;
            LineResult result;
            const auto before = chain.left;
            chain.free = false;
            (void)invoke(data, source, memory, codecs, {true, top.call.start ? &*top.call.start : nullptr, this, &result});
            // A command that the planner did not reach counts as well.
            if (chain.left == before && !chain.free) --chain.left;
            if (!chain.left && result.cut) return {};
            const bool forwards = !result.calls.empty() && result.calls.front().forwards;
            for (auto& call : result.calls | std::views::reverse) push(std::move(call));
            if (forwards) continue;
            if (result.answer) leave(Exit{result.answer->first, result.answer->second});
            else if (result.stopped) leave({});
        }
        return {};
    }

private:
    struct Running {
        Call call;
        std::size_t member{}, next{}, macro{};
        std::optional<Exit> result{};
        bool counted{};
    };
    static std::size_t size(const Call& call) {
        std::size_t bytes{};
        for (const auto& member : call.members)
            if (member.expanded)
                for (const auto& [line, text] : *member.expanded) bytes += sizeof(std::pair<std::size_t, std::string>) + text.size();
        return bytes;
    }
};

Blob saved_form(const Tag& tag) {
    protocol::Writer out;
    protocol::nbt::write_network(out, tag);
    return Blob(out.take());
}

// A placement of the level's generator, a saved structure or a block with
// contents, with the answer of the official servers.
CommandSource::LiveAnswer live_placement(BlockSource& source, const OperationLine& line, DimensionId level, BlockPos pos) {
    using namespace view::command_feedback;
    using enum OperationLine::Placement::Kind;
    auto& world = source.world;
    const bool modern = world.bundle().protocol == 772;
    const auto refuse = [&](std::string key, std::vector<Tag> args = {}) {
        return CommandSource::LiveAnswer{false, red_line(typed_arguments(std::move(key), std::move(args), modern))};
    };
    const gameplay::CommandActorLevel scope(world, level);
    if (!world.chunk_generation(chunk_of(pos))) return refuse("argument.pos.unloaded");
    if (!gameplay::in_world(world.world(), pos)) return refuse("argument.pos.outofworld");
    if (line.contents) {
        const auto& op = std::get<FillBlocks>(*line.operation);
        const auto state = gameplay::BlockState::decode(op.state);
        const auto* host = world.template_host();
        editor::Template one;
        one.size = {1, 1, 1};
        one.palettes = {{op.state}};
        one.cells = {{.data = 1}};
        one.data = {saved_form(*line.contents)};
        const auto contents = state && host ? host->contents(*state, one.data.front()) : std::nullopt;
        if (!contents)
            return {false, protocol::nbt::colored_text("This block data is not supported here.", "red")};
        if (op.mode == FillBlocks::Mode::keep && !world.block(pos).is_air()) return refuse("commands.setblock.failed");
        // Repeating the same chest placement fails. Compare the saved
        // contents without the creation order or the players viewing it.
        if (op.mode == FillBlocks::Mode::replace && !op.strict && state->is(gameplay::BlockType::chest) &&
            world.block(pos) == *state) {
            if (const auto* current = world.peek_block_entity(pos)) {
                const auto before = host->save(*state, *current);
                if (!before.empty() && before == host->save(*state, *contents)) return refuse("commands.setblock.failed");
            }
        }
        if (op.mode == FillBlocks::Mode::destroy) {
            StoredPlacement clear;
            clear.from = clear.to = pos;
            clear.return_only = true;
            clear.operation = FillBlocks{.first = pos, .last = pos, .mode = FillBlocks::Mode::destroy, .single = true};
            (void)source.apply(Command{0, std::move(clear), level});
        }
        gameplay::editor_cell::build(world, one, {.pose = {pos}, .strict = op.strict, .soaks = false});
        return {true, typed_arguments("commands.setblock.success", {Tag::int_(pos.x), Tag::int_(pos.y), Tag::int_(pos.z)}, modern)};
    }
    const auto& op = *line.placement;
    const std::string key = std::string("commands.place.") + (op.kind == feature ? "feature" : op.kind == jigsaw ? "jigsaw" :
                                                              op.kind == structure ? "structure" : "template");
    std::vector<Tag> where{Tag::int_(pos.x), Tag::int_(pos.y), Tag::int_(pos.z)};
    if (op.kind != jigsaw) where.insert(where.begin(), Tag::string(op.id));
    if (op.kind == model) {
        const auto* library = world.templates();
        auto known = library ? library->find(op.id) : nullptr;
        if (!known && world.template_host()) known = world.template_host()->find(op.id);
        if (!known) return refuse(key + ".invalid", {Tag::string(op.id)});
        source.work.take(known->cells.size() / runtime::FunctionBudget::visits_per_step);
        // At full integrity the palette follows the origin, even with an explicit seed.
        const auto seed = op.integrity == 1 ? std::bit_cast<std::int64_t>(terrain_position_seed(pos.x, pos.y, pos.z)) : op.seed;
        gameplay::editor_cell::build(world, *known, {.pose = {pos, op.mirror, op.rotation}, .integrity = op.integrity,
                                                     .seed = seed, .strict = op.strict});
        return {true, typed_arguments(key + ".success", std::move(where), modern)};
    }
    const auto* generator = world.generator();
    if (!generator) return refuse(key + ".failed");
    const gameplay::GenerationWindow window{
        [&](ChunkPos chunk) { return world.chunk_generation(chunk).has_value(); },
        [&](BlockPos p) { return world.block(p); }, [&](BlockPos p) { return world.biome_at(p); }, source.day_time};
    const auto made = world.random_draws([&](gameplay::LevelRandom& random) {
        if (op.kind == feature) return generator->feature(level, op.id, pos, window, random);
        if (op.kind == structure) return generator->structure(level, op.id, pos, window, random);
        return generator->jigsaw(level, {op.id, op.target, op.depth, pos}, window, random);
    });
    if (!made) {
        using enum gameplay::GenerationFailure;
        if (made.error().reason == unknown) return refuse(key + ".invalid", {Tag::string(op.id)});
        if (made.error().reason == unloaded) return refuse("argument.pos.unloaded");
        return refuse(key + ".failed");
    }
    source.work.take(made->blocks.size() / runtime::FunctionBudget::visits_per_step);
    gameplay::editor_cell::apply_generated(world, *made);
    return {true, typed_arguments(key + ".success", std::move(where), modern)};
}

Reply invoke(const ServerData& data, BlockSource& source, const CommandMemory& memory, Codecs& codecs, Caller from) {
    const bool quiet = from.quiet;
    std::string_view command = memory.command;
    if (command.starts_with('/')) command.remove_prefix(1);
    if (command.starts_with("minecraft:")) command.remove_prefix(10);
    const auto words = command_words(command);
    if (words.empty()) return {};
    auto& world = source.world;
    const bool modern = world.bundle().protocol == 772;
    const auto wire = [&]() -> const Wire& {
        if (!codecs.wire) codecs.wire.emplace(world.bundle().protocol, data.components);
        return *codecs.wire;
    };
    // Operators read what a command block changed, under its name.
    const auto rule = [&](const char* name) {
        const auto found = source.rules.find(name);
        return found == source.rules.end() || found->second != 0;
    };
    std::optional<Tag> last;
    const auto report = [&](const Tag& message) {
        if (quiet) return;
        last = message;
        const bool user = source.player != PlayerKey{};
        if (source.server || (!user && !rule("commandBlockOutput")) || !rule("sendCommandFeedback")) return;
        if (user) (void)source.effects.send({.audience = {source.player}, .packet = wire().system_chat(message)});
        runtime::BlockMessage line{.broadcast = true, .operators = true, .except = source.player};
        line.packet = wire().system_chat(view::operator_line(user ? speaker(world, source.player) : author(memory, modern), message));
        (void)source.effects.send(std::move(line));
    };
    const auto finish = [&](std::int32_t successes) {
        if (last && memory.track) {
            // Official servers put the wall clock into "text".
            auto extra = Tag::list(last->type());
            extra.push(std::move(*last));
            auto line = Tag::compound();
            line.set("extra", std::move(extra));
            line.set("text", Tag::string(""));
            // Escapes can make the JSON text of 1.21.4 longer than its parts.
            auto output = modern ? std::move(line) : Tag::string(component_json(line));
            if (protocol::nbt::encodable(output))
                if (auto text = command_text(output); text.bytes().size() <= CommandMemory::max_component)
                    return Reply{successes, std::move(text)};
        }
        return reply(source, memory, successes, successes ? "Command completed" : "Command failed");
    };
    const auto chain = source.rules.find("maxCommandChainLength");
    Script fresh{data, source, codecs, memory.name, {static_cast<std::size_t>(std::clamp(chain == source.rules.end() ? 65536 : chain->second, 1, 65536))}};
    auto& script = from.script ? *from.script : fresh;
    // Functions of this tick have done all they may. Whoever started this one
    // reads it; for the schedule, operators do from time to time.
    const auto exhausted = [&](std::int32_t successes, bool started = true) {
        const auto message = Tag::string(started ? "Too many function commands in this tick. The rest did not run." :
                                                   "Too many function commands in this tick. This function did not run.");
        if (source.server) {
            if (world.now() % 100 == 0 && rule("sendCommandFeedback"))
                (void)source.effects.send({.broadcast = true, .operators = true, .packet = wire().system_chat(message)});
            return Reply{successes};
        }
        if (source.player != PlayerKey{}) (void)source.effects.send({.audience = {source.player}, .packet = wire().system_chat(message)});
        last = message;
        return finish(successes);
    };
    const bool metered = from.script || command.contains("function");
    if (metered && !from.script && source.work.empty()) return exhausted(0, false);
    ScheduledReads engine(world, source.early);
    CommandQueue queue;
    const Roster roster(world);
    std::optional<CallFrame> user;
    if (source.player != PlayerKey{} && !from.start) {
        const auto found = std::ranges::find(roster.players, source.player, &CommandPlayer::key);
        if (found == roster.players.end()) return {};
        user = CallFrame{found->position, found->dimension, std::pair{found->yaw, found->pitch}, false,
                         EntityTarget{found->dimension, {}, {found->key.hi, found->key.lo}}};
        from.start = &*user;
    }
    // Runs the calls of this command and tells what they returned.
    const auto run = [&](std::vector<CommandReport::Call> calls, std::int32_t successes, bool told) {
        if (!told)
            for (const auto& call : calls) {
                std::vector<std::string> names;
                for (const auto& member : call.members) names.push_back(member.name);
                report(view::command_feedback::function_schedule(names));
            }
        for (auto& call : calls) {
            (void)script.run(std::move(call), [&](const std::string& name, Script::Exit exit) {
                report(view::command_feedback::function_result(name, exit.value));
                successes += exit.success; // only a returned value counts as a success
            });
            if (script.cut) return exhausted(successes);
        }
        return finish(successes);
    };
    if (const auto id = Script::called(words); !id.empty() && !from.receipt && !from.result)
        if (auto members = data.functions.members(Script::named(id)); !members.empty()) {
            std::vector<CommandReport::Call> calls;
            calls.push_back({.members = std::move(members), .start = from.start ? std::optional(*from.start) : std::nullopt});
            return run(std::move(calls), 0, false);
        }
    const auto pos = source.pos;
    CommandSource caller{pos, world.bundle(), data.fingerprint(), source.rules, engine, source.day_time,
                         queue.next_admission(), false, world.dimension(), &source.scores, {true, {}, roster.players}};
    caller.block_source = true;
    caller.inventory_data = world.data();
    const auto menu = [&]() -> const view::CommandHelp& {
        if (!codecs.help) {
            view::ExtraCommands all;
            all.effects = all.spawnpoint = all.recipes = all.spectate = all.attributes = all.items = all.clear = true;
            all.default_mode = all.give = all.data = all.advancements = all.loot = all.locate = all.teams = true;
            all.dialogs = all.waypoints = all.operations = true;
            all.permission = 2;
            codecs.help = view::operator_menu(world.bundle(), 2, true, true, all).help;
            for (const auto child : codecs.help->nodes.front().children) codecs.roots.insert(codecs.help->nodes.at(child).name);
        }
        return *codecs.help;
    };
    caller.read_session = [&](std::string_view query, CommandSource::Replies* replies, const text::Source&) -> std::optional<std::int32_t> {
        if (query == "help" || query.starts_with("help ")) {
            auto lines = view::command_usage(menu(), query.size() > 4 ? query.substr(5) : std::string_view{});
            if (!lines) return {};
            if (replies) for (auto& line : *lines) replies->push_back(Tag::string(std::move(line)));
            return static_cast<std::int32_t>(lines->size());
        }
        if (query == "list" || query == "list uuids") {
            // The world knows the count, but only a live directory has
            // join order and configured capacity for a visible reply.
            if (replies && !quiet && (memory.track || source.player != PlayerKey{})) return {};
            return static_cast<std::int32_t>(roster.players.size());
        }
        if (query != "seed") return {};
        const auto seed = static_cast<std::int64_t>(world.end_seed());
        if (replies) replies->push_back(view::command_feedback::seed_reply(seed, modern));
        return static_cast<std::int32_t>(seed);
    };
    caller.forced = [&] {
        if (source.effects.forced) return *source.effects.forced;
        runtime::ForcedChunks marks;
        for (const auto& ticket : source.tickets.list()) {
            marks.next = std::max(marks.next, std::uint64_t{ticket.id} + 1);
            if (ticket.type == TicketType::forced && !ticket.radius && ticket.level == 31 && !ticket.expires)
                marks.columns.at(std::to_underlying(ticket.dimension))[ticket.center].push_back(ticket.id);
        }
        return marks;
    };
    caller.bars = &source.bars;
    caller.allow_attributes = true;
    if (metered) caller.work = &source.work;
    caller.start = from.start;
    caller.split_calls = true;
    caller.chain = &script.chain;
    caller.scripted = from.script != nullptr;
    caller.settings = caller.allow_default_mode = true;
    caller.force_game_mode = world.force_game_mode();
    caller.border = world.world_border();
    caller.allow_spawnpoint = caller.allow_experience = true;
    caller.allow_transport = true;
    caller.allow_operations = true;
    caller.permission = 2;
    caller.live = [&](const OperationLine& line, DimensionId level, BlockPos pos) { return live_placement(source, line, level, pos); };
    caller.write_contents = [&](DimensionId level, BlockPos pos, const Tag& saved) {
        const gameplay::CommandActorLevel scope(world, level);
        const auto* host = world.template_host();
        auto contents = host ? host->contents(world.block(pos), saved_form(saved)) : std::nullopt;
        return contents && gameplay::editor_cell::rewrite(world, pos, std::move(*contents));
    };
    caller.answer_tags = [](const TagAnswer&) { return true; };
    caller.world_spawn_column = world.world_spawn_column();
    caller.allow_modes = caller.allow_effects = caller.allow_kill = true;
    caller.difficulty = world.difficulty();
    caller.sender.origin = Vec3{pos.x + .5, pos.y + .5, pos.z + .5};
    caller.sender.dimension = world.dimension();
    if (source.server) caller.sender.origin = Vec3{double(pos.x), double(pos.y), double(pos.z)};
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
    const auto& tables = *protocol::ContentTables::for_protocol(world.bundle().protocol);
    if (command.contains("summon") || command.contains("function") || command.contains("give") ||
        command.contains("clear") || command.contains("item") || command.contains("loot"))
        caller.summon_wire = &wire();
    caller.message_wire = wire;
    // At most 4096 messages in a tick. Share one seed between listeners
    // without drawing from a level's RNG or retaining a session counter.
    caller.sound_seed = (world.now() << 13) + source.effects.messages.size();
    caller.message_author = source.server ? nullptr : &memory;
    caller.inventory_access = {true, true, true, true, true, true};
    caller.open_inventory = [&](PlayerKey key, gameplay::PlayerInventory& result) {
        const auto* inventory = world.peek_player(key);
        if (!inventory || !world.presence_of(key)) return false;
        result = *inventory;
        return true;
    };
    caller.read_block = [&](const gameplay::BlockEntity& box, gameplay::BlockState state, BlockPos p, std::string_view key) -> Field {
        auto root = view::block_data_source(box, state, p, tables, wire());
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
        if (metered) source.work.take(1); // the whole saved form is written for it
        const auto* mapping = evidence::ContentMapping::for_game_version(world.bundle().schema.content_release);
        if (!mapping) return {};
        if (!codecs.palette) codecs.palette.emplace(tables, *mapping);
        const auto known = [&](const gameplay::Entity& e, std::string_view field) {
            return view::entity_data_source(e, field, world.bundle(), tables, wire(), *codecs.palette);
        };
        return entity_data(actor, field, world.bundle(), data.components, known, [&](contracts::EntityId id) -> std::optional<gameplay::Entity> {
            for (const auto level : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end})
                if (auto e = engine.entity(level, id)) return e;
            return {};
        });
    };
    caller.inspect = [&](PlayerKey player, const ItemSlots& slots, const ItemMatcher& match) -> std::optional<int> {
        const auto* inv = world.peek_player(player);
        if (!inv || !inv->avatar) return {};
        return slots.count(*inv, inv->avatar->held, match);
    };
    view::StorageView documents;
    std::optional<view::StorageDraft> draft;
    const auto edits = [&]() -> view::StorageDraft& {
        if (!draft) {
            documents.follow(source.storage);
            draft.emplace(documents, modern, 0);
        }
        return *draft;
    };
    std::optional<Tag> data_reply;
    caller.answer_data = [&](const DataAnswer& answer) {
        if (quiet || (!memory.track && source.player == PlayerKey{})) return true;
        Tag label;
        if (const auto* key = std::get_if<PlayerKey>(&answer.subject)) {
            const auto player = std::ranges::find(roster.players, *key, &CommandPlayer::key);
            if (player == roster.players.end()) return false;
            label = view::player_label(&source.scores, {key->hi, key->lo}, std::string(player->name), modern);
        } else if (const auto* ref = std::get_if<EntityTarget>(&answer.subject)) {
            const auto actor = engine.entity(ref->dimension, ref->id);
            auto name = actor ? view::data_entity_name(*actor, tables) : std::nullopt;
            if (!name) return false;
            label = view::entity_label(&source.scores, {ref->uuid.high, ref->uuid.low}, std::move(*name));
        }
        data_reply = view::data_get_reply(answer, engine, tables, std::move(label));
        return data_reply.has_value();
    };
    caller.answer_structure = [](const StructureAnswer&) { return true; };
    caller.read_storage = [&](std::string_view id) {
        if (metered) source.work.take(source.storage.get(id).bytes().size() / runtime::FunctionBudget::bytes_per_step);
        return edits().read(id);
    };
    caller.store_numeric = [&](std::string_view id, std::string_view path, Tag value, std::uint64_t admission) {
        return edits().assign(id, path, std::move(value), admission);
    };
    caller.modify_storage = [&](const storage_syntax::Instruction& op, Field field, std::uint64_t admission, bool visible)
        -> CommandSource::StorageAttempt {
        auto result = view::storage::evaluate(op, modern, edits().values(), std::move(field));
        if (!result && result.error().reason.type() == protocol::nbt::TagType::string)
            return std::unexpected("Unsupported storage operation.");
        if (visible && !quiet)
            data_reply = result ? result->message : view::command_feedback::diagnostic(command, result.error(), modern).message;
        CommandSource::StorageOutcome answer;
        if (result) {
            answer.count = result->modified;
            auto write = edits().record(*result, admission);
            if (!write) return std::unexpected(std::move(write.error()));
            answer.write = std::move(*write);
        }
        return answer;
    };
    auto planned = from.receipt ? data.functions.deliver(*from.receipt->stores, from.receipt->success, from.receipt->value, caller, queue) :
                                  data.functions.execute(command, caller, queue);
    if (!planned) {
        using namespace view::command_feedback;
        if (metered && source.work.spent()) {
            script.cut = true;
            if (!from.script) return exhausted(0);
        }
        if (planned.error().contains("Circuit limits ")) {
            report(Tag::string(planned.error()));
            return finish(0);
        }
        (void)menu();
        std::optional<CommandError> why;
        if (!codecs.roots.contains(words.front())) why = CommandError{translated("command.unknown.command"), 0};
        else if (const auto id = Script::called(words); !id.empty() && !data.functions.known(Script::named(id)))
            why = CommandError{translated("arguments.function.unknown", strings({Script::named(id)}))};
        if (why && !quiet) {
            // The later of the two lines stays: the place of the error.
            auto lines = diagnostic(command, *why, modern);
            last = lines.context ? std::move(*lines.context) : std::move(lines.message);
            return finish(0);
        }
        return reply(source, memory, 0, "Unknown or incomplete command");
    }
    // Entities are born one after the other, then the rest runs as them.
    while (planned->suspended) {
        const auto rest = planned->suspended;
        std::vector<std::optional<EntityTarget>> born;
        for (const auto& write : queue.drain()) {
            const auto newest = [&] {
                std::uint64_t id{};
                (void)engine.visit_loaded_entities(write.dimension, [&](const gameplay::Entity& e) { id = std::max(id, e.id.value); });
                return id;
            };
            const auto last = newest();
            auto& target = born.emplace_back();
            if (!source.apply(write).success) continue;
            // Riders and companions follow the summoned entity.
            (void)engine.visit_loaded_entities(write.dimension, [&](const gameplay::Entity& e) {
                if (e.id.value > last && (!target || e.id.value < target->id.value)) target = EntityTarget{write.dimension, e.id, e.uuid};
            });
        }
        caller.settled = queue.next_admission();
        planned = data.functions.resume(*rest, born, caller, queue);
        if (!planned) return reply(source, memory, 0, "Unknown or incomplete command");
    }
    if (!planned->scheduled.empty()) report(view::command_feedback::function_schedule(planned->scheduled));
    // Validate the complete audience and budget before publishing any
    // writes. Messages retain execution order, even under nested forks.
    if (!source.effects.append_messages(std::move(planned->notifications)))
        return reply(source, memory, 0, "Too many messages");
    if (planned->forced) source.effects.forced = std::move(*planned->forced);
    if (data_reply) planned->feedback.push_back(std::move(*data_reply));
    for (const auto& line : planned->feedback) {
        const auto* key = line.find("translate");
        if (key && view::broadcast_reply(key->text())) report(line);
        else if (!quiet) {
            last = line;
            if (source.player != PlayerKey{} && rule("sendCommandFeedback"))
                (void)source.effects.send({.audience = {source.player}, .packet = wire().system_chat(line)});
        }
    }
    const auto writes = queue.drain();
    std::size_t applied{};
    auto successes = static_cast<std::int32_t>(planned->block_tests);
    bool rolled{};
    // Everyone hears a roll, also from a command block.
    const auto announce = [&](const StoredPlacement& command, const gameplay::PlacementResult& result) {
        const auto* roll = command.operation ? std::get_if<RandomAction>(&*command.operation) : nullptr;
        if (!roll || roll->kind != RandomAction::Kind::roll) return;
        rolled = true;
        view::command_feedback::OperationLabels labels;
        labels.names.push_back(source.server ? Tag::string("Server") : author(memory, modern));
        const auto label = view::command_feedback::operation_reply(*command.operation, result, labels, modern);
        runtime::BlockMessage message;
        message.broadcast = true;
        if (label) message.packet = wire().system_chat(*label);
        if (label) (void)source.effects.send(std::move(message));
    };
    std::size_t clock{}, wall{};
    const auto describe = [&](const Command& write, const gameplay::PlacementResult* result) {
        using namespace view::command_feedback;
        const auto receipt = std::ranges::find(planned->placements, write.admission, &CommandReport::Placement::admission);
        const bool deferred = receipt != planned->placements.end();
        if (from.result && deferred && planned->answering == static_cast<std::size_t>(receipt - planned->placements.begin()) + 1) {
            const bool worked = result && result->assigned() && result->gate() != 0;
            planned->answer = {worked, worked ? result->value(false) : 0};
        }
        if (deferred && !receipt->function.name.empty()) {
            if (const auto value = result && result->assigned() ?
                    receipt->function.resolve(result->value(false), result->gate() != 0) : std::nullopt)
                report(function_result(receipt->function.name, *value));
            return;
        }
        if (contracts::holds_alternative<SetDayTime>(write.body) || contracts::holds_alternative<SetWeather>(write.body)) {
            while (clock < planned->clocks.size() && !planned->clocks[clock].admission) ++clock;
            if (clock < planned->clocks.size()) report(calendar_reply(planned->clocks[clock++].result, modern));
        } else if (contracts::holds_alternative<WorldBorderChange>(write.body)) {
            if (wall < planned->borders.size())
                if (auto& packet = planned->borders[wall++].packet) {
                    runtime::BlockMessage message;
                    message.broadcast = true;
                    message.packet = std::move(*packet);
                    (void)source.effects.send(std::move(message));
                }
        } else if (const auto* setting = contracts::get_if<SetGameRule>(&write.body)) {
            const auto* known = world.bundle().schema.game_rule(setting->name);
            const auto boolean = known && known->type == GameRuleType::boolean;
            report(translated("commands.gamerule.set", strings({setting->name,
                boolean ? std::string(setting->value ? "true" : "false") : std::to_string(setting->value)})));
        } else if (const auto* command = contracts::get_if<StoredPlacement>(&write.body);
                   command && result && result->status == gameplay::PlacementStatus::placed) {
            // The lines of a function stay silent.
            if (deferred && receipt->mode == CommandReport::Placement::Mode::silent) return;
            if (command->operation) {
                // Replies that name an entity need the view's labels.
                const auto& operation = *command->operation;
                if (std::holds_alternative<CloneAction>(operation) || std::holds_alternative<FillBlocks>(operation) || std::holds_alternative<FillBiome>(operation) ||
                    std::holds_alternative<ScheduleFunction>(operation) || std::holds_alternative<ClearSchedule>(operation))
                    if (const auto label = operation_reply(operation, *result, {}, modern)) report(*label);
                // A drawn value is for the block alone.
                if (const auto* draw = std::get_if<RandomAction>(&operation); draw && draw->kind == RandomAction::Kind::value && !quiet)
                    last = operation_reply(operation, *result, {}, modern);
            } else if (command->loot) {
                report(view::loot_success(result->changed, result->single, *protocol::ContentTables::for_protocol(wire().protocol()), wire()));
            } else if (!command->effect && command->actors.empty() && !command->summon) {
                report(command->fill ? numbered("commands.fill.success", {result->value(false)}, modern)
                                     : numbered("commands.setblock.success", {command->from.x, command->from.y, command->from.z}, modern));
            }
        }
    };
    const auto apply_until = [&](std::size_t end) {
        bool changed{};
        while (applied < end) {
            const auto& write = writes.at(applied++);
            const auto result = source.apply(write);
            if (const auto* command = contracts::get_if<StoredPlacement>(&write.body); command && result.placement && result.success)
                announce(*command, *result.placement);
            if (result.success || result.placement) describe(write, result.placement);
            changed |= result.success;
        }
        return changed;
    };
    for (const auto& branch : planned->block_branches) {
        const auto changed = apply_until(branch.admissions);
        successes += branch.success.value_or(changed);
    }
    apply_until(writes.size());
    if (from.result) {
        *from.result = {planned->answer, planned->stopped, planned->cut, std::move(planned->calls)};
        if (!from.result->calls.empty()) return Reply{successes};
    } else if (!planned->calls.empty()) return run(std::move(planned->calls), successes, !planned->scheduled.empty());
    // The broadcast is not the command block's own LastOutput.
    if (planned->silent_return || (rolled && !last && !rule("sendCommandFeedback"))) return Reply{successes};
    if (!planned->scheduled.empty()) {
        const auto pending = std::ranges::any_of(planned->placements, [](const auto& p) { return !p.function.name.empty(); });
        if (!pending) successes = static_cast<std::int32_t>(std::ranges::count_if(planned->returns, &CommandReport::FunctionResult::success));
        for (const auto& result : planned->returns) report(view::command_feedback::function_result(result.name, result.value));
    }
    // Only who started it reads why: operators do not read failures.
    if (planned->function_failure && !quiet) {
        last = view::command_feedback::function_error(*planned->function_failure);
        if (source.player != PlayerKey{} && rule("sendCommandFeedback"))
            (void)source.effects.send({.audience = {source.player}, .packet = wire().system_chat(*last)});
    }
    return finish(successes);
}
} // namespace

runtime::BlockInterpreter command_interpreter(const ServerData& data) {
    runtime::BlockInterpreter result = [&data, codecs = Codecs{}](BlockSource& source, const CommandMemory& memory) mutable {
        return invoke(data, source, memory, codecs);
    };
    const auto members = [&](const std::string& tag) {
        const auto* list = data.packs ? data.packs->ordered_tag("function", tag) : nullptr;
        std::vector<std::string> result;
        // The tag is gone when a member that it requires holds an error.
        if (list && data.functions.lines("#" + tag))
            std::ranges::copy_if(*list, std::back_inserter(result), [&](const std::string& name) { return data.functions.lines(name) != nullptr; });
        return result;
    };
    result.on_load = members("minecraft:load");
    result.on_tick = members("minecraft:tick");
    return result;
}
} // namespace circuit::server
