// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace circuit::app {

struct ConsoleCommand {
    enum Kind {
        query, save, save_off, save_on, stop, invalid, too_long, input_error,
        freeze, unfreeze, step, cancel_step, sprint, cancel_sprint, rate, game_time, seed, scoreboard, transfer, admin
    };

    constexpr ConsoleCommand(Kind k, std::uint32_t count = 0, float target = 0) noexcept
        : kind(k), ticks(count), target_rate(target) {}
    constexpr bool operator==(const ConsoleCommand&) const = default;

    [[nodiscard]] constexpr bool clock() const noexcept {
        return kind == query || kind == game_time || kind == freeze || kind == unfreeze
            || kind == step || kind == cancel_step || kind == sprint || kind == cancel_sprint || kind == rate;
    }

    Kind kind;
    std::uint32_t ticks;
    float target_rate;
    std::string text{};
};

// Borrows an input descriptor with a single reader. A partial line must
// never stall the simulation or make the beginning of a new command.
class Console {
public:
    explicit Console(int input) : input_(input) {}
    // Fetch at most one command. Further calls in a batch must disable
    // reads so that a turn takes at most one input buffer. EOF detaches.
    [[nodiscard]] std::optional<ConsoleCommand> next(bool allow_read = true);
    [[nodiscard]] static std::optional<ConsoleCommand> parse(std::string_view line);

private:
    std::optional<ConsoleCommand> finish_line();
    int input_;
    std::array<char, 4096> bytes_;
    std::size_t pos_{}, end_{};
    std::string line_;
    bool overlong_{};
};

} // namespace circuit::app
