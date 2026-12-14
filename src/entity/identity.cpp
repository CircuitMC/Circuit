// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/entity/identity.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <format>
#include <map>
#include <set>
#include <string_view>

namespace circuit::entity {
namespace {
bool valid_hash(std::string_view hash) {
    return hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == hash.npos;
}
} // namespace

std::expected<void, std::string> validate_identities(const gameplay::WorldDump& world, std::span<const Identity> identities,
                                                      std::span<const contracts::PlayerKey> reserved_players) {
    if (!world.next_entity_id) return std::unexpected("invalid next entity id");
    std::map<contracts::EntityId, contracts::DimensionId> pending;
    std::set<contracts::PlayerKey> players(reserved_players.begin(), reserved_players.end());
    for (const auto& inventory : world.players) players.insert(inventory.player);
    for (const auto& map : world.maps)
        for (const auto& holder : map.holders) players.insert(holder.player);
    for (const auto& level : world.levels) {
        for (const auto& presence : level.presences) players.insert(presence.player);
        for (const auto& block : level.block_entities) players.insert(block.second.viewers.begin(), block.second.viewers.end());
        for (const auto& entity : level.entities) {
            const auto id = entity.id;
            if (!id.value || id.value >= world.next_entity_id)
                return std::unexpected(std::format("invalid entity id {}", id.value));
            const auto [it, added] = pending.emplace(id, level.dimension);
            if (!added)
                return std::unexpected(std::format("duplicate entity {} in {} and {}", id.value,
                                                   dimension_name(it->second), dimension_name(level.dimension)));
        }
    }

    std::map<Uuid, contracts::EntityId> owners;
    for (const auto& [id, uuid] : identities) {
        if (!pending.erase(id)) return std::unexpected(std::format("unknown or repeated entity {}", id.value));
        if (uuid == Uuid{}) return std::unexpected(std::format("zero UUID for entity {}", id.value));
        if (players.contains({uuid.high, uuid.low}))
            return std::unexpected(std::format("entity {} conflicts with player {:016x}{:016x}", id.value, uuid.high, uuid.low));
        const auto [it, added] = owners.emplace(uuid, id);
        if (!added)
            return std::unexpected(std::format("UUID shared by entities {} and {}", it->second.value, id.value));
    }
    if (!pending.empty()) return std::unexpected(std::format("missing UUID for entity {}", pending.begin()->first.value));
    return {};
}

std::expected<IdentityPlan, std::string> plan_format_53(const gameplay::WorldDump& world, const LegacySource& source,
                                                        const std::optional<CommittedTail>& tail, Uuid world_namespace,
                                                        std::span<const contracts::PlayerKey> reserved_players) {
    if (source.format != 53) return std::unexpected("expected a format 53 checkpoint");
    // Keep the accepted history fixed if newer rule sets become executable.
    if ((source.bundle_id != "java-1.21.4" && source.bundle_id != "java-1.21.8") ||
        source.rules_id != "circuit-reference-rules-v12")
        return std::unexpected("unsupported format 53 history");
    const auto bundle = contracts::BundleRegistry::select_for_simulation(source.bundle_id);
    if (!bundle || source.rules_id != (*bundle)->rules->id)
        return std::unexpected("cannot replay the source bundle and rules");
    if (!valid_hash(source.manifest_sha256) || !valid_hash(source.checkpoint_sha256))
        return std::unexpected("missing or malformed source SHA-256");
    if (!tail || tail->manifest_sha256 != source.manifest_sha256)
        return std::unexpected("no independent tail commitment for this manifest");
    if (world.time != tail->tick)
        return std::unexpected(std::format("replayed tick {} differs from committed tick {}", world.time, tail->tick));
    if (world_namespace == Uuid{}) return std::unexpected("missing world namespace");

    IdentityPlan plan{source, world.time, world_namespace, {}};
    for (const auto& level : world.levels)
        for (const auto& entity : level.entities)
            plan.identities.push_back({entity.id, {0x0043697263756974ULL, entity.id.value}});
    std::ranges::sort(plan.identities, {}, &Identity::id);
    if (auto valid = validate_identities(world, plan.identities, reserved_players); !valid)
        return std::unexpected(valid.error());
    return plan;
}

} // namespace circuit::entity
