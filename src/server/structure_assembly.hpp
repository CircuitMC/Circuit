// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_program.hpp"

namespace circuit::server::jigsaw {
struct Junction {
    contracts::BlockPos other;
    int delta_y;
    int ground_adjust{};
    bool destination_follows_surface{};
};
struct PortalSetup;
struct PortalDraw {
    // The immutable settings live in the same catalogue as the piece.
    const PortalSetup* setup{};
    bool mirror{}, pocket{}, cold{};
};
struct FortressPart {
    unsigned kind{}, depth{};
    std::int32_t erosion{};
    bool chest{};
};
enum class Passage : std::uint8_t {
    hall, cells, left, right, court, ramp, spiral, fork, cache, library,
    gateway, link, entrance, count
};
struct StrongPart {
    Passage room{};
    unsigned depth{}, door{}, detail{};
};
enum class Excavation : std::uint8_t { chamber, passage, crossing, stairs };
struct MinePart {
    Excavation kind{};
    unsigned depth{}, sections{};
    bool mesa{}, raised{}, rail{}, cobweb{};
    std::shared_ptr<const std::vector<gameplay::StructureBox>> entrances{};
};
struct Reef;
struct TemplePart {
    Temple kind{};
    int surface{}, base{}, bottom{};
    unsigned ordinal{};
};
struct Piece {
    const Entry* element;
    TemplateRotation rotation;
    contracts::BlockPos origin;
    gameplay::StructureBox box;
    std::vector<Junction> junctions;
    bool occupied{}; // A resident pair or a reserved device completed decoration.
    PortalDraw portal{};
    // The connector plane is local to each piece when roads project
    // onto a surface. A rigid child inherits the parent's reference.
    int ground_level_delta{1};
    std::optional<FortressPart> fortress{};
    std::optional<StrongPart> stronghold{};
    std::optional<MinePart> mine{};
    std::optional<TemplePart> temple{};
    std::shared_ptr<const Reef> reef{};
    std::int32_t branch{};
    bool overwrite{};
    std::optional<TemplateMirror> reflection{};
    bool footing{};
};
struct Assembly {
    std::vector<Piece> pieces;
    gameplay::StructureBox bounds;
    int ground;
};

// Called at the rotated root's horizontal midpoint. The caller resolves
// the projected origin and biome before any child expansion.
using Site = std::function<std::optional<int>(int, int)>;
// Raw height at a parent socket without a second biome eligibility check.
using SocketSurface = std::function<int(int, int)>;

// The budget covers candidate shuffles, orientations, sockets and pairwise
// collision checks. All work here precedes both column creation and writes.
std::optional<Assembly> assemble(const contracts::VersionBundle&, const Catalog&, const Root&,
                                 contracts::ChunkPos, gameplay::LevelRandom&, std::size_t& budget, const Site& site = {},
                                 std::uint64_t seed = 0, const SocketSurface& surface = {});
} // namespace circuit::server::jigsaw
