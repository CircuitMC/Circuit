// SPDX-License-Identifier: AGPL-3.0-only
// /debug start and stop, /perf, /jfr and /version. None of them touches the
// world: the two profilers measure the tick rate a client can observe.
#include "sessions.hpp"
#include "command_feedback.hpp"
#include "command_help.hpp"
#include "operation_feedback.hpp"
#include "../server/command_reader.hpp"
#include "../server/server_data.hpp"
#include <format>

namespace circuit::view {
using namespace command_feedback;
namespace {
constexpr auto perf_limit = std::chrono::seconds(10);
}

protocol::nbt::Tag Sessions::profile_reply(TickProfile& profile, std::string_view name) {
    const auto seconds = std::chrono::duration<double>(now_ - profile.start).count();
    const auto ticks = advanced_ - profile.first;
    profile.active = false;
    return typed_arguments(std::format("commands.{}.stopped", name),
                           {Tag::string(std::format("{:.2f}", seconds)), Tag::int_(static_cast<std::int32_t>(ticks)),
                            Tag::string(std::format("{:.2f}", seconds > 0 ? static_cast<double>(ticks) / seconds : 0.))},
                           bundle_.protocol == 772);
}

// The run of /perf ends by itself and then answers whoever started it.
void Sessions::finish_profile(net::Outbox& out) {
    if (!perf_.active || now_ - perf_.start < perf_limit) return;
    const auto reply = profile_reply(perf_, "perf");
    if (!players_.contains(perf_.owner)) return;
    out.send(perf_.owner, wire_.system_chat(reply));
    out.send(perf_.owner, wire_.system_chat(red_line(translated("commands.perf.reportFailed"))));
}

std::vector<Tag> command_feedback::version_reply() {
    constexpr bool modern = true;
    std::vector<Tag> lines;
    // The values of the official release, as its own command prints them.
    lines.push_back(translated("commands.version.header"));
    for (const auto key : {"id", "name"}) lines.push_back(translated(std::format("commands.version.{}", key), strings({"1.21.8"})));
    lines.push_back(numeric_arguments("commands.version.data", {4440}, modern));
    lines.push_back(translated("commands.version.series", strings({"main"})));
    lines.push_back(typed_arguments("commands.version.protocol", {Tag::int_(772), Tag::string("0x304")}, modern));
    lines.push_back(translated("commands.version.build_time", strings({"Thu Jul 17 13:00:57 BST 2025"})));
    lines.push_back(numeric_arguments("commands.version.pack.resource", {64}, modern));
    lines.push_back(numeric_arguments("commands.version.pack.data", {81}, modern));
    lines.push_back(translated("commands.version.stable.yes"));
    return lines;
}

bool Sessions::profile_command(const Player& sender, std::string_view text, net::Outbox& out) {
    const auto root = text.substr(0, text.find(' '));
    const bool modern = bundle_.protocol == 772;
    if (root != "debug" && root != "perf" && root != "jfr" && (root != "version" || !modern)) return false;
    if (!config_.command_help || !operation_commands(*config_.command_help)) return false;
    server::CommandReader in(text);
    const auto say = [&](Tag tag) { out.send(sender.id, wire_.system_chat(std::move(tag))); };
    const auto refuse = [&](std::string_view key) { say(red_line(translated(std::string(key)))); };
    const auto failed = [&] {
        const auto reply = diagnostic(text, command_failure(*in.failure(), modern), modern);
        say(reply.message);
        if (reply.context) say(*reply.context);
        return true;
    };
    if (permission(sender) < (root == "debug" ? 3 : root == "version" ? 2 : 4)) {
        in.fail("command.unknown.command", {}, std::size_t{0});
        return failed();
    }
    if (text == "debug function" || text.starts_with("debug function ")) {
        const auto words = server::command_words(text);
        if (words.size() == 3 && !words[2].starts_with('#') && protocol::valid_identifier(words[2])) {
            const auto name = (words[2].contains(':') ? "" : "minecraft:") + std::string(words[2]);
            if (!config_.data || !config_.data->functions.known(name)) {
                say(red_line(translated("arguments.function.unknown", strings({name}))));
                return true;
            }
        }
        say(protocol::nbt::colored_text("Function tracing is unavailable on this server.", "red"));
        return true;
    }
    (void)in.token();
    if (root == "version") {
        in.finish();
        if (!in.ok()) return failed();
        for (auto& line : command_feedback::version_reply()) say(std::move(line));
        return true;
    }
    in.need();
    const auto verb = in.ok() ? in.literal({"start", "stop"}) : 0;
    if (in.ok()) in.finish();
    if (!in.ok()) return failed();
    const bool start = verb == 0;
    if (root == "jfr") {
        // The flight recorder belongs to the Java runtime, which is absent.
        if (start) refuse("commands.jfr.start.failed");
        else say(red_line(translated("commands.jfr.dump.failed", strings({"Not currently profiling"}))));
        return true;
    }
    auto& profile = root == "perf" ? perf_ : debug_;
    if (start == profile.active) {
        refuse(std::format("commands.{}.{}", root, start ? "alreadyRunning" : "notRunning"));
    } else if (start) {
        profile = {true, sender.id, now_, advanced_};
        say(translated(std::format("commands.{}.started", root)));
    } else {
        say(profile_reply(profile, root));
        // There is no report to save.
        if (root == "perf") refuse("commands.perf.reportFailed");
    }
    return true;
}
} // namespace circuit::view
