// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "forceload.hpp"
#include "command_feedback.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <expected>
#include <format>
#include <utility>

namespace circuit::view {
namespace {
using namespace contracts;
using namespace command_feedback;
constexpr std::int32_t max_area = 256;

std::string name(ChunkPos pos) { return std::format("[{}, {}]", pos.x, pos.z); }

// Heterogeneous translation arguments are wrapped individually in unnamed
// NBT compounds. In particular, the area in the size error is a long.
Tag mixed(std::initializer_list<Tag> values) {
    auto args = Tag::list(TagType::compound);
    for (const auto& value : values) {
        auto wrapped = Tag::compound();
        wrapped.set("", value);
        args.push(std::move(wrapped));
    }
    return args;
}

std::expected<double, Tag> coordinate(std::string_view input, std::size_t& cursor, double base) {
    if (cursor == input.size()) return std::unexpected(translated("argument.pos.missing"));
    if (input[cursor] == '^') return std::unexpected(translated("argument.pos.mixed"));
    if (input[cursor] == ' ') return 0;
    const bool relative = input[cursor] == '~';
    if (relative) ++cursor;
    const auto rest = input.substr(cursor);
    const auto token = rest.substr(0, rest.find_first_not_of("0123456789.-"));
    if (relative && (rest.empty() || rest.front() == ' ')) return std::floor(base);
    if (token.empty())
        return std::unexpected(translated(relative ? "parsing.double.expected" : "parsing.int.expected"));
    const auto* end = token.data() + token.size();
    const auto parse = [&](auto& n) {
        const auto [at, ec] = std::from_chars(token.data(), end, n);
        return ec == std::errc{} && at == end;
    };
    if (relative) {
        double offset{};
        if (!parse(offset)) return std::unexpected(translated("parsing.double.invalid", strings({token})));
        cursor += token.size();
        return std::floor(base + offset);
    }
    std::int32_t value{};
    if (!parse(value)) return std::unexpected(translated("parsing.int.invalid", strings({token})));
    cursor += token.size();
    return value;
}

std::expected<BlockPos, Tag> column(std::string_view input, std::size_t& cursor, Vec3 base) {
    const auto start = cursor;
    auto x = coordinate(input, cursor, base.x);
    if (!x) return std::unexpected(std::move(x.error()));
    if (cursor == input.size() || input[cursor] != ' ') {
        cursor = start;
        return std::unexpected(translated("argument.pos2d.incomplete"));
    }
    auto z = coordinate(input, ++cursor, base.z);
    if (!z) return std::unexpected(std::move(z.error()));
    // Resolve relative offsets before converting to a block position. Query
    // accepts columns beyond the border, while mutations check both corners.
    const auto bounded = [](double v) { return v >= INT32_MIN && v <= INT32_MAX; };
    if (!bounded(*x) || !bounded(*z)) return std::unexpected(translated("argument.pos.outofworld"));
    return BlockPos{static_cast<std::int32_t>(*x), 0, static_cast<std::int32_t>(*z)};
}

struct Request {
    enum Kind { list, query, clear, add, remove } kind{};
    BlockPos from{}, to{};
};

std::expected<Request, Tag> parse_request(std::string_view input, std::size_t& cursor, Vec3 base) {
    const auto unknown = [] { return std::unexpected(translated("command.unknown.argument")); };
    const auto incomplete = [] { return std::unexpected(translated("command.unknown.command")); };
    const auto trailing = [&] {
        if (input[cursor] != ' ') return std::unexpected(translated("command.expected.separator"));
        if (cursor + 1 < input.size()) ++cursor;
        return unknown();
    };
    if (cursor == input.size()) return incomplete();
    if (cursor + 1 == input.size()) return unknown();
    const auto rest = input.substr(++cursor);
    const auto verb = rest.substr(0, rest.find(' '));
    if (verb != "query" && verb != "add" && verb != "remove") return unknown();
    cursor += verb.size();
    if (cursor == input.size()) {
        if (verb == "query") return Request{Request::list};
        return incomplete();
    }
    if (cursor + 1 == input.size()) return unknown();
    const auto args = input.substr(++cursor);
    if (verb == "remove" && (args == "all" || args.starts_with("all "))) {
        cursor += 3;
        if (cursor != input.size()) return trailing();
        return Request{Request::clear};
    }
    auto from = column(input, cursor, base);
    if (!from) return std::unexpected(std::move(from.error()));
    Request request{verb == "query" ? Request::query : verb == "add" ? Request::add : Request::remove, *from, *from};
    if (cursor != input.size()) {
        if (verb == "query" || input[cursor] != ' ' || cursor + 1 == input.size()) return trailing();
        auto to = column(input, ++cursor, base);
        if (!to) return std::unexpected(std::move(to.error()));
        request.to = *to;
        if (cursor != input.size()) return trailing();
    }
    return request;
}
struct ForcedCall {
    const VersionBundle& bundle_;
    CommandQueue& commands_;
    runtime::ForcedColumns& forced;
    std::optional<bool>& save;
    std::uint64_t& next_ticket_;
    std::function<void(const Tag&)> send;
    std::int32_t result{}; // of a success

