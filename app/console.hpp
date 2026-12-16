// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <optional>
#include <string>

namespace circuit::app {

enum class ConsoleCommand { query, save, stop, invalid, too_long, input_error };

// Borrows an input descriptor with a single reader. A partial line must
// never stall the simulation or make the beginning of a new command.
class Console {
public:
    explicit Console(int input) : input_(input) {}
    // At most one read and one command per turn. EOF detaches the reader.
    [[nodiscard]] std::optional<ConsoleCommand> next();

private:
    std::optional<ConsoleCommand> finish_line();
    int input_;
    std::array<char, 4096> bytes_;
    std::size_t pos_{}, end_{};
    std::string line_;
    bool overlong_{};
};

} // namespace circuit::app
