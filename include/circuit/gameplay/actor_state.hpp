// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <memory>

namespace circuit::gameplay {

// Per-species state is allocated only for actors that need it. A copy
// of a snapshot owns its values independently of the current tick.
template<class State>
class ActorState {
public:
    ActorState() = default;
    ActorState(ActorState&&) noexcept = default;
    ActorState& operator=(ActorState&&) noexcept = default;
    ActorState(const ActorState& other) {
        if (other.state_) state_ = std::make_unique<State>(*other.state_);
    }
    ActorState& operator=(const ActorState& other) {
        if (this != &other) *this = ActorState(other);
        return *this;
    }
    [[nodiscard]] const State& read() const noexcept {
        static const State empty;
        return state_ ? *state_ : empty;
    }
    State& edit() {
        if (!state_) state_ = std::make_unique<State>();
        return *state_;
    }
    bool operator==(const ActorState& other) const {
        return (!state_ && !other.state_) || read() == other.read();
    }
private:
    std::unique_ptr<State> state_;
};

} // namespace circuit::gameplay
