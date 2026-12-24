// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// Official traces of behavior that only the newest rule set has. The files are
// in tests/fixtures/growth/<game version>/; the fixture runner selects a
// release's default rules, so these wrap an engine to run the newest ones.
#include "check.hpp"
#include "fixture_parts.hpp"
#include <circuit/evidence/fixture_runner.hpp>
#include <circuit/gameplay/world_generator.hpp>
#include <circuit/runtime/engine.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::test {

// An engine that runs a release's newest rules whatever rules it is asked for.
// They keep a namespace for entity ids with the world, so the world starts
// from the empty state of the requested rules with one added.
struct NewestWorld {
    std::string biome{};                             // of the whole world; plains without
    gameplay::WorldGenerator::Handle generator{};    // of the release
    std::function<void(const runtime::Engine&)> after{}; // called after each tick
};
inline runtime::EngineFactory newest_rules(runtime::EngineFactory inner, NewestWorld world = {}) {
    return [inner = std::move(inner), world = std::move(world)](const contracts::VersionBundle& requested, std::uint64_t seed,
                                                                const runtime::EngineOptions& given, const gameplay::WorldDump* state) {
        auto options = given;
        if (!world.biome.empty()) options.flat_biome = world.biome;
        options.generator = world.generator;
        const auto newest = contracts::BundleRegistry::select_for_replay(requested.id, contracts::portal_rules);
        require(newest.has_value() && !state, "the release has the newest rules, and the world is new");
        auto start = inner(requested, seed, options, nullptr)->dump();
        start.entity_namespace = entity::Uuid{7, 29};
        return inner(**newest, seed, options, &start);
    };
}

// The newest rules take uses and breaks only from a player who is in the
// world: the fixture runner's joins in survival mode before the first
// tick, high above the scene.
class JoinedExecutor final : public evidence::FixtureExecutor {
public:
    explicit JoinedExecutor(std::unique_ptr<evidence::FixtureExecutor> inner, std::function<void()> after = {})
        : inner_(std::move(inner)), after_(std::move(after)) {}
    void advance(const std::vector<contracts::Command>& commands) override {
        if (joined_) {
            inner_->advance(commands);
            if (after_) after_();
            return;
        }
        joined_ = true;
        constexpr contracts::PlayerKey player{0x636972637569742dULL, 0x627265616b6572ULL};
        std::vector<contracts::Command> all{{0, contracts::PlayerPresence{player, {0.5, 300.0, 0.5}}}, {0, contracts::PlayerMode{player, 0}}};
        all.insert(all.end(), commands.begin(), commands.end());
        inner_->advance(all);
        for (const auto& r : inner_->trace())
            require(r.kind != contracts::TraceKind::command_rejected || r.a != 0, std::format("the player joins (error {})", r.b));
    }
    const std::vector<contracts::TraceRecord>& trace() const override { return inner_->trace(); }
    gameplay::BlockState block(contracts::BlockPos pos) const override { return inner_->block(pos); }
    std::optional<contracts::ItemStack> slot(contracts::BlockPos pos, std::uint8_t slot) const override { return inner_->slot(pos, slot); }
    std::vector<gameplay::Entity> entities() const override { return inner_->entities(); }
    std::optional<std::pair<std::uint8_t, std::uint8_t>> light(contracts::BlockPos pos) const override { return inner_->light(pos); }
    const gameplay::GameData* data() const override { return inner_->data(); }

private:
    std::unique_ptr<evidence::FixtureExecutor> inner_;
    std::function<void()> after_;
    bool joined_ = false;
};

inline evidence::ExecutorFactory newest_executor(runtime::EngineFactory engine, evidence::DataSource data = {}, NewestWorld world = {}) {
    return [engine = std::move(engine), data = std::move(data), world = std::move(world)](const contracts::VersionBundle& bundle, std::uint64_t seed) {
        auto made = std::make_shared<const runtime::Engine*>();
        const runtime::EngineFactory noted = [made, make = newest_rules(engine, world)](const auto& b, std::uint64_t s, const auto& options, const auto* state) {
            auto e = make(b, s, options, state);
            *made = e.get();
            return e;
        };
        return std::make_unique<JoinedExecutor>(evidence::engine_executor(noted, data)(bundle, seed),
                                                world.after ? [made, after = world.after] { after(**made); } : std::function<void()>{});
    };
}

inline evidence::Fixture read_fixture(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const auto f = evidence::parse_fixture(text);
    require(f.has_value(), std::format("{}: {}", path.string(), f ? std::string() : f.error().message));
    return *f;
}

// The biome a scenario sets for its whole area with one `fillbiome` at the
// start, taken out of its actions; the harness's world is the void otherwise.
inline std::string take_biome(evidence::Fixture& f) {
    std::string biome = "minecraft:the_void";
    std::erase_if(f.actions, [&](const evidence::Action& a) {
        if (!a.command.starts_with("fillbiome ")) return false;
        biome = a.command.substr(a.command.rfind(' ') + 1);
        return true;
    });
    return biome;
}

inline bool rolls_loot(const evidence::Fixture& f) { return std::ranges::find(f.mechanisms, "loot") != f.mechanisms.end(); }

} // namespace circuit::test
