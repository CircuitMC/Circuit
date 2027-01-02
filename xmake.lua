set_project("Circuit")
set_version("0.1.0")
set_xmakever("3.0.0")
set_languages("c++23")
add_rules("mode.debug", "mode.release", "mode.asan", "mode.tsan", "mode.ubsan")
-- UndefinedBehaviorSanitizer stops at its first diagnostic, so a completed run
-- has no report.
if is_mode("ubsan") then
    add_cxflags("-fno-sanitize-recover=all")
    add_ldflags("-fno-sanitize-recover=all")
end
-- Light optimization: the tests run several times faster than without any,
-- and compiling takes no longer. Assertions stay on. A debugger that needs
-- every variable wants `xmake f --full_symbols=y`, which turns it off.
if is_mode("debug") and not has_config("full_symbols") then
    set_optimize("fast")
    -- With optimization GCC 13 suspects the storage of an empty std::optional.
    add_cxflags("-Wno-maybe-uninitialized", {force = true})
end
set_warnings("allextra")
-- One rounding for each operation, whatever the target: a compiler may
-- otherwise fuse a product and a sum where the processor can, and the last
-- bit of positions and velocities would depend on it.
add_cxflags("-ffp-contract=off", {force = true})
set_policy("build.fence", true)
-- The key of the object cache does not cover the precompiled headers, so a
-- change inside one could restore an object compiled against the old text.
set_policy("build.ccache", false)

-- Function names and line numbers are enough for back traces and sanitizer
-- reports. Descriptions of types and variables make debug builds many
-- times larger. `xmake f --full_symbols=y` keeps them for a debugger.
option("full_symbols")
    set_default(false)
    set_showmenu(true)
    set_description("Describe types and variables in debug information")
option_end()
if not is_mode("release") and not has_config("full_symbols") then
    add_cxflags("-g1", {force = true})
end
-- The names of large templates fill the debug sections of every object, and
-- the BFD linker keeps them all in memory. Compress them, and link with gold
-- where it is installed: it needs a fraction of the memory and time.
if not is_mode("release") and is_plat("linux") then
    add_cxflags("-gz=zlib", {force = true})
    add_ldflags("-gz=zlib", {force = true})
    if os.isfile("/usr/bin/ld.gold") then
        add_ldflags("-fuse-ld=gold", {force = true})
    end
end

-- PACE, the network library (networking only; the compute scheduler is
-- Circuit's own). An exact release: only the integrator moves it.
local pace_version = "1.2.0"
local pace_configs = {cxxstandard = "cxx23", tls = true, http1 = false, http_client = false, websocket = false, webtransport = false}
-- The recipe builds release objects whatever the consumer's mode is; the
-- current mode's sanitizer is passed to PACE so that its objects are
-- instrumented like Circuit's.
local pace_sanitizer = ({asan = "address", tsan = "thread", ubsan = "undefined"})[get_config("mode") or ""]
if pace_sanitizer then
    pace_configs.cxflags = "-fsanitize=" .. pace_sanitizer .. " -fno-omit-frame-pointer"
        .. (pace_sanitizer == "undefined" and " -fno-sanitize-recover=all" or "")
    pace_configs.ldflags = "-fsanitize=" .. pace_sanitizer
end
add_requires("pace " .. pace_version, {configs = pace_configs})
-- Use the same libcrypto for PACE and Circuit. PACE 1.2 requires
-- APIs absent from the OpenSSL 3.0 headers on some distributions.
add_requires("openssl3 3.5.7", {system = false})
add_requireconfs("pace.openssl3", {system = false, version = "3.5.7", override = true})

add_includedirs("include")
if is_plat("linux") then add_syslinks("pthread") end

-- The large world consumers share a precompiled prefix within each target.
-- Keep other targets and sanitizer builds independent of it.
local function world_headers()
    if is_mode("debug", "release") then
        set_pcxxheader("src/world_pch.hpp")
    end
end

target("circuit_contracts")
    set_kind("static")
    add_files("src/contracts/*.cpp")
target_end()

-- Shared bounded readers. Rule predicates do not depend on packet handling.
target("circuit_codec")
    set_kind("static")
    add_files("src/protocol/codec.cpp", "src/protocol/nbt.cpp")
    add_deps("circuit_contracts")
target_end()

-- Reference rules; executors supply storage and ordering through RuleContext.
target("circuit_gameplay")
    world_headers()
    set_kind("static")
    add_files("src/gameplay/*.cpp")
    add_files("src/gameplay/structure_layout.cpp", "src/gameplay/terrain_trees.cpp",
              {cxflags = "-ffp-contract=off"})
    add_deps("circuit_contracts", "circuit_codec", "circuit_json")
target_end()

target("circuit_entity")
    set_kind("static")
    add_files("src/entity/*.cpp")
    add_deps("circuit_gameplay")
    add_packages("openssl3", {public = true})
target_end()

-- The engine facade (include/circuit/runtime/engine.hpp) and, as it grows,
-- the strict single-threaded runtime behind it.
target("circuit_runtime")
    set_kind("static")
    add_files("src/runtime/*.cpp")
    add_deps("circuit_gameplay", "circuit_entity")
target_end()

-- Shared JSON reader for component saves and authentication.
target("circuit_json")
    set_kind("static")
    add_files("src/auth/json.cpp")
target_end()

-- Java Edition framing, components, packet ids and content tables.
target("circuit_protocol")
    set_kind("static")
    add_files("src/protocol/*.cpp")
    remove_files("src/protocol/codec.cpp", "src/protocol/nbt.cpp")
    add_deps("circuit_codec", "circuit_contracts", "circuit_json")
    add_syslinks("z", {public = true})
target_end()

-- Single-reactor TCP listener and per-connection protocol handling.
target("circuit_net")
    set_kind("static")
    add_files("src/net/*.cpp")
    add_deps("circuit_protocol", "circuit_auth", "circuit_server")
    add_packages("pace", {public = true})
target_end()

-- Login cryptography and offline identities. Session
-- verification returns with the network work on PACE.
target("circuit_auth")
    set_kind("static")
    add_files("src/auth/*.cpp")
    remove_files("src/auth/json.cpp")
    add_deps("circuit_json")
    add_packages("openssl3", {public = true})
target_end()

-- Data packs: the official jar's built-in pack, pack directories and archives.
target("circuit_data")
    set_kind("static")
    add_files("src/data/*.cpp")
    add_deps("circuit_auth", "circuit_contracts")
    add_syslinks("z", {public = true})
    add_packages("openssl3", {public = true})
target_end()

-- Durable storage: checkpoints, the write-ahead log and the world directory.
target("circuit_storage")
    set_kind("static")
    add_files("src/storage/*.cpp")
    add_deps("circuit_protocol", "circuit_gameplay", "circuit_entity")
    add_packages("openssl3", {public = true})
target_end()

-- circuit-trace fixtures: format, content mapping, evaluation and recording.
target("circuit_evidence")
    set_kind("static")
    add_files("src/evidence/*.cpp")
    add_deps("circuit_runtime")
target_end()

-- A test program is every source file of its directory: a new file adds
-- cases with CIRCUIT_TEST (tests/support/check.hpp) and no other file changes.
-- CIRCUIT_SOURCE_DIR locates tests/fixtures from any of them.
target("contract_tests")
    set_kind("binary")
    set_default(false)
    add_files("tests/contracts/*.cpp")
    add_deps("circuit_contracts")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
target_end()

-- Independent sequential reference executor in the vanilla order; the
-- specification of the strict single-threaded runtime. Never linked into a server.
target("circuit_oracle")
    set_kind("static")
    set_default(false)
    add_files("tests/oracle/*.cpp")
    add_deps("circuit_runtime")
target_end()

target("rules_tests")
    set_kind("binary")
    set_default(false)
    add_files("tests/rules/*.cpp")
    add_deps("circuit_oracle")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
target_end()

-- Input preparation shared by the reference benchmark and its regression cases.
target("circuit_bench")
    set_kind("static")
    set_default(false)
    add_files("tools/bench/workload.cpp")
    add_deps("circuit_evidence")
target_end()

-- Keep the timing executable free of instrumentation, including in the
-- oracle. Only the independent resource pass wraps allocation calls.
for _, name in ipairs({"engine_bench", "engine_resources"}) do
    target(name)
        set_kind("binary")
        set_default(false)
        add_files("tools/bench/engine_bench.cpp")
        add_deps("circuit_bench", "circuit_storage")
        if name == "engine_resources" then
            add_files("tools/bench/resources.cpp", "tests/oracle/*.cpp", "src/runtime/*.cpp")
            add_defines("CIRCUIT_BENCH_RESOURCES")
            add_ldflags("-Wl,--wrap=_Znwm,--wrap=_Znam,--wrap=_ZnwmRKSt9nothrow_t", {force = true})
        else
            add_deps("circuit_oracle")
        end
        on_config(function (target)
            target:add("defines", format('CIRCUIT_BENCH_MODE="%s"', get_config("mode")))
        end)
    target_end()
end

-- Engines of a test program that links tests/support/saved_ticks.cpp are made
-- through it, and their worlds are saved and opened again after their ticks.
local saved_ticks = {
    "-Wl,--wrap=_ZN7circuit7runtime21strict_engine_factoryEv",
    "-Wl,--wrap=_ZN7circuit7runtime21server_engine_factoryEv",
    "-Wl,--wrap=_ZN7circuit6oracle21oracle_engine_factoryEv"}

-- The engine under test against the oracle (tests/support/engine_under_test.hpp).
target("simulation_tests")
    world_headers()
    set_kind("binary")
    set_default(false)
    add_files("tests/sim/*.cpp", "tests/support/saved_ticks.cpp")
    add_ldflags(saved_ticks, {force = true})
    add_deps("circuit_oracle", "circuit_bench", "circuit_protocol", "circuit_storage")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
target_end()

target("evidence_tests")
    set_kind("binary")
    set_default(false)
    add_files("tests/evidence/*.cpp")
    add_deps("circuit_evidence", "circuit_oracle")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
    on_run(function (target)
        os.execv(target:targetfile(), {path.join(os.projectdir(), "tests", "fixtures")})
    end)
target_end()

-- What the restructuring keeps of the old server: the data compilers that turn
-- the official jar and data packs into GameData, the synchronized registries,
-- the packet layouts (wire), the block palette and section encoding, and Anvil
-- import and export. The lanes split it by owner.
target("circuit_server")
    world_headers()
    set_kind("static")
    add_files("src/server/*.cpp", "src/view/*.cpp")
    -- Keep the intermediate rounding of generator arithmetic on FMA hosts.
    -- A one-bit change at a density threshold can invalidate a saved column.
    for _, source in ipairs({"spatial_density", "terrain_noise", "density", "density_preset", "surface_column",
                              "biome_source", "aquifer", "ore_*", "carver_*", "feature_*", "flat_tree",
                              "structure_*", "settlement_*", "mine_blocks", "mansion_blocks", "portal_blocks",
                              "ruin_slice", "monument_blocks", "stronghold_blocks", "trial_blocks", "city_blocks"}) do
        add_files("src/server/" .. source .. ".cpp", {cxflags = "-ffp-contract=off"})
    end
    add_deps("circuit_protocol", "circuit_auth", "circuit_evidence", "circuit_storage", "circuit_data")
target_end()

-- One simulation thread with its play sessions, without sockets. The same
-- program counts allocations and takes times: outside a count the wrapped
-- functions only test a thread-local pointer.
target("server_bench")
    set_kind("binary")
    set_default(false)
    add_files("tools/bench/server_bench.cpp", "tools/bench/server_inputs.cpp", "tools/bench/resources.cpp")
    add_ldflags("-Wl,--wrap=_Znwm,--wrap=_Znam,--wrap=_ZnwmRKSt9nothrow_t", {force = true})
    add_deps("circuit_server", "circuit_oracle")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_BENCH_MODE="%s"', get_config("mode")))
    end)
