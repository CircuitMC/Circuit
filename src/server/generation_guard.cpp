// SPDX-License-Identifier: AGPL-3.0-only
#include "generation_guard.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <atomic>
#include <format>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <utility>

namespace circuit::server {
using contracts::ChunkPos;
using gameplay::Terrain;

namespace {
std::atomic<std::uint64_t> left_out;
} // namespace

std::uint64_t parts_left_out() noexcept { return left_out; }

void SkipLog::operator()(std::string_view part, ChunkPos pos, std::string_view reason) const noexcept try {
    ++left_out;
    const std::lock_guard lock(lock_);
    auto known = std::ranges::find(told_, part, [](const auto& e) { return std::string_view(e.first); });
    if (known == told_.end()) {
        if (told_.size() == limit) return;
        known = told_.emplace(told_.end(), part, 0);
    }
    const auto count = ++known->second;
    auto step = count;
    while (step % 10 == 0) step /= 10;
    if (step != 1) return;
    std::clog << std::format("world generation: {} left out at chunk {} {}: {}{}\n", part, pos.x, pos.z, reason,
                             count == 1 ? "" : std::format(" ({} times so far)", count));
} catch (...) {
    // A message is not worth the world.
}

namespace {
class Guard {
    static constexpr std::size_t kept = 1u << 16;
    Terrain::Handle ground_;
    Terrain::Sample sample_;
    SkipLog log_;
    mutable std::mutex lock_;
    // Columns without this pass. When there are too many to remember, the
    // others are tried again.
    mutable std::set<std::pair<std::int32_t, std::int32_t>> skipped_;
    mutable bool complete_{true};

public:
    Guard(Terrain::Handle ground, Terrain::Sample sample) : ground_(std::move(ground)), sample_(std::move(sample)) {}

    Terrain::Cells column(ChunkPos pos) const {
        const auto fail = [&](const std::exception& e) {
            bool fresh{};
            {
                const std::lock_guard lock(lock_);
                if (skipped_.size() < kept) fresh = skipped_.emplace(pos.x, pos.z).second;
                else complete_ = false;
            }
            if (fresh) log_("a structure or feature pass", pos, e.what());
            return ground_->column(pos);
        };
        try {
            return sample_(pos);
        } catch (const std::invalid_argument& e) {
            return fail(e);
        } catch (const std::out_of_range& e) {
            return fail(e);
        }
    }
    // Adds the fluids, objects or residents of the pass to what is below it.
    template <typename List, typename Run> void list(ChunkPos pos, List& out, Run run) const {
        if (skipped(pos)) return;
        const auto below = out;
        const auto fail = [&](const std::exception& e) {
            log_("a list of a structure or feature pass", pos, e.what());
            out = below;
        };
        try {
            run();
        } catch (const std::invalid_argument& e) {
            fail(e);
        } catch (const std::out_of_range& e) {
            fail(e);
        }
    }

private:
    // The lists follow the cells of the same pass.
    bool skipped(ChunkPos pos) const {
        {
            const std::lock_guard lock(lock_);
            if (skipped_.contains({pos.x, pos.z})) return true;
            if (complete_) return false;
        }
        try {
            (void)sample_(pos);
            return false;
        } catch (const std::invalid_argument&) {
        } catch (const std::out_of_range&) {
        }
        return true;
    }
};
} // namespace

Terrain::Handle guarded_features(const contracts::VersionBundle& bundle, Terrain::Handle ground,
                                 std::vector<gameplay::BlockState> palette, Terrain::Sample sample,
                                 Terrain::InitialFluids fluids, Terrain::InitialBlocks blocks, Terrain::InitialEntities entities,
                                 std::vector<std::string> loot_tables) {
    const auto guard = std::make_shared<const Guard>(ground, std::move(sample));
    if (fluids) fluids = [guard, run = std::move(fluids)](ChunkPos pos, Terrain::FluidUpdates& out) {
        guard->list(pos, out, [&] { run(pos, out); });
    };
    if (blocks) blocks = [guard, run = std::move(blocks)](ChunkPos pos, Terrain::BlockEntities& out) {
        guard->list(pos, out, [&] { run(pos, out); });
    };
    if (entities) entities = [guard, run = std::move(entities)](ChunkPos pos, std::vector<gameplay::Entity>& out, std::int64_t day) {
        guard->list(pos, out, [&] { run(pos, out, day); });
    };
    return Terrain::with_features(bundle, std::move(ground), std::move(palette),
        [guard](ChunkPos pos) { return guard->column(pos); }, std::move(fluids), std::move(blocks), std::move(entities), std::move(loot_tables));
}
} // namespace circuit::server
