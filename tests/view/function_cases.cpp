// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../app/world.hpp"
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>

namespace circuit::test::avatar {
namespace {
namespace fs = std::filesystem;

struct FunctionPack {
    fs::path root, pack;

    FunctionPack() {
        auto path = (fs::temp_directory_path() / "circuit-functions-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "create the temporary pack");
        root = path;
        pack = root / "plain";
        write("pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
    }
    ~FunctionPack() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    void write(const fs::path& file, std::string_view text) const {
        fs::create_directories((pack / file).parent_path());
        std::ofstream out(pack / file, std::ios::binary);
        out << text;
        out.close();
        require(out.good(), "write a temporary resource");
    }
    void add(std::string_view name, std::string_view body) const {
        write(std::format("data/probe/function/{}.mcfunction", name), body);
    }
    std::shared_ptr<const server::ServerData> load(const char* version, std::string_view rules = player_rules) const {
        const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
        auto result = server::load_server_data(bundle, {{}, {pack}});
        require(result.has_value(), result ? "" : result.error());
        return std::make_shared<const server::ServerData>(std::move(*result));
    }
};

CIRCUIT_TEST("local functions expand in caller order and reuse the placement command path") {
    FunctionPack pack;
    pack.add("entry", "  # header\r\n\nsetblock ~1 3 2 stone\r\nfunction probe:dir/child\n"
                      "function probe:dir/child\nfunction tail");
    pack.add("dir/child", "fill ~2 2 ~3 ~ 2 ~3 stone\n");
    pack.write("data/minecraft/function/tail.mcfunction", "setblock 1 3 2 air");
    pack.add("short", "setblock 5 3 2 piston[facing=up]");
    pack.add("version", "setblock 6 3 2 dried_ghast");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) {
            const auto data = pack.load(version, rules);
            Host h(version, rules, nullptr, 1, true, data);
            h.join();
            h.tick();
            const auto chat = h.packet("system_chat");
            h.selected({chat});
            h.command("gamerule maxCommandChainLength 1");
            h.command("function probe:entry");
            h.command("gamerule maxCommandChainLength 65536");
            h.tick();
            require(h.engine->block(level, {0, 2, 3}) == blocks::air(),
                    "an earlier rule change in the same input batch limits the whole chain");
            h.selected({chat});
            const auto first = h.queue.next_admission();
            h.command("function probe:entry");
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto admitted = h.queue.drain();
            const auto feedback = h.selected({chat});
            require(feedback == std::vector<Bytes>{h.wire.system_chat(protocol::nbt::colored_text(
                        "Queued 8 block writes for function probe:entry.", "gray"))}, "one admission response");
            require(admitted.size() == 8, "two calls to the same child and one default-namespace tail");
            const auto check = [&](std::size_t index, BlockPos pos, BlockState block) {
                const auto& write = admitted.at(index);
                require(write.admission == first + index && write.dimension == level &&
                        std::get<SetBlock>(write.body) == SetBlock{pos, block.raw(), {}, rules == player_rules},
                        "preserve each write, including repeated positions and the rules-specific history tag");
            };
            check(0, {1, 3, 2}, blocks::stone());
            for (int i = 0; i != 6; ++i) check(i + 1, {i % 3, 2, 3}, blocks::stone());
            check(7, {1, 3, 2}, blocks::air());

            h.command("function probe:entry");
            h.tick();
            require(h.engine->block(level, {1, 3, 2}) == blocks::air() &&
                    h.engine->block(level, {0, 2, 3}) == blocks::stone() &&
                    h.engine->block(level, {2, 2, 3}) == blocks::stone(), "normal tick applies the admitted chain");
            h.command("function probe:short");
            h.command("function probe:version");
            h.sessions.process(h.network, h.out, *h.engine);
            const auto selected = h.queue.drain();
            require(selected.size() == static_cast<std::size_t>(rules == player_rules) + (h.bundle.protocol == 772),
                    "the selected release and command grammar apply at load time");
            if (rules == player_rules)
                require(std::get<SetBlock>(selected.front().body).state == blocks::piston(Direction::up).raw(),
                        "ordinary omitted-property completion");
        }
    }
}

CIRCUIT_TEST("function loading isolates bad dependencies and refuses invalid calls before admission") {
    FunctionPack pack;
    pack.add("good", "setblock 0 1 3 stone");
    pack.add("bad", "function probe:good\nsay not supported");
    pack.add("caller", "function probe:good\nfunction probe:bad");
    pack.add("unknown", "function probe:good\nfunction probe:no_such_child");
    pack.add("macro", "$setblock $(pos) stone");
    pack.add("slash", "/setblock 0 1 3 stone");
    pack.add("invalid", "setblock 0 1 3 piston[unknown=false]");
    pack.add("wide", "fill 0 0 0 32768 0 0 stone");
    pack.add("out", "setblock 0 320 3 stone");
    pack.add("loop", "function probe:other");
    pack.add("other", "function probe:loop");
    pack.add("recur", "function probe:good\nfunction probe:loop");
    pack.add("not_utf8", std::string("# ") + static_cast<char>(0xff));
    pack.add("zero", std::string(1, '\0'));
    pack.add("long", std::string(1025, '#'));
    pack.add("empty", "  # allowed\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        const auto report = server::describe(*data);
        require(data->functions.size() == 2 && report.contains("functions available: 2") &&
                report.contains("function probe:bad disabled (line 2") && report.contains("recursive function chain"),
                "load reports failures and leaves independent programs available");
        Host h(version, player_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        const auto chat = h.packet("system_chat");
        h.selected({chat});
        const auto first = h.queue.next_admission();
        for (auto id : {"bad", "caller", "unknown", "macro", "slash", "invalid", "wide", "out", "loop", "other", "recur",
                        "not_utf8", "zero", "long", "missing", "../good", "good with data", "GOOd", ""}) {
            h.command(std::string("function probe:") + id);
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            require(h.queue.size() == 0 && h.queue.next_admission() == first && h.selected({chat}).size() == 1, id);
        }
        h.command("function probe:empty");
        h.command("function probe:good");
        h.tick();
        require(h.engine->block(level, {0, 1, 3}) == blocks::stone(), "independent sibling remains executable");

        Host denied(version, player_rules, nullptr, 1, false, data);
        denied.join();
        denied.tick();
        const auto previous = denied.queue.next_admission();
        denied.command("function probe:good");
        denied.sessions.process(denied.network, denied.out, *denied.engine);
        require(!denied.queue.size() && denied.queue.next_admission() == previous, "local commands disabled");
    }
}

CIRCUIT_TEST("function calls bound dependency work, dynamic coordinates, game rules and queue space") {
    FunctionPack pack;
    pack.add("leaf", "setblock 1 3 1 stone");
    pack.add("pair", "function probe:leaf\nfill 0 3 1 ~2 3 1 stone");
    pack.add("spill", "function probe:leaf\nsetblock ~2147483647 3 1 stone");
    pack.add("oversize", "function probe:leaf\nfill 0 3 1 32767 3 1 stone");
    pack.add("depth1", "function probe:leaf");
    for (int i = 2; i <= 32; ++i)
        pack.add(std::format("depth{}", i), std::format("function probe:depth{}", i - 1));
    pack.add("repeat0", "# empty");
    for (int i = 1; i <= 12; ++i)
        pack.add(std::format("repeat{}", i), std::format("function probe:repeat{0}\nfunction probe:repeat{0}", i - 1));
    std::string at_limit;
    for (int i = 0; i < 4096; ++i) at_limit += "function probe:repeat0\n";
    pack.add("exact", at_limit);
    pack.add("excess", at_limit + "function probe:repeat0\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto& wrong = **BundleRegistry::select_for_replay(bundle.protocol == 772 ? "java-1.21.4" : "java-1.21.8",
                                                               player_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(version, identity_rules);
        CommandQueue queue(5, 101);
        queue.admit(SetBlock{{3, 3, 3}, blocks::stone().raw(), {}, true}).value();
        const auto run = [&](std::string_view name, const std::map<std::string, std::int32_t>& rules = {}) {
            return data->functions.enqueue(name, {1, 0, 0}, bundle, data->fingerprint(), rules, queue);
        };
        require(!data->functions.enqueue("probe:leaf", {}, wrong, data->fingerprint(), {}, queue) &&
                !data->functions.enqueue("probe:leaf", {}, legacy, data->fingerprint(), {}, queue) &&
                !data->functions.enqueue("probe:leaf", {}, bundle, "wrong", {}, queue), "reject stale programs");
        require(!run("probe:depth32") && !run("probe:repeat12") && !run("probe:excess"), "depth or instruction limit exceeded");
        require(run("probe:repeat11").value() == 0 && run("probe:exact").value() == 0, "bounded repeated calls");
        require(!run("probe:spill") && !run("probe:oversize"), "no partial effects before a dynamic failure");
        require(!run("probe:pair", {{"maxCommandChainLength", 2}}) &&
                !run("probe:pair", {{"commandModificationBlockLimit", 3}}), "check effective limits on each invocation");
        require(!run("probe:pair") && queue.size() == 1 && queue.next_admission() == 102, "five writes need five free slots");
        require(run("probe:depth31").value() == 1 && queue.next_admission() == 103, "depth 32 is allowed");
        const auto writes = queue.drain();
        require(writes.size() == 2 && writes[0].admission == 101 && writes[1].admission == 102 &&
                std::get<SetBlock>(writes[0].body).pos == BlockPos{3, 3, 3}, "failed calls preserve prior work");
        require(run("probe:pair", {{"maxCommandChainLength", 3}, {"commandModificationBlockLimit", 4}}).value() == 5,
                "all three constraints at equality");
        queue = CommandQueue(5, INT64_MAX);
        require(!run("probe:leaf") && !queue.size(), "admission counter does not wrap at the storage boundary");
    }
}

CIRCUIT_TEST("JSON-only packs preserve saved identity and function changes cannot replace a pending log") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        FunctionPack pack;
        pack.write("data/probe/tags/block/test.json", R"({"values":["minecraft:stone"]})");
        auto config = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        config.version = version;
        config.world = pack.root / "world";
        config.packs.packs.push_back(pack.pack);
        using World = app::World;
        WorldDump expected;
        {
            World initial(config, World::Open::play);
            const auto data = initial.loaded_data();
            // The pre-function SHA-256 of path NUL text NUL, then the
            // short identity of the named pack in this single-pack stack.
            require(data && data->packs && data->packs->packs().at(0).sha256 ==
                        "2029eca89f39d1b049bb5f4218620abcc85dcdbbe783f66f3f58b85c75915aad" &&
                    data->fingerprint() == "data-f8cafa445ec83743" && !data->functions.size() &&
                    !server::describe(*data).contains("functions available:"), "old pure JSON fingerprint and report");
            initial.advance();
            expected = initial.engine().dump();
        }
        {
            World replay(config, World::Open::existing);
            require(replay.engine().dump() == expected, "unchanged JSON stack replays the pending log");
        }
        pack.add("new", "setblock 1 3 1 stone");
        bool refused = false;
        try {
            World changed(config, World::Open::existing);
        } catch (const std::runtime_error& error) {
            refused = std::string_view(error.what()).contains("original data packs");
        }
        require(refused, "the log cannot be recovered with changed directory contents");
        const auto file = pack.pack / "data/probe/function/new.mcfunction";
        fs::rename(file, pack.root / "disabled");
        {
            World original(config, World::Open::existing);
            require(original.engine().dump() == expected, "rejected change preserves the log");
            original.save(original.next_ticket(), World::SavePoint::shutdown);
        }
        fs::rename(pack.root / "disabled", file);
        World updated(config, World::Open::play);
        require(updated.loaded_data()->functions.size() == 1 &&
                updated.loaded_data()->fingerprint() != "data-f8cafa445ec83743", "a clean checkpoint admits a changed pack");
    }
}
} // namespace
} // namespace circuit::test::avatar
