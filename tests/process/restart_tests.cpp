// SPDX-License-Identifier: AGPL-3.0-only
// The server program after a fault inside a tick. This test program contains
// the whole server: its main() runs the cases, and with --serve it is
// circuit-server with a fault that the test triggers through a file. The
// server restarts /proc/self/exe, so it stays this program.
#include "../support/check.hpp"
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/runtime/fault.hpp>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern "C" int __real_main(int argc, char** argv);

// The trigger file holds "once" for one fault in a stage, or "item" for a
// fault in every turn of an item from the current tick on. The first such
// fault adds its tick, so that a replay of earlier ticks passes as before.
extern "C" void __wrap_circuit_unit_started(const circuit::runtime::FaultUnit& unit) {
    namespace u = circuit::runtime::unit;
    static const char* const path = std::getenv("CIRCUIT_TEST_FAULT");
    const bool stage = std::holds_alternative<u::LevelStage>(unit.work);
    const auto* entity = std::get_if<u::Entity>(&unit.work);
    const bool item = entity && entity->kind == circuit::gameplay::EntityKind::item;
    if (!path || (!stage && !item) || ::access(path, F_OK) != 0) return;
    std::string kind;
    std::uint64_t from = 0;
    std::ifstream(path) >> kind >> from;
    if (kind == "item" ? !item : !stage) return;
    if (unit.tick < from) return;
    if (kind == "once") ::unlink(path);
    else if (!from) std::ofstream(path) << kind << ' ' << unit.tick;
    throw std::runtime_error("injected");
}

// Hold one real generation sync while the console continues to drive
// ticks. Only the test executable interposes on the system call.
extern "C" int fsync(int fd) {
    const char* trigger = std::getenv("CIRCUIT_TEST_FAULT");
    if (trigger) {
        const auto hold = std::string(trigger) + ".save";
        if (::access(hold.c_str(), F_OK) == 0) {
            char path[4096];
            const auto n = ::readlink(std::format("/proc/self/fd/{}", fd).c_str(), path, sizeof path);
            if (n > 0 && std::string_view(path, n).ends_with(".bin.tmp") &&
                std::string_view(path, n).contains("/gen-")) {
                constexpr char message[] = "test blocked generation sync\n";
                const auto written = ::write(STDERR_FILENO, message, sizeof(message) - 1);
                (void)written;
                while (::access(hold.c_str(), F_OK) == 0) ::usleep(10000);
                if (::access((hold + ".fail").c_str(), F_OK) == 0) {
                    errno = EIO;
                    return -1;
                }
            }
        }
    }
    return static_cast<int>(::syscall(SYS_fsync, fd));
}

namespace {
using namespace circuit;
using namespace std::chrono_literals;
using test::require;
using protocol::Bytes;
using protocol::Writer;
using Clock = std::chrono::steady_clock;
constexpr auto patience = 90s;

struct Temp {
    std::filesystem::path path;
    Temp() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-restart-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create a temporary directory");
        path = name;
    }
    ~Temp() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

class Server {
public:
    Server(const Temp& directory, std::string_view version, std::vector<std::string> options, bool saved = true,
           std::string_view settings = {})
        : trigger_(directory.path / "fault") {
        const auto config = directory.path / "server.properties";
        std::ofstream(config) << "game-version=" << version
                              << "\nonline-mode=false\nport=0\ncompression-threshold=-1\npause-when-empty-seconds=0\n"
                                 "allow-local-commands=true\nplayer-rules=v15\nentity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\n" << settings;
        std::vector<std::string> args{"circuit-server", "--serve", "--console", "--config", config.string()};
        if (saved) args.insert(args.end(), {"--world", (directory.path / "world").string()});
        args.insert(args.end(), options.begin(), options.end());
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        ::unsetenv("CIRCUIT_FAULT_RESTARTS");
        ::setenv("CIRCUIT_TEST_FAULT", trigger_.c_str(), 1);
        int out[2], in[2];
        require(::pipe2(out, O_CLOEXEC) == 0 && ::pipe2(in, O_CLOEXEC) == 0, "pipes");
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, in[0], 0);
        posix_spawn_file_actions_adddup2(&actions, out[1], 1);
        posix_spawn_file_actions_adddup2(&actions, out[1], 2);
        const auto result = ::posix_spawn(&pid_, "/proc/self/exe", &actions, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        ::close(in[0]);
        ::close(out[1]);
        input_ = in[1];
        output_ = out[0];
        require(result == 0, "start the server");
    }
    ~Server() {
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            ::waitpid(pid_, nullptr, 0);
        }
        ::close(input_);
        ::close(output_);
    }
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // The next line of the log that contains the text. Skips the others.
    std::string line(std::string_view text) {
        const auto until = Clock::now() + patience;
        for (;;) {
            while (const auto next = take()) {
                log_ += *next + '\n';
                if (next->contains(text)) return *next;
            }
            if (!fill(until)) throw std::runtime_error(std::format("no line with \"{}\" in:\n{}", text, log_));
        }
    }
    struct Serving {
        std::uint16_t port{};
        std::uint64_t tick{};
    };
    Serving serving() {
        const auto text = line("Serving java-");
        const auto colon = text.rfind(':'), tick = text.rfind(" tick ");
        return {static_cast<std::uint16_t>(std::stoul(text.substr(colon + 1))), std::stoull(text.substr(tick + 6))};
    }
    void fault(std::string_view kind) const {
        const auto next = trigger_.string() + ".new";
        std::ofstream(next) << kind;
        std::filesystem::rename(next, trigger_);
    }
    void command(std::string text) const {
        text += '\n';
        require(::write(input_, text.data(), text.size()) == static_cast<ssize_t>(text.size()), "write to the console");
    }
    void stop() const { ::kill(pid_, SIGTERM); }
    // Reads the rest of the log. The exit status of the first process: a
    // restart keeps the process.
    int exit_status() {
        const auto until = Clock::now() + patience;
        while (fill(until)) {}
        require(Clock::now() < until, "the server ends:\n" + log_ + rest_);
        log_ += std::exchange(rest_, {});
        int status{};
        require(::waitpid(pid_, &status, 0) == pid_, "wait for the server");
        pid_ = 0;
        require(WIFEXITED(status), "the server exits:\n" + log_);
        return WEXITSTATUS(status);
    }
    [[nodiscard]] const std::string& log() const { return log_; }

private:
    std::optional<std::string> take() {
        const auto end = rest_.find('\n');
        if (end == std::string::npos) return {};
        auto out = rest_.substr(0, end);
        rest_.erase(0, end + 1);
        return out;
    }
    bool fill(Clock::time_point until) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
        pollfd ready{output_, POLLIN, 0};
        if (left <= 0 || ::poll(&ready, 1, static_cast<int>(left)) <= 0) return false;
        char data[4096];
        const auto n = ::read(output_, data, sizeof(data));
        if (n <= 0) return false;
        rest_.append(data, static_cast<std::size_t>(n));
        return true;
    }

    std::filesystem::path trigger_;
    pid_t pid_{};
    int input_{-1}, output_{-1};
    std::string rest_, log_;
};