target_end()

-- Single-threaded navigation queries, including reads served by a cursor.
target("path_bench")
    set_kind("binary")
    set_default(false)
    add_files("tools/bench/path_bench.cpp", "tools/bench/resources.cpp")
    add_ldflags("-Wl,--wrap=_Znwm,--wrap=_Znam,--wrap=_ZnwmRKSt9nothrow_t", {force = true})
    add_deps("circuit_entity")
target_end()

-- The generators without a level (tools/bench/terrain_bench.cpp).
target("terrain_bench")
    set_kind("binary")
    set_default(false)
    set_strip("none") -- names for the sampled stacks
    add_files("tools/bench/terrain_bench.cpp", "tools/bench/resources.cpp")
    add_ldflags("-Wl,--wrap=_Znwm,--wrap=_Znam,--wrap=_ZnwmRKSt9nothrow_t", {force = true})
    add_deps("circuit_server")
target_end()

target("anvil_tests")
    set_kind("binary")
    set_default(false)
    add_files("tests/anvil/*.cpp")
    add_deps("circuit_server", "circuit_oracle")
    on_load(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
target_end()

target("protocol_tests")
    set_kind("binary")
    set_default(false)
    add_files("tests/protocol/*.cpp")
    add_deps("circuit_protocol")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
target_end()

target("data_tests")
    set_kind("binary")
    set_default(false)
    add_files("tests/data/*.cpp")
    add_deps("circuit_data")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
target_end()

target("storage_tests")
    set_kind("binary")
    set_default(false)
    add_files("tests/storage/*.cpp")
    add_deps("circuit_storage", "circuit_oracle", "circuit_entity")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
target_end()

target("progress_tests")
    world_headers()
    set_kind("binary")
    set_default(false)
    add_files("tests/progress/*.cpp", "app/config.cpp", "app/server_properties.cpp", "app/world.cpp", "app/fault_repair.cpp")
    add_deps("circuit_server", "circuit_oracle")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
target_end()

target("content_tests")
    world_headers()
    set_kind("binary")
    set_default(false)
    add_files("tests/content/*.cpp", "tests/view/*.cpp", "app/config.cpp", "app/server_properties.cpp", "app/console.cpp", "app/fixtures.cpp", "app/world.cpp", "app/fault_repair.cpp")
    add_files("tests/storage/live/server_recovery.cpp", "tests/storage/live/fault_repair.cpp", "tests/storage/live/held_sync_cases.cpp")
    -- The tests throw from the empty function that every unit calls first.
    add_ldflags("-Wl,--wrap=circuit_unit_started", {force = true})
    add_deps("circuit_server", "circuit_oracle")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
target_end()

-- The offline server and its command-line tools always use strict rules.
target("circuit-server")
    set_kind("binary")
    add_files("app/*.cpp")
    add_deps("circuit_net")
target_end()

-- Random play on a whole saved world beside the oracle (tests/soak/README.md).
-- The program notes the options of the world's engine and where the last
-- exception came from.
target("soak_tests")
    set_kind("binary")
    set_default(false)
    set_strip("none") -- names for the places in a release build
    add_files("tests/soak/*.cpp", "app/config.cpp", "app/server_properties.cpp", "app/world.cpp", "app/fault_repair.cpp")
    add_ldflags("-Wl,--wrap=_ZN7circuit7runtime21server_engine_factoryEv", "-Wl,--wrap=__cxa_throw",
        "-Wl,--wrap=fsync", "-Wl,--wrap=fdatasync", "-Wl,--wrap=syncfs", "-Wl,--wrap=sync_file_range", {force = true})
    add_deps("circuit_server", "circuit_oracle")
    on_config(function (target)
        target:add("defines", format('CIRCUIT_SOURCE_DIR="%s"', os.projectdir()))
    end)
target_end()

-- The server program after a fault inside a tick. The tests are linked with a
-- whole server, whose main() and unit hook they replace.
target("restart_tests")
    set_kind("binary")
    set_default(false)
    add_files("app/*.cpp", "tests/process/*.cpp")
    add_ldflags("-Wl,--wrap=main", "-Wl,--wrap=circuit_unit_started", {force = true})
    add_deps("circuit_net")
target_end()

-- Records, checks and compares circuit-trace fixtures on the oracle
-- (tools/scenario.py, re-recording tests/fixtures/reference).
target("circuit-fixture")
    set_kind("binary")
    add_files("tools/fixture/*.cpp", "app/fixtures.cpp")
    add_deps("circuit_server", "circuit_oracle")
target_end()

-- Writes generated columns for the comparison with an official server
-- (tools/worldgen/README.md).
target("terrain-dump")
    set_kind("binary")
    set_default(false)
    add_files("tools/worldgen/terrain_dump.cpp")
    add_deps("circuit_server")
target_end()

-- The network layer's tests; the first check the PACE package as consumed.
target("net_tests")
    set_kind("binary")
    set_default(false)
    add_files("tests/net/*.cpp")
    -- Observe descriptor exhaustion inside PACE's accept loop in the test process only.
    add_ldflags("-Wl,--wrap=accept4", "-Wl,--wrap=accept", {force = true})
    add_deps("circuit_net")
target_end()

includes("tests/older")
