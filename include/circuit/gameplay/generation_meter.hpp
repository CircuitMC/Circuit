// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <string_view>

namespace circuit::gameplay {

// Who counts the work of the generators (tools/bench/terrain_bench.cpp). A
// server has none, and a scope then only tests a thread-local pointer.
class GenerationMeter {
public:
    virtual ~GenerationMeter() = default;
    // `owner` tells several passes or fields of one kind apart.
    virtual void enter(std::string_view stage, const void* owner, contracts::ChunkPos pos) = 0;
    virtual void leave() noexcept = 0;
    static inline thread_local constinit GenerationMeter* active = nullptr;

    class Scope {
        GenerationMeter* meter_;
    public:
        Scope(std::string_view stage, const void* owner, contracts::ChunkPos pos) : meter_(active) {
            if (meter_) meter_->enter(stage, owner, pos);
        }
        ~Scope() { if (meter_) meter_->leave(); }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    };
};

} // namespace circuit::gameplay
