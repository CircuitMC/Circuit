// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/console.hpp"
#include "../../app/tick_clock.hpp"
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
    pipe.send("seed\n/seed\n");
    require(c.next() == ConsoleCommand::seed && c.next() == ConsoleCommand::seed, "query the active world seed");
    for (std::string_view line : {"seed now", "seeds", "//stop", "stop now", "/ stop", "save-all flush now", "save-all true",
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

CIRCUIT_TEST("a console goes on with what another one read from the same input and did not hand out") {
    using C = ConsoleCommand;
    Pipe pipe;
    Console first(pipe.ends[0]);
    pipe.send(std::string_view("tick query\nsave-all\nst\0p\nstop\ntick fre", 38));
    require(first.next() == C::query, "the first command");
    const auto later = first.next(false);
    require(later == C::save, "the second");
    first.defer(*later);
    Console second(pipe.ends[0], first.unread());
    require(first.next(false) == C::save, "a deferred command comes again");
    pipe.send("eze\n");
    require(second.next() == C::save && second.next() == C::invalid && second.next() == C::stop, "the commands that were read");
    require(!second.next() && second.next() == C::freeze, "a line that was cut in two");
    pipe.send(std::string(5000, 'x'));
    require(!second.next() && !second.next(), "too long");
    Console third(pipe.ends[0], second.unread());
    pipe.send("stop\ntick query\n");
    while (true) {
        const auto next = third.next();
        if (!next) continue;
        require(next == C::too_long, "the end of such a line is no command");
        break;
    }
    require(third.next() == C::query, "the next line");
}

CIRCUIT_TEST("console clock directives drain a bounded read without fetching another batch") {
    using C = ConsoleCommand;
    Pipe pipe;
    Console c(pipe.ends[0]);
    pipe.send("/tick freeze\n tick step\t3\r\n tick step stop\ntime query gametime\n/tick query\ntick sp");
    require(!c.next(false), "buffering disabled before the first read");
    require(c.next() == C::freeze && c.next(false) == C(C::step, 3), "first batch");
    pipe.send("rint 39t\ntick sprint stop\ntick unfreeze\nstop\n");
    require(c.next(false) == C::cancel_step && c.next(false) == C::game_time, "cancel and query");
    require(c.next(false) == C::query && !c.next(false) && !c.next(false), "partial command stays buffered");
    require(c.next() == C(C::sprint, 39) && c.next(false) == C::cancel_sprint, "completed in the next read");
    require(c.next(false) == C::unfreeze && c.next(false) == C::stop, "resume and stop");
    for (C cmd : {C::query, C::freeze, C::unfreeze, C::step, C::cancel_step, C::sprint, C::cancel_sprint,
                  C::rate, C::game_time})
        require(cmd.clock(), "clock directive");
    for (C cmd : {C::stop, C::save, C::invalid, C::too_long, C::input_error})
        require(!cmd.clock(), "end batch");
}

CIRCUIT_TEST("tick durations round single precision products and saturate the signed count") {
    using C = ConsoleCommand;
    Pipe pipe;
    Console c(pipe.ends[0]);
    pipe.send("tick step\n");
    require(c.next() == C(C::step, 1), "default step");
    for (const auto kind : {C::step, C::sprint}) {
        const std::string prefix = kind == C::step ? "tick step " : "tick sprint ";
        const auto check = [&](std::string value, std::uint32_t count) {
            pipe.send(prefix + value + '\n');
            require(c.next() == C(kind, count), "tick duration");
        };
        for (const auto* one : {"1", "1.", "1.t", ".5", "0.025s", "0000.5t", ".49999999", "1.45t"})
            check(one, 1);
        check("1.5t", 2);
        check("3.9", 4);
        check("1.25s", 25);
        check("1.9s", 38);
        check("0.01d", 240);
        check("1d", 24000);
        check("2147483520", 2147483520U);
        check("2147483647", INT32_MAX);
        check("4294967296", INT32_MAX);
        check(std::string(38, '9') + "d", INT32_MAX);
        check(std::string(300, '9'), INT32_MAX);
        for (auto* value : {"0", "0s", "-1", "+3", ".49999997", "1e2", "s", ".", "..1", "1..0", "1S", "1T",
                            "1D", "1m", "2t2", "3ss", "3d extra", "stop 42", "inf", "NaN", "1,5"}) {
            pipe.send(prefix + value + '\n');
            require(c.next() == C::invalid, "invalid duration");
        }
        pipe.send(prefix + "." + std::string(200, '0') + "1d\n");
        require(c.next() == C::invalid, "underflow");
    }
}

CIRCUIT_TEST("tick rate accepts bounded fractional rates and rejects incomplete clock directives") {
    using C = ConsoleCommand;
    Pipe pipe;
    Console c(pipe.ends[0]);
    pipe.send("tick rate 1\ntick rate 20.04\n/tick rate 10000\n");
    require(c.next() == C(C::rate, 0, 1) && c.next() == C(C::rate, 0, 20.04f)
            && c.next() == C(C::rate, 0, 10000), "range and fractional rate");
    for (auto* value : {"tick rate", "tick rate .99", "tick rate +1", "tick rate -1", "tick rate 1e2", "tick rate 20t",
                        "tick rate nan", "tick rate inf", "tick rate 10000.1", "tick rate 10001", "tick rate 12 20",
                        "tick freeze now", "tick unfreeze 1", "tick sprint", "time query", "time query gametime 1",
                        "time query daytime", "stop now later", "save-all flush more"}) {
        pipe.send(std::string(value) + '\n');
        require(c.next() == C::invalid, "wrong clock command");
    }
}

CIRCUIT_TEST("a pending step replaces its predecessor and explicit work overrides idle pause") {
    using Control = circuit::app::TickControl;
    using enum Control::Done;
    Control c;
    require(!c.frozen() && c.should_run(true) && !c.should_run(false), "normal pacing");
    require(!c.step(3) && !c.cancel_step() && !c.cancel_sprint(), "no step while running");
    c.freeze(true);
    require(!c.should_run(true) && !c.step(0) && !c.step(UINT32_MAX), "frozen without work");
    require(c.step(9) && c.step(2) && c.remaining() == 2, "replacement");
    require(c.should_run(false) && c.completed() == none && c.remaining() == 1, "one cycle");
    require(c.should_run(false) && c.completed() == step && !c.should_run(true), "completion after the final cycle");
    require(c.completed() == none && !c.cancel_step(), "single completion");
    require(c.step(3) && c.cancel_step() && !c.cancel_step() && !c.should_run(true), "cancel once");
    require(c.step(4), "begin step");
    c.freeze(true);
    require(c.remaining() == 0 && !c.should_run(true), "freeze cancels");
    require(c.step(8), "step before release");
    c.freeze(false);
    require(c.remaining() == 0 && c.should_run(true), "unfreeze cancels");
}

CIRCUIT_TEST("a sprint includes the command tick and restores the state at the latest request") {
    using Control = circuit::app::TickControl;
    using enum Control::Done;
    Control c;
    c.freeze(true);
    for (std::uint32_t count : {1, 2, 39, 99}) {
        require(c.step(9) && c.sprint(count) && !c.step(1) && !c.cancel_step(), "sprint replaces step");
        require(!c.frozen() && c.sprinting() && c.remaining() == count + 1, "running");
        for (std::uint32_t i = 0; i < count; ++i)
            require(c.should_run(false) && c.completed() == none, "sprint progress");
        require(c.remaining() == 1 && c.should_run(false) && c.completed() == sprint, "final advance");
        require(c.frozen() && !c.should_run(true) && !c.cancel_sprint(), "frozen again");
    }
    require(!c.sprint(0) && !c.sprint(UINT32_MAX) && c.sprint(INT32_MAX), "sprint range");
    require(c.remaining() == 2147483648U && c.cancel_sprint() && c.frozen(), "wide remaining count");
    require(c.sprint(3) && c.sprint(5) && c.cancel_sprint() && !c.frozen(), "replace, then cancel");
    require(c.sprint(1) && c.completed() == none && c.completed() == sprint && !c.frozen(), "resume running");
    require(c.sprint(10), "begin sprint");
    c.freeze(true);
    require(c.frozen() && !c.sprinting() && c.remaining() == 0, "freeze aborts sprint immediately");
}

CIRCUIT_TEST("clock pacing preserves the forty tick catch-up limit at different rates") {
    using namespace std::chrono;
    using circuit::app::TickControl;
    using circuit::app::next_tick;
    TickControl c;
    require(c.rate() == 20 && c.period() == 50ms, "default cadence");
    const TickControl::Clock::time_point start{};
    for (float target : {1.f, 20.04f, 99.f, 10000.f}) {
        c.rate(target);
        const auto period = nanoseconds(static_cast<std::int64_t>(1'000'000'000.0 / target));
        require(c.rate() == target && c.period() == period, "retain fractional target");
        require(next_tick(start, start + 41 * period - 1ns, period) == start + period, "short stall");
        require(next_tick(start, start + 41 * period, period) == start + 42 * period, "long stall");
    }
    for (float value : {0.f, .99f, 10001.f, std::numeric_limits<float>::quiet_NaN(),
                        std::numeric_limits<float>::infinity()}) {
        bool refused = false;
        try { c.rate(value); } catch (const std::invalid_argument&) { refused = true; }
        require(refused && c.rate() == 10000 && c.period() == 100us, "invalid target leaves the clock alone");
    }
}

CIRCUIT_TEST("tick time queries use the last hundred completed samples without disturbing the ring") {
    using namespace std::chrono;
    circuit::app::TickTimes samples;
    require(samples.report().count == 0, "empty");
    samples.record(3ms);
    samples.record(1ms);
    const auto first = samples.report();
    require(first.count == 2 && first.mean_ms == 2 && first.p50_ms == 1 && first.p99_ms == 3, "partial");
    for (int i = 100; i >= 1; --i) samples.record(milliseconds(i));
    const auto full = samples.report();
    require(full.count == 100 && full.mean_ms == 50.5 && full.p50_ms == 50 && full.p95_ms == 95 && full.p99_ms == 99,
            "full ring with nearest ranks");
    samples.record(500us);
    const auto last = samples.report();
    require(last.count == 100 && last.p99_ms == 98 && last.p50_ms == 49 && last.mean_ms == 49.505, "replace oldest");
}
