// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/time.hpp>
#include <compare>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace circuit::gameplay {
struct WorldDump;
}

namespace circuit::entity {

// Persistent identity, independent of the logical id used by the rules and
// of any connection's tracking ids. Preserve both halves on a logical rekey.
struct Uuid {
    std::uint64_t high{}, low{};
    auto operator<=>(const Uuid&) const = default;
};

struct Identity {
    contracts::EntityId id;
    Uuid uuid;
    bool operator==(const Identity&) const = default;
};

// Require one nonzero, unique UUID per stored entity across all levels.
// Include player UUIDs retained outside the dump in reserved_players.
[[nodiscard]] std::expected<void, std::string> validate_identities(
    const gameplay::WorldDump&, std::span<const Identity>, std::span<const contracts::PlayerKey> reserved_players = {});

// Lowercase SHA-256 of the original manifest file and of the actual base
// checkpoint file selected for replay (possibly the fallback), respectively.
struct LegacySource {
    std::uint32_t format{};
    std::string bundle_id, rules_id;
    std::string manifest_sha256, checkpoint_sha256;
    bool operator==(const LegacySource&) const = default;
};

// A durable commitment maintained independently of recovery. A whole final
// record can be missing without the log reader reporting any damage.
struct CommittedTail {
    std::string manifest_sha256;
    contracts::Tick tick{};
};

struct IdentityPlan {
    LegacySource source;
    contracts::Tick tick{};
    Uuid world_namespace;
    std::vector<Identity> identities; // ascending logical id at the migration boundary
    bool operator==(const IdentityPlan&) const = default;
};

// The caller verifies the source files and replays them under their original
// rules before planning. Reuse the same nonzero world namespace on retries.
// This is a preflight only. Never derive UUIDs again after applying the plan.
[[nodiscard]] std::expected<IdentityPlan, std::string> plan_format_53(
    const gameplay::WorldDump&, const LegacySource&, const std::optional<CommittedTail>&, Uuid world_namespace,
    std::span<const contracts::PlayerKey> reserved_players = {});

} // namespace circuit::entity
