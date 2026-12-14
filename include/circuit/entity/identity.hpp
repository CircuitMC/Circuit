// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/time.hpp>
#include <circuit/entity/uuid.hpp>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace circuit::gameplay {
struct WorldDump;
}

namespace circuit::entity {

struct Identity {
    contracts::EntityId id;
    Uuid uuid;
    bool operator==(const Identity&) const = default;

    // At return, take the next global logical id, preserving the saved UUID.
    // The caller commits the new id and advances the counter only on success.
    [[nodiscard]] std::expected<Identity, std::string> rekey(contracts::EntityId next) const;
};

// Use the next global id before advancing the counter. Birth and return
// reject both zero and UINT64_MAX, which has no representable successor.
// SHA-256 of ASCII "Circuit/entity/v1" (no NUL), namespace high and low
// halves (u64 each), first id (u64), then attempt (u32), all big-endian.
// Take the first 128 bits, set UUID version 8 and the RFC variant (10).
// Try 0 through 3 in order. A missing query or four collisions fails.
// The read-only query must include all stored entities and reserved players.
// Commit the first free identity and its reservation together on success.
[[nodiscard]] std::expected<Identity, std::string> birth_identity(
    Uuid world_namespace, contracts::EntityId first, const std::function<bool(Uuid)>& occupied);

// Require one nonzero, unique UUID per stored entity across all levels.
// Include player UUIDs retained outside the dump in reserved_players.
[[nodiscard]] std::expected<void, std::string> validate_identities(
    const gameplay::WorldDump&, std::span<const Identity>, std::span<const contracts::PlayerKey> reserved_players = {});

// Validate the persisted namespace and assignments (including those from
// IdentityPlan) once at restore. Keep this derived index current on births,
// removals and player reservations. Unloads and rekeys leave it unchanged.
[[nodiscard]] std::expected<std::set<Uuid>, std::string> restore_occupied_uuids(
    const gameplay::WorldDump&, Uuid world_namespace, std::span<const Identity>,
    std::span<const contracts::PlayerKey> reserved_players = {});

// A format 54 snapshot carries its assignments directly in the headers.
[[nodiscard]] std::expected<std::set<Uuid>, std::string> restore_occupied_uuids(
    const gameplay::WorldDump&, std::span<const contracts::PlayerKey> reserved_players = {});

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