    void run(DimensionId, Vec3, std::string_view);
};

void ForcedCall::run(DimensionId level, Vec3 origin, std::string_view input) {
    const auto world = dimension_name(level);
    const auto fail = [&](Tag error) { send(red_line(std::move(error))); };
    const auto unavailable = [](std::string reason) { return protocol::nbt::colored_text(std::move(reason), "red"); };
    auto cursor = std::string_view("forceload").size();
    auto request = parse_request(input, cursor, origin);
    if (!request) {
        fail(std::move(request.error()));
        return send(context(input, cursor, bundle_.protocol >= 770, ""));
    }
    if (request->kind == Request::list) {
        if (forced.empty()) return fail(translated("commands.forceload.added.none", strings({world})));
        std::string list;
        for (const auto& [pos, ids] : forced) {
            if (!list.empty()) list += ", ";
            list += name(pos);
            // Position names are ASCII. An NBT string has a two-byte length.
            if (list.size() > UINT16_MAX)
                return send(unavailable("Circuit cannot fit this list in a message. Query a single column."));
        }
        result = static_cast<std::int32_t>(forced.size());
        if (forced.size() == 1) return send(translated("commands.forceload.list.single", strings({world, list})));
        return send(translated("commands.forceload.list.multiple", mixed({Tag::int_(static_cast<std::int32_t>(forced.size())),
            Tag::string(std::string(world)), Tag::string(std::move(list))})));
    }
    const auto a = chunk_of(request->from), b = chunk_of(request->to);
    if (request->kind == Request::query) {
        auto args = strings({name(a), world});
        result = 1;
        if (forced.contains(a)) return send(translated("commands.forceload.query.success", std::move(args)));
        return fail(translated("commands.forceload.query.failure", std::move(args)));
    }
    const bool add = request->kind == Request::add;
    const bool clear = request->kind == Request::clear;
    const ChunkPos lo{std::min(a.x, b.x), std::min(a.z, b.z)}, hi{std::max(a.x, b.x), std::max(a.z, b.z)};
    std::vector<ChunkPos> changed;
    if (clear) {
        for (const auto& [pos, ids] : forced) changed.push_back(pos);
    } else {
        if (!within_border(request->from) || !within_border(request->to)) return fail(translated("argument.pos.outofworld"));
        const auto area = (std::int64_t{hi.x} - lo.x + 1) * (std::int64_t{hi.z} - lo.z + 1);
        if (area > max_area)
            return fail(translated("commands.forceload.toobig", mixed({Tag::int_(max_area), Tag::long_(area)})));
        for (auto x = lo.x; x <= hi.x; ++x)
            for (auto z = lo.z; z <= hi.z; ++z)
                if (forced.contains({x, z}) != add) changed.push_back({x, z});
        if (changed.empty()) {
            if (bundle_.data_version == 4189) save = false;
            return fail(translated(add ? "commands.forceload.added.failure" : "commands.forceload.removed.failure"));
        }
    }

    // Both counters name the next available number and are signed on disk.
    const auto refused = [&] { send(unavailable("Circuit could not queue the forced chunk changes.")); };
    std::uint64_t count = add ? changed.size() : 0;
    if (!add) for (const auto pos : changed) count += forced.at(pos).size();
    if (count && (commands_.next_admission() > INT64_MAX || count > INT64_MAX - commands_.next_admission())) return refused();
    if (add && (next_ticket_ > INT32_MAX || count > INT32_MAX - next_ticket_)) return refused();

    // Check the full loaded ring before enqueuing any part of a rectangle.
    auto ticket = next_ticket_;
    const auto make_ticket = [](std::uint64_t id, ChunkPos pos) {
        return AddTicket{static_cast<std::uint32_t>(id), pos, 0, TicketType::forced, 31};
    };
    if (add) {
        gameplay::TicketSet check;
        for (auto pos : changed)
            if (!check.add(make_ticket(ticket++, pos), level, 0, bundle_.limits))
                return send(unavailable("Circuit cannot load forced chunks beyond the world border."));
    }

    // Cancellation would consume admission numbers. Stage multi-ticket
    // commands so a full queue leaves the session and counters intact.
    std::optional<CommandQueue> batch;
    if (count > 1) batch.emplace(commands_);
    auto& queue = batch ? *batch : commands_;
    ticket = next_ticket_;
    for (auto pos : changed) {
        if (add) {
            if (!queue.admit(make_ticket(ticket++, pos), level)) return refused();
        } else {
            for (auto id : forced.at(pos))
                if (!queue.admit(RemoveTicket{id}, level)) return refused();
        }
    }
    if (batch) commands_ = std::move(*batch);
    // On 1.21.4 the last visited column decides whether the *whole* list
    // for this dimension is saved. A rectangle may end on a duplicate.
    // Queries, empty clears and rejected batches leave that decision alone.
    if (bundle_.data_version == 4189 && !changed.empty())
        save = clear || changed.back() == hi;
    for (auto pos : changed) {
        if (add) forced[pos].push_back(static_cast<std::uint32_t>(next_ticket_++));
        else forced.erase(pos);
    }

    if (clear) return send(translated("commands.forceload.removed.all", strings({world})));
    result = static_cast<std::int32_t>(changed.size());
    if (changed.size() == 1)
        return send(translated(add ? "commands.forceload.added.single" : "commands.forceload.removed.single",
                               strings({name(changed.front()), world})));
    send(translated(add ? "commands.forceload.added.multiple" : "commands.forceload.removed.multiple",
                    mixed({Tag::int_(static_cast<std::int32_t>(changed.size())), Tag::string(std::string(world)),
                           Tag::string(name(lo)), Tag::string(name(hi))})));
}
} // namespace

void Sessions::forceload_command(const Player& sender, DimensionId level, Vec3 origin, std::string_view input, net::Outbox& out) {
    const auto index = std::to_underlying(level);
    std::optional<bool> save;
    ForcedCall{bundle_, commands_, forced_.at(index), save, next_ticket_,
               [&](const Tag& message) { out.send(sender.id, wire_.system_chat(message)); }}.run(level, origin, input);
    if (save) save_forced_chunks_.at(index) = *save;
}

bool valid_forceload(std::string_view input) {
    auto cursor = std::string_view("forceload").size();
    return parse_request(input, cursor, {}).has_value();
}

bool plan_forceload(runtime::ForcedChunks& draft, CommandQueue& writes, const VersionBundle& bundle,
                    DimensionId level, Vec3 origin, std::string_view input, Tag& reply, std::int32_t& result) {
    const auto index = std::to_underlying(level);
    ForcedCall call{bundle, writes, draft.columns.at(index), draft.save.at(index), draft.next,
                    [&](const Tag& message) { reply = message; }};
    call.run(level, origin, input);
    // An empty list is told in red, but the command succeeds with zero.
    auto cursor = std::string_view("forceload").size();
    const auto request = parse_request(input, cursor, origin);
    const bool ok = (request && request->kind == Request::list) || (reply.find("translate") && !reply.find("color"));
    result = ok ? call.result : 0;
    return ok;
}
} // namespace circuit::view
