// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/data/packs.hpp>
#include <array>
#include <memory>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay { struct BlockEntity; }
namespace circuit::server {
namespace jigsaw { struct SettlementElement; }
enum class TemplateRotation { none, clockwise_90, clockwise_180, counterclockwise_90 };
enum class TemplateMirror { none, left_right, front_back };

enum class TemplatePurpose { literal, rigid_pool, trial_pool };

// The first four directions are east, south, west and north in turn
// order. The two remaining directions are up and down.
// Only a pool may replace a socket with the declared final state. Literal
// template commands continue to reject these block entities.
struct TemplateConnector {
    contracts::BlockPos offset;
    unsigned facing{};
    std::string name, target, pool;
    int selection{}, placement{};
    unsigned top{4};
    bool rollable{};

    [[nodiscard]] unsigned front(TemplateRotation rotation) const noexcept {
        return facing < 4 ? (facing + static_cast<unsigned>(rotation)) % 4 : facing;
    }
    [[nodiscard]] unsigned above(TemplateRotation rotation) const noexcept {
        return top < 4 ? (top + static_cast<unsigned>(rotation)) % 4 : top;
    }
    [[nodiscard]] bool accepts(TemplateRotation rotation, const TemplateConnector& other,
                               TemplateRotation other_rotation) const noexcept {
        const auto face = front(rotation);
        const auto opposite = face < 4 ? (face + 2) % 4 : face ^ 1u;
        return target == other.name && opposite == other.front(other_rotation) &&
               (rollable || above(rotation) == other.above(other_rotation));
    }
};

// The declared size includes cells that must not be overwritten. Keep
// it separately from the writes for preflighting the full range.
struct PreparedTemplate {
    const contracts::BlockPos size;
    [[nodiscard]] std::span<const TemplateConnector> connectors() const noexcept { return connectors_; }
    [[nodiscard]] std::size_t cell_count() const noexcept { return blocks_.size(); }
    // Register all rotations before later features inspect this palette.
    template<class Visitor> void visit_states(Visitor&& visit) const {
        for (const auto& cell : blocks_) {
            for (unsigned i = 0; i < cell.states.size(); ++i) {
                bool first = true;
                for (unsigned j = 0; j < i; ++j) first &= cell.states[i] != cell.states[j];
                if (first) visit(cell.states[i]);
            }
        }
    }

    // Materialize only the requested column. No setblock command can
    // represent an object here, so the spatial writer consumes it directly.
    template<class Visitor> void visit_column(contracts::ChunkPos column, contracts::BlockPos origin,
                                               TemplateRotation rotation, Visitor&& visit) const {
        visit_all(origin,rotation,[&](contracts::BlockPos p, auto state, const auto* object) {
            if (contracts::chunk_of(p) == column) visit(p,state,object);
        });
    }

    // Finalizing processors shuffle the complete ordered template, including
    // air and cells belonging to columns that have not been requested yet.
    template<class Visitor> void visit_all(contracts::BlockPos origin, TemplateRotation rotation, Visitor&& visit) const {
        const auto turn = static_cast<unsigned>(rotation);
        if (turn >= 4 || !contracts::within_border(origin) || origin.y > INT32_MAX - size.y)
            throw std::invalid_argument("invalid jigsaw origin or rotation");
        for (const auto& cell : blocks_) {
            auto p = cell.offset;
            for (unsigned i = 0; i < turn; ++i) p = {-p.z,p.y,p.x};
            p = {p.x+origin.x,p.y+origin.y,p.z+origin.z};
            visit(p,cell.states[turn],cell.object ? objects_.at(cell.object-1).get() : nullptr);
        }
    }
    [[nodiscard]] bool has_objects() const noexcept { return !objects_.empty(); }
    [[nodiscard]] std::optional<contracts::BlockPos> far_corner(
        const contracts::VersionBundle&, contracts::DimensionId, contracts::BlockPos origin,
        TemplateRotation, TemplateMirror) const noexcept;
    [[nodiscard]] std::expected<std::vector<contracts::SetBlock>, std::string> place(
        const contracts::VersionBundle&, contracts::DimensionId, contracts::BlockPos origin,
        TemplateRotation, TemplateMirror) const;

private:
    friend struct jigsaw::SettlementElement;
    struct Block {
        contracts::BlockPos offset;
        std::array<std::uint32_t,4> states;
        std::uint32_t object{};
    };
    PreparedTemplate(contracts::BlockPos extent, std::int32_t version) : size(extent), version_(version) {}
    std::int32_t version_;
    std::vector<Block> blocks_;
    std::vector<std::shared_ptr<const gameplay::BlockEntity>> objects_;
    bool spatial_{};
    std::vector<TemplateConnector> connectors_;
    friend std::expected<PreparedTemplate, std::string> prepare_template(
        const contracts::VersionBundle&, std::string_view, TemplatePurpose);
};

[[nodiscard]] std::expected<PreparedTemplate, std::string> prepare_template(
    const contracts::VersionBundle& bundle, std::string_view compressed,
    TemplatePurpose = TemplatePurpose::literal);

// External entries take precedence, including a malformed replacement.
// Fallback may only use the verified, unfiltered local server archive.
[[nodiscard]] std::expected<PreparedTemplate, std::string> load_template(
    const contracts::VersionBundle&, const data::DataPacks&, std::string_view id,
    TemplatePurpose = TemplatePurpose::literal);

// A structure from the selected external pack. Validate the entire single
// palette, extent and position list before returning any ordered writes.
// The caller owns permission checks, loaded-column checks and admission.
[[nodiscard]] std::expected<std::vector<contracts::SetBlock>, std::string> place_template(
    const contracts::VersionBundle& bundle, std::string_view compressed, contracts::DimensionId level,
    contracts::BlockPos origin, TemplateRotation rotation = TemplateRotation::none,
    TemplateMirror mirror = TemplateMirror::none);
} // namespace circuit::server
