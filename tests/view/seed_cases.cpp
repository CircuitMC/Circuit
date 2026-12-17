// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/config.hpp"
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("level-seed interprets decimal strings and hashes complete UTF-16 text on overflow") {
    struct Example {
        std::string_view text;
        std::int64_t expected;
    };
    constexpr Example cases[]{
        {"Circuit-Alpha", 32223802}, {"+000193", 193}, {"-0", 0}, {"-", 45},
        {"-9223372036854775808", INT64_MIN}, {"9223372036854775807", INT64_MAX},
        {"9223372036854775808", -1773151197}, {"-9223372036854775809", 1304595159},
        {"    ABC  ", 64578}, {"  -1800  ", -1800}, {"  aa  bb  ", -1427370912},
        {"世界测试", 625282144}, {"🌳𝄞Beam", -1984895120}, {"١٢٣٤", 1234}, {"１２３", 123},
        {"-3.0", 1391080}, {"A=B:C", 61911407}, {"\\u4e16\\u754c", 649718},
        {"\\ud83c\\udf33\\ud834\\udd1eBeam", -1984895120}, {"\\t+1\\f", 1},
        {"-０００７", -7}, {"a\\u0000b", 93315}, {"+", 43}, {"FB", 2236}, {"Ea", 2236}
    };
    for (auto [text, expected] : cases) {
        const auto config = app::parse_config(std::string("level-seed=") + std::string(text) + "\r\n");
        require(static_cast<std::int64_t>(config.seed) == expected, "complete seed token");
    }
    require(app::parse_config("").seed == 1, "omitting both properties retains the server default");
    require(app::parse_config("seed=-1").seed == UINT64_MAX, "numeric seed retains the full 64 bits");
    (void)app::parse_config("level-seed=");
    (void)app::parse_config("level-seed=   ");
    const auto rejected = [](const std::string& line) {
        try {
            (void)app::parse_config(line);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    for (auto text : {"seed=", "seed=1\nlevel-seed=s", "level-seed=2\nseed=1", "level-seed=\\u7", "level-seed=\\u000j",
                      "level-seed=\\", "level-seed=\xc0\x80", "level-seed=\xed\xa0\x80", "seed=9223372036854775808"})
        require(rejected(text), "reject ambiguous seed settings and invalid encodings");
}

CIRCUIT_TEST("the seed command is private to the enabled local operator and preserves both click formats") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        for (bool enabled : {false, true}) {
            Host h(v, player_rules);
            const bool modern = h.bundle.protocol == 772;
            view::Sessions::Config config{2, 2, 1, 64, 1000, start};
            config.allow_local_commands = enabled;
            config.local_seed = 32223802;
            config.local_command_tree = h.out.share(view::local_command_tree(h.bundle, 1, true));
            view::Sessions sessions(h.bundle, std::move(config), h.queue);
            sessions.restore(h.engine->dump());
            const auto tick = [&] {
                sessions.process(h.network, h.out, *h.engine);
                sessions.prepare_tick(*h.engine);
                h.engine->advance(h.queue.drain());
                sessions.publish(*h.engine, h.out);
                h.out.flush();
            };
            h.join();
            tick();
            const auto joined = h.selected({h.packet("commands")});
            require(joined.size() == 1, "a single declaration");
            if (enabled) {
                require(storage::sha256_hex(joined[0]) == (modern
                    ? "aaffa6af969bed7b17f3743574f0417e3231f075bed3caccadf6438ace088596"
                    : "53f38258ef44c685d3b42cc27e1163017c3dba3c4dae2911d31d1532018161ef"),
                    "the seed literal follows gamerule and precedes setblock");
                require(storage::sha256_hex(view::local_command_tree(h.bundle, {}, true)) == (modern
                    ? "c4a6567e12c7a2f78cb8014cad5dae54f2af1f6656d62adeef9f98845fa8df2d"
                    : "269f8cee144f2cec8108f8e20a55abdb0ece9a2b39de1555988c4db171472262"),
                    "the same declaration without difficulty");
            } else require(joined[0] == h.wire.empty_commands(), "private declaration");
            h.command("seed");
            tick();
            const auto messages = h.selected({h.packet("system_chat")});
            if (enabled) {
                require(messages.size() == 1 && storage::sha256_hex(messages[0]) == (modern
                    ? "e3bd86fae23c9fc7a25fee90c22c7e8dfb9fd670abff27666e805c813dd11fab"
                    : "29a7a6b97f3b1421ebb29a1d82e5927586f98a44aee13f6974316145b05052a7"),
                    "the observed signed seed, clipboard, insertion and hover fields");
            } else require(messages.empty(), "no response without permission");
            h.command("seed 42");
            h.command("seedx");
            tick();
            require(h.selected({h.packet("system_chat")}).empty(), "no assignment or partial match");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar
