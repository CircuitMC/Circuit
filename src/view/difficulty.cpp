// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_feedback.hpp"
#include "difficulty.hpp"
#include <algorithm>

namespace circuit::view {

net::Bytes Sessions::difficulty_packet() const {
    protocol::Writer out;
    out.varint(wire_.ids().id(protocol::State::play, protocol::Bound::clientbound, "change_difficulty"));
    return out.u8(difficulty_.value()).boolean(false).take();
}

// Takes back what a function or a command block did to a hardcore world. With
// a full queue the next tick tries again.
void Sessions::harden() {
    softened_ = !commands_.admit(contracts::SetDifficulty{contracts::max_difficulty});
}

void Sessions::difficulty_command(const Player& sender, std::string_view input, net::Outbox& out) {
    using namespace command_feedback;
    auto cursor = std::string_view("difficulty").size();
    const auto send = [&](const Tag& text) { out.send(sender.id, wire_.system_chat(text)); };
    const auto fail = [&] {
        send(red_line(translated("command.unknown.argument")));
        send(context(input, cursor, bundle_.protocol == 772, ""));
    };
    auto& current = difficulty_.value();
    const auto reply = [&](std::string key) {
        auto args = Tag::list(TagType::compound);
        args.push(translated("options.difficulty." + std::string(difficulty_names[current])));
        send(translated(std::move(key), std::move(args)));
    };
    if (cursor == input.size()) return reply("commands.difficulty.query");
    // Consume a separator only when another character follows it. A single
    // trailing space belongs to the underlined part of the suggestion.
    if (cursor + 1 == input.size()) return fail();
    const auto tail = input.substr(++cursor);
    const auto name = tail.substr(0, tail.find(' '));
    const auto match = std::ranges::find(difficulty_names, name);
    if (match == difficulty_names.end()) return fail();
    cursor += name.size();
    if (cursor != input.size()) {
        if (cursor + 1 < input.size()) ++cursor;
        return fail();
    }
    const auto value = static_cast<std::uint8_t>(match - difficulty_names.begin());
    if (value == current) return send(red_line(translated("commands.difficulty.failure", strings({name}))));
    if (config_.hardcore) {
        // The official servers confirm the change and keep the world hard.
        auto args = Tag::list(TagType::compound);
        args.push(translated("options.difficulty." + std::string(name)));
        return send(translated("commands.difficulty.success", std::move(args)));
    }
    const auto admission = commands_.admit(contracts::SetDifficulty{value});
    if (!admission) return send(protocol::nbt::colored_text("Circuit could not queue the difficulty change.", "red"));
    actions_.emplace(*admission, Action{sender.id});
    // Following queries and joins in this batch see the admitted value.
    current = value;
    broadcast(difficulty_packet(), out);
    reply("commands.difficulty.success");
}

} // namespace circuit::view
