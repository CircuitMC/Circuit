// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/console.hpp"
#include "../support/check.hpp"
#include <fcntl.h>
#include <limits>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {
using circuit::app::Console;
using circuit::app::ConsoleCommand;
using circuit::test::require;

struct Pipe {
    int ends[2];
    Pipe() { require(::pipe(ends) == 0, "console test pipe"); }
    Pipe(const Pipe&) = delete;
    ~Pipe() {
        ::close(ends[0]);
        if (ends[1] >= 0) ::close(ends[1]);
    }
    void send(std::string_view bytes) const {
        require(::write(ends[1], bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()), "pipe write");
    }
    void close_writer() {
        ::close(ends[1]);
        ends[1] = -1;
    }
};
} // namespace

CIRCUIT_TEST("console reads complete commands without blocking for a newline or changing descriptor flags") {
    Pipe pipe;
    const int flags = ::fcntl(pipe.ends[0], F_GETFL);
    Console c(pipe.ends[0]);
    require(!c.next(), "open empty pipe");
    pipe.send("\n \t\r\n  /tick\tqu");
    require(!c.next() && !c.next(), "wait for rest of command");
    pipe.send("ery \r\nsave-all\nsave-all   flush \nsto");
    require(c.next() == ConsoleCommand::query, "CRLF");
    require(c.next() == ConsoleCommand::save && c.next() == ConsoleCommand::save, "buffered saves");
    require(!c.next(), "partial stop");
    pipe.send("p");
    pipe.close_writer();
    require(!c.next() && c.next() == ConsoleCommand::stop, "dispatch final line at EOF");
    require(!c.next() && !c.next(), "detach once");
    require(flags >= 0 && ::fcntl(pipe.ends[0], F_GETFL) == flags, "input flags untouched");
}

CIRCUIT_TEST("console rejects whole malformed commands without interpreting a suffix as an instruction") {
    Pipe pipe;
    Console c(pipe.ends[0]);
    for (std::string_view line : {"//stop", "stop now", "/ stop", "save-all flush now", "save-all true",
                                  "quit", "tick", "tick query later", "tick stop", "st\rop"}) {
        pipe.send(std::string(line) + '\n');
        require(c.next() == ConsoleCommand::invalid, "unknown command or wrong arguments");
    }
    pipe.send(std::string_view("stop\0x\n", 7));
    require(c.next() == ConsoleCommand::invalid, "embedded NUL");
    pipe.send(std::string(4092, ' ') + "stop");
    require(!c.next(), "full line waits for newline");
    pipe.send("\n");
    require(c.next() == ConsoleCommand::stop, "boundary accepted");
    for (int i = 0; i < 3; ++i) {
        pipe.send(std::string(4096, ' '));
        require(!c.next(), "bounded discard");
    }
    pipe.send("stop\n/tick query\n");
    require(c.next() == ConsoleCommand::too_long, "discard the entire oversized line");
    require(c.next() == ConsoleCommand::query, "subsequent command");
    pipe.send(std::string(4096, 'x'));
    require(!c.next(), "partial oversize");
    pipe.send("stop");
    pipe.close_writer();
    require(!c.next() && c.next() == ConsoleCommand::too_long && !c.next(), "oversized final line discarded once");
}

CIRCUIT_TEST("console drains a hangup and treats EOF as detachment") {
    Pipe pipe;
    Console c(pipe.ends[0]);
    pipe.send("/stop\n");
    Console disabled(-1);
    require(!disabled.next(), "no reader");
    Console invalid(std::numeric_limits<int>::max());
    require(invalid.next() == ConsoleCommand::input_error && !invalid.next(), "detach a bad descriptor after one error");
    pipe.close_writer();
    require(c.next() == ConsoleCommand::stop, "data before hangup");
    require(!c.next() && !c.next(), "EOF does not synthesize a stop");
}
