// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "border_command.hpp"
#include <cmath>

namespace circuit::view {
using namespace contracts;

// The border moves by the clock and not by ticks. The queue receives whole
// milliseconds, so the engine's border and this copy pass the same values.
void Sessions::pass_border_time() {
    if (!border_since_ || now_ < *border_since_) {
        border_since_ = now_;
        return;
    }
    const auto passed = std::chrono::floor<std::chrono::milliseconds>(now_ - *border_since_);
    *border_since_ += passed;
    if (!border_.moving()) return;
    border_.advance(passed.count());
    border_due_ += passed.count();
}

void Sessions::prepare_border() {
    pass_border_time();
    if (border_due_ && commands_.admit(WorldBorderChange{border_due_}, DimensionId::overworld)) border_due_ = 0;
}

bool Sessions::border_waits() {
    pass_border_time();
    return border_due_ != 0;
}

const WorldBorder& Sessions::present_border() {
    pass_border_time();
    return border_;
}

bool Sessions::inside_border(DimensionId level, BlockPos at) {
    if (bundle_.rules->id != portal_rules) return true;
    pass_border_time();
    return edges(border_, level).contains(at);
}

void Sessions::border_command(const Player& sender, std::string_view input, Vec3 origin, net::Outbox& out) {
    const auto send = [&](const protocol::nbt::Tag& text) { out.send(sender.id, wire_.system_chat(text)); };
    const auto fail = [&](const command_feedback::CommandError& error) {
        const auto parts = command_feedback::diagnostic(input, error, bundle_.protocol == 772);
        send(parts.message);
        if (parts.context) send(*parts.context);
    };
    pass_border_time();
    const auto answer = border_answer(input, origin, border_, bundle_.protocol >= 770, &wire_);
    if (!answer) return fail(answer.error());
    if (answer->next) {
        const auto admission = commands_.admit(WorldBorderChange{0, answer->next}, DimensionId::overworld);
        if (!admission) return send(protocol::nbt::colored_text("Circuit could not queue the world border change.", "red"));
        actions_.emplace(*admission, Action{sender.id});
        accept_border(*answer->next);
        // The packet to everyone, then the reply, as the official servers send them.
        if (answer->packet) broadcast(*answer->packet, out);
    }
    send(answer->reply);
}

void Sessions::accept_border(const WorldBorder& next) {
    border_ = next;
    border_due_ = 0; // the new state already holds the time that passed
}
} // namespace circuit::view
