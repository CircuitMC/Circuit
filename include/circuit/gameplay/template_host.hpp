// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/structure_record.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::gameplay {

// How a structure is put into the world.
struct TemplatePose {
    contracts::BlockPos origin;
    contracts::editor::Mirror mirror{};
    contracts::editor::Rotation rotation{};
};

// Reads and writes the parts of a saved structure that the simulation keeps
// in the save format, and finds the structures of the data packs. Answers
// depend only on the arguments and the immutable packs, so both engines and
// a replay receive the same ones. RuleContext::template_host() hands it to
// the rules; without it only blocks are placed and saved.
class TemplateHost {
public:
    using Handle = std::shared_ptr<const TemplateHost>;
    virtual ~TemplateHost() = default;

    [[nodiscard]] virtual contracts::editor::TemplateHandle find(std::string_view name) const = 0;
    // The contents of a block. No value: Circuit cannot keep them, and the
    // block is placed empty.
    [[nodiscard]] virtual std::optional<BlockEntity> contents(BlockState, const contracts::Blob&) const = 0;
    [[nodiscard]] virtual contracts::Blob save(BlockState, const BlockEntity&) const = 0;
    // An entity without id and UUID, in its place in the world. No value:
    // Circuit cannot keep it, and it is left out.
    [[nodiscard]] virtual std::optional<Entity> actor(contracts::DimensionId, const contracts::editor::Template::Actor&,
                                                      const TemplatePose&, contracts::Tick now) const = 0;
    // A vehicle comes first, its passengers after it.
    [[nodiscard]] virtual contracts::Blob save(contracts::DimensionId, std::span<const Entity* const>) const = 0;
};

} // namespace circuit::gameplay
