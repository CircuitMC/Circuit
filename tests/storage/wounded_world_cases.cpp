// SPDX-License-Identifier: AGPL-3.0-only
// Two worlds of wounded creatures, written by the last revision without the
// attribute record (1b0d20dc): a checkpoint at tick 17 and a log up to tick 43
// in which every creature is hurt twice. The numbers below are that
// revision's own.
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "format_records.hpp"
#include "memory_fs.hpp"
#include <circuit/storage/world_directory.hpp>
#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::test;
namespace storage = circuit::storage;

struct Wounded {
    std::string_view release;
    std::uint64_t digest; // of the state in the checkpoint
};
constexpr std::array worlds{Wounded{"1.21.4", 9591451573321644446ULL}, Wounded{"1.21.8", 8076902124930859898ULL}};
constexpr std::uint64_t wounds_hash = 15334548290027604634ULL; // of the forty wounds in the trace
// In the order of their ids.
constexpr std::array<std::pair<EntityKind, float>, 20> ends{{
    {EntityKind::zombie, 17.8f}, {EntityKind::husk, 17.8f}, {EntityKind::drowned, 17.8f}, {EntityKind::zombified_piglin, 17.8f},
    {EntityKind::skeleton, 17.8f}, {EntityKind::stray, 17.8f}, {EntityKind::bogged, 13.799999f},
    {EntityKind::wither_skeleton, 17.8f}, {EntityKind::spider, 13.799999f}, {EntityKind::cave_spider, 9.799999f},
    {EntityKind::creeper, 17.8f}, {EntityKind::endermite, 5.8f}, {EntityKind::cod, .79999995f}, {EntityKind::cow, 7.7999997f},
    {EntityKind::sheep, 5.8f}, {EntityKind::pig, 7.7999997f}, {EntityKind::chicken, 1.8000001f}, {EntityKind::villager, 17.8f},
    {EntityKind::wolf, 5.8f}, {EntityKind::iron_golem, 97.8f}}};

std::vector<std::byte> read(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    const std::vector<char> raw{std::istreambuf_iterator<char>(in), {}};
    const auto bytes = std::as_bytes(std::span(raw));
    return {bytes.begin(), bytes.end()};
}

float health(const Entity& e) {
    return animal_species(e.kind) ? e.animal_health() : e.undead_family() ? e.undead().health :
           e.fish_family() ? e.fish().health : e.kind == EntityKind::endermite ? e.endermite().health : e.hostile_mob().health;
}

CIRCUIT_TEST("a checkpoint and a log older than the attribute record read as before") {
    for (const auto& w : worlds) {
        const auto prefix = std::format("wounded-{}-", w.release);
        const auto id = std::format("java-{}", w.release);
        MemoryFilesystem fs;
        int files = 0;
        for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/storage")) {
            const auto name = entry.path().filename().string();
            if (!name.starts_with(prefix)) continue;
            fs.write_file("/world/" + name.substr(prefix.size()), read(entry.path())).value();
            ++files;
        }
        require(files == 3, "checkpoint, manifest and log");
        storage::WorldDirectory dir(fs, "/world", id, std::string(portal_rules), circuit::entity::Uuid{161, 83});
        const auto found = dir.recover();
        require(found && *found, found ? "nothing saved" : found.error());
        const auto& [checkpoint, inputs] = std::tie((**found).checkpoint, (**found).inputs);
        require((**found).notes.empty() && checkpoint.state.time == 17 && inputs.size() == 26, "nothing is skipped");
        require(digest(checkpoint.state) == w.digest, "the state has the digest it had");
        const auto again = storage::encode_checkpoint(checkpoint);
        require(!std::ranges::contains(format_markers(again), 323) && storage::decode_checkpoint(again).value() == checkpoint,
                "and is saved without the new marker");

        auto engine = restore_engine(**BundleRegistry::select_for_replay(id, portal_rules), checkpoint.seed, checkpoint.state);
        std::uint64_t wounds = 14695981039346656037ULL;
        int count = 0;
        for (const auto& input : inputs) {
            engine->advance(input.commands);
            for (const auto& r : engine->events()) {
                if (r.kind != TraceKind::animal_environment_hurt) continue;
                for (const auto v : {r.a, r.b, r.c}) wounds = (wounds ^ v) * 1099511628211ULL;
                ++count;
            }
        }
        require(count == 40 && wounds == wounds_hash, std::format("the wounds have their bits: {} {}", count, wounds));
        const auto end = engine->dump();
        const auto& entities = end.level(DimensionId::overworld).entities;
        require(end.time == 43 && entities.size() == ends.size(), "everyone is alive");
        for (std::size_t i = 0; i < ends.size(); ++i)
            require(entities[i].kind == ends[i].first && health(entities[i]) == ends[i].second && entities[i].saved_attributes().empty(),
                    std::format("{} has {}", entity_descriptor(entities[i].kind)->wire_type, health(entities[i])));
    }
}
} // namespace
