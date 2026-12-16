// SPDX-License-Identifier: AGPL-3.0-only
#include "console.hpp"
#include <cerrno>
#include <poll.h>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace circuit::app {
namespace {
std::string_view token(std::string_view& rest) {
    const auto start = rest.find_first_not_of(" \t");
    if (start == rest.npos) {
        rest = {};
        return {};
    }
    rest.remove_prefix(start);
    const auto word = rest.substr(0, rest.find_first_of(" \t"));
    rest.remove_prefix(word.size());
    return word;
}
} // namespace

std::optional<ConsoleCommand> Console::finish_line() {
    if (std::exchange(overlong_, false)) return ConsoleCommand::too_long;
    auto text = std::exchange(line_, {});
    std::string_view rest(text);
    if (rest.ends_with('\r')) rest.remove_suffix(1);
    auto name = token(rest);
    if (name.empty()) return {};
    if (name.starts_with('/')) name.remove_prefix(1);
    const auto argument = token(rest);
    if (!token(rest).empty()) return ConsoleCommand::invalid;
    if (name == "tick" && argument == "query") return ConsoleCommand::query;
    if (name == "save-all" && (argument.empty() || argument == "flush")) return ConsoleCommand::save;
    if (name == "stop" && argument.empty()) return ConsoleCommand::stop;
    return ConsoleCommand::invalid;
}

std::optional<ConsoleCommand> Console::next() {
    if (input_ < 0) return {};
    if (pos_ == end_) {
        pollfd fd{input_, POLLIN, 0};
        // Do not change the file status flags shared with the parent.
        const int ready = ::poll(&fd, 1, 0);
        if (ready == 0 || (ready < 0 && errno == EINTR)) return {};
        if (ready < 0 || !(fd.revents & (POLLIN | POLLHUP))) {
            input_ = -1;
            return ConsoleCommand::input_error;
        }
        const auto count = ::read(input_, bytes_.data(), bytes_.size());
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return {};
        if (count <= 0) {
            input_ = -1;
            if (count < 0) return ConsoleCommand::input_error;
            return finish_line();
        }
        pos_ = 0;
        end_ = static_cast<std::size_t>(count);
    }
    while (pos_ != end_) {
        const char c = bytes_[pos_++];
        if (c == '\n') {
            if (auto command = finish_line()) return command;
        } else if (!overlong_) {
            if (line_.size() == bytes_.size()) {
                line_.clear();
                overlong_ = true;
            } else {
                line_.push_back(c);
            }
        }
    }
    return {};
}

} // namespace circuit::app