// An offline client that enters the world and then only reads.
class Client {
public:
    Client(std::uint16_t port, std::string_view version) : protocol_(version == "java-1.21.4" ? 769 : 772) {
        sockaddr_in peer{};
        peer.sin_family = AF_INET;
        peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        peer.sin_port = htons(port);
        require(::connect(fd_, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) == 0, "connect");
        send(Writer().varint(0).varint(protocol_).string("localhost").u16(port).varint(2));
        send(Writer().varint(0).string("Steve").uuid({42, 7}));
        require(next().value().at(0) == std::byte{2}, "login success");
        send(Writer().varint(3));
        send(Writer().varint(0).string("en_us").i8(2).varint(0).boolean(true).u8(0x7f).varint(1).boolean(false).boolean(true).varint(0));
        for (;;) {
            const auto packet = next();
            require(packet.has_value(), "configuration continues");
            if (packet->at(0) == std::byte{14})
                send(Writer().varint(7).varint(1).string("minecraft").string("core").string(version.substr(5)));
            if (packet->at(0) == std::byte{3}) break;
        }
        send(Writer().varint(3));
        require(next().has_value(), "the first play packet");
    }
    ~Client() { ::close(fd_); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    void command(std::string_view text) const { send(Writer().varint(protocol_ == 769 ? 5 : 6).string(text)); }
    // The packet that holds the text.
    std::string wait_for(std::string_view text) {
        for (;;) {
            const auto packet = next();
            require(packet.has_value(), "the connection stays open");
            std::string content(reinterpret_cast<const char*>(packet->data()), packet->size());
            if (content.contains(text)) return content;
        }
    }
    void wait_closed() {
        while (next()) {}
    }

private:
    void send(const Writer& packet) const {
        const auto data = protocol::encode_frame(packet.bytes());
        require(::send(fd_, data.data(), data.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(data.size()), "send");
    }
    // Empty once the server has closed the connection.
    std::optional<Bytes> next() {
        for (;;) {
            std::size_t size = 0, at = 0;
            bool complete = false;
            while (at < buffer_.size() && at < 3 && !complete) {
                size |= (std::to_integer<std::size_t>(buffer_[at]) & 0x7f) << (7 * at);
                complete = !std::to_integer<int>(buffer_[at++] & std::byte{0x80});
            }
            if (complete && buffer_.size() >= at + size) {
                const auto first = buffer_.begin() + static_cast<std::ptrdiff_t>(at);
                Bytes out(first, first + static_cast<std::ptrdiff_t>(size));
                buffer_.erase(buffer_.begin(), first + static_cast<std::ptrdiff_t>(size));
                return out;
            }
            pollfd ready{fd_, POLLIN, 0};
            require(::poll(&ready, 1, 60000) == 1, "the server answers or closes");
            std::byte data[65536];
            const auto n = ::recv(fd_, data, sizeof(data), 0);
            if (n <= 0) return {};
            buffer_.insert(buffer_.end(), data, data + n);
        }
    }

    int protocol_;
    int fd_{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    Bytes buffer_;
};

constexpr std::string_view versions[]{"java-1.21.4", "java-1.21.8"};

std::uint64_t fault_tick(const std::string& line) {
    const auto at = line.find("FAULT tick ");
    require(at != std::string::npos, line);
    return std::stoull(line.substr(at + 11));
}
} // namespace

CIRCUIT_TEST("the server restarts three times after faults and then stays down") {
    for (const auto version : versions) {
        const Temp directory;
        std::uint64_t last{};
        {
            Server server(directory, version, {});
            auto up = server.serving();
            for (int i = 1; i <= 4; ++i) {
                server.fault("once");
                const auto line = server.line("FAULT ");
                last = fault_tick(line);
                require(last > up.tick && line.contains("injected") && line.contains("the chunk stage of "), line);
                if (i == 4) break;
                require(server.line("FAULT ") == std::format("FAULT restart {} of 3", i), "restart " + std::to_string(i));
                up = server.serving();
                require(up.tick == last, std::format("tick {} was in the log, but the server resumed at {}", last, up.tick));
            }
            require(server.line("FAULT ").contains("stays down"), "the limit");
            require(server.exit_status() == 1, "a fault is a failure");
            require(!server.log().contains("Repair"), "nothing was removed:\n" + server.log());
        }
        Server again(directory, version, {});
        require(again.serving().tick == last, "the world opens after the last fault");
        again.stop();
        require(again.exit_status() == 0, "a clean stop");
    }
}

CIRCUIT_TEST("the server does not restart after a fault with on-fault stop or without a saved world") {
    for (const auto version : versions)
        for (const bool saved : {true, false}) {
            const Temp directory;
            Server server(directory, version, saved ? std::vector<std::string>{"--on-fault", "stop"} : std::vector<std::string>{}, saved);
            (void)server.serving();
            server.fault("once");
            require(server.line("FAULT ").contains("injected"), "the report");
            require(server.exit_status() == 1 && !server.log().contains("FAULT restart"), "no restart:\n" + server.log());
        }
}

CIRCUIT_TEST("a restart closes the connections and the same player can come back") {
    for (const auto version : versions) {
        const Temp directory;
        Server server(directory, version, {});
        auto up = server.serving();
        {
            Client player(up.port, version);
            server.fault("once");
            player.wait_closed();
        }
        require(server.line("FAULT ").contains("injected"), "the report");
        up = server.serving();
        {
            Client player(up.port, version);
            server.stop();
            player.wait_closed();
        }
        require(server.exit_status() == 0, "a clean stop:\n" + server.log());
    }
}

CIRCUIT_TEST("a restart keeps its port while a client was connected") {
    for (const auto version : versions) {
        const Temp directory;
        std::uint16_t port{};
        {
            Server probe(directory, version, {}, false);
            port = probe.serving().port;
            probe.stop();
            require(probe.exit_status() == 0, "find a free port");
        }
        Server server(directory, version, {"--port", std::to_string(port)});
        require(server.serving().port == port, "the port");
        Client player(port, version);
        server.fault("once");
        // The client still holds its end when the server binds again.
        require(server.serving().port == port, "bound again");
        server.stop();
        require(server.exit_status() == 0, "a clean stop");
    }
}

CIRCUIT_TEST("a restart removes the entity that fails and goes on") {
    for (const auto version : versions) {
        const Temp directory;
        Server server(directory, version, {});
        const auto up = server.serving();
        {
            Client player(up.port, version);
            player.command("summon minecraft:item 2.5 -59 2.5 {Item:{id:\"minecraft:stone\",count:5}}");
            // The item is part of a completed tick before its turns fail.
            // Otherwise the withdrawn input would take it along.
            player.wait_for("commands.summon.success");
            server.fault("item");
            player.wait_closed();
        }
        const auto report = server.line("FAULT ");
        require(report.contains("the turn of minecraft:item") && report.contains(" at 2.5"), report);
        require(server.line("FAULT ") == "FAULT restart 1 of 3", "one restart");
        const auto line = server.line("Repair: ");
        require(line.starts_with("FAULT tick ") && line.contains("removed the entity minecraft:item") && line.contains("5 minecraft:stone"), line);
        (void)server.serving();
        // The console still reads the same input.
        server.command("stop");
        require(server.exit_status() == 0, "a clean stop:\n" + server.log());
    }
}

CIRCUIT_TEST("a killed server comes back from the save before a damaged one") {
    for (const auto version : versions) {
        const Temp directory;
        std::uint64_t last{};
        {
            Server server(directory, version, {}, true, "autosave-ticks=20\nlog-sync-ticks=1\n");
            const auto up = server.serving();
            Client player(up.port, version);
            player.command("setblock 3 -59 3 minecraft:gold_block");
            player.wait_for("commands.setblock.success");
            // Killed right after a save, whether or not its check is done.
            server.command("save-all");
            const auto line = server.line("Saved at tick ");
            last = std::stoull(line.substr(line.rfind(' ') + 1));
        }
        std::filesystem::path newest;
        for (const auto& entry : std::filesystem::directory_iterator(directory.path / "world"))
            if (entry.path().filename().string().starts_with("gen-")) newest = std::max(newest, entry.path());
        std::ofstream(newest, std::ios::binary | std::ios::trunc) << "damaged";
        Server again(directory, version, {});
        (void)again.line("world recovery: ");
        const auto up = again.serving();
        require(up.tick >= last, std::format("resumed at {} after a save at {}", up.tick, last));
        Client player(up.port, version);
        player.command("execute if block 3 -59 3 minecraft:gold_block run say intact");
        player.wait_for("intact");
        again.stop();
        require(again.exit_status() == 0, "a clean stop:\n" + again.log());
        require(!again.log().contains("cannot be used"), again.log());
    }
}

CIRCUIT_TEST("a stop drains a blocked save and never announces a failed sync") {
    for (bool fail : {false, true}) {
        const Temp directory;
        Server server(directory, versions[1], {}, true, "autosave-ticks=20\nlog-sync-ticks=1\n");
        const auto start = server.serving();
        server.command("tick freeze");
        (void)server.line("Ticking frozen");
        const auto hold = directory.path / "fault.save";
        std::ofstream(hold) << "hold";
        server.command("save-all");
        (void)server.line("test blocked generation sync");
        server.command("tick step 20");
        const auto stepped = server.line("Stepped to tick ");
        const auto tick = std::stoull(stepped.substr(stepped.rfind(' ') + 1));
        require(tick >= start.tick + 20 && server.log().contains("Skipping autosave"), "ticks keep committing");
        server.command("save-all");
        (void)server.line("Save deferred until the current save finishes");
        server.command("stop");
        (void)server.line("Waiting for world save");
        require(!server.log().contains("Saved at tick"), "no premature success");
        if (fail) std::ofstream(directory.path / "fault.save.fail") << "fail";
        std::filesystem::remove(hold);
        const auto code = server.exit_status();
        require(code == (fail ? 1 : 0), server.log());
        require(server.log().contains("Stopped at tick") != fail, server.log());
        if (fail) require(server.log().contains("failed: fsync"), server.log());
        Server again(directory, versions[1], {});
        require(again.serving().tick >= tick, "every synced turn survived");
        again.stop();
        require(again.exit_status() == 0, "reopened world stops");
    }
}

CIRCUIT_TEST("a stuck shutdown sync ends the process unsuccessfully within the deadline") {
    const Temp directory;
    Server server(directory, versions[0], {});
    (void)server.serving();
    std::ofstream(directory.path / "fault.save") << "hold";
    server.command("stop");
    (void)server.line("test blocked generation sync");
    require(server.exit_status() == 1, "failed shutdown");
    require(server.log().contains("timed out") && !server.log().contains("Stopped at tick"), server.log());
    std::filesystem::remove(directory.path / "fault.save");
    Server again(directory, versions[0], {});
    (void)again.serving();
    again.stop();
    require(again.exit_status() == 0, "reopen after deadline");
}

// As recorded in tools/probe/topics/admin/controls on both releases.
CIRCUIT_TEST("operators read what the console does to the clock and the saves") {
    for (const auto version : versions) {
        const Temp directory;
        Server server(directory, version, {});
        const auto up = server.serving();
        server.command("op Steve");
        Client player(up.port, version);
        // In this order. Refusals and queries, here between two changes, are not told.
        const auto after = [&](std::string_view command, std::initializer_list<std::string_view> keys) {
            server.command(std::string(command));
            for (const auto key : keys) {
                const auto line = player.wait_for("chat.type.admin");
                require(line.contains(key) && line.contains("Server"), std::format("{} after {}", key, command));
            }
        };
        after("save-off", {"commands.save.disabled"});
        after("save-off\ntick query\ntick step 3\ntick step stop\ntick sprint stop\ntick freeze", {"commands.tick.status.frozen"});
        after("tick step 3", {"commands.tick.step.success"});
        after("tick step 2000000000", {"commands.tick.step.success"});
        after("tick step stop", {"commands.tick.step.stop.success"});
        after("tick sprint 4", {"commands.tick.status.sprinting", "commands.tick.sprint.report"});
        after("tick sprint 2000000000", {"commands.tick.status.sprinting"});
        player.command("say turn");
        player.wait_for("turn");
        after("tick sprint stop", {"commands.tick.sprint.report", "commands.tick.sprint.stop.success"});
        after("tick unfreeze", {"commands.tick.status.running"});
        after("tick rate 30", {"commands.tick.rate.success"});
        after("save-on", {"commands.save.enabled"});
        after("save-on\nsave-all", {"commands.save.success"});
        server.stop();
        require(server.exit_status() == 0, "a clean stop:\n" + server.log());
    }
}

// The first line runs the tick that fails, and the second one was read with it.
CIRCUIT_TEST("a restart keeps the console input that was already read") {
    for (const auto version : versions) {
        const Temp directory;
        Server server(directory, version, {});
        (void)server.serving();
        server.command("tick freeze");
        (void)server.line("Ticking frozen");
        server.fault("once");
        server.command("tick step 1\nseed\nstop");
        require(server.line("FAULT ").contains("injected"), "the report");
        (void)server.serving();
        (void)server.line("Seed: ");
        require(server.exit_status() == 0 && server.log().contains("Stopped at tick"), "a clean stop:\n" + server.log());
    }
}

extern "C" int __wrap_main(int argc, char** argv) {
    if (argc > 1 && std::string_view(argv[1]) == "--serve") return __real_main(argc, argv);
    std::signal(SIGPIPE, SIG_IGN);
    circuit::test::Suite suite("restart_tests");
    return suite.finish();
}
