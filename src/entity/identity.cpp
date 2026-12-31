// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/entity/identity_index.hpp>
#include <stdexcept>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <openssl/sha.h>
#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <set>
#include <string_view>

namespace circuit::entity {
namespace {
bool valid_hash(std::string_view hash) {
    return hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == hash.npos;
}

bool allocatable(contracts::EntityId id) {
    return id.value != 0 && id.value != UINT64_MAX;
}

std::expected<Uuid, std::string> candidate(Uuid world_namespace, contracts::EntityId first, std::uint32_t attempt) {
    constexpr std::string_view domain = "Circuit/entity/v1";
    std::array<unsigned char, domain.size() + 8 * 3 + 4> input{};
    auto out = std::ranges::copy(domain, input.begin()).out;
    const auto append = [&](auto value) {
        for (auto i = sizeof(value); i > 0; --i)
            *out++ = static_cast<unsigned char>(value >> (8 * (i - 1)));
    };
    append(world_namespace.high);
    append(world_namespace.low);
    append(first.value);
    append(attempt);

    std::array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
    if (!SHA256(input.data(), input.size(), hash.data())) return std::unexpected("entity UUID digest failed");
    hash[6] = (hash[6] & 0x0f) | 0x80;
    hash[8] = (hash[8] & 0x3f) | 0x80;
    Uuid uuid;
    for (int i = 0; i < 8; ++i) {
        uuid.high = (uuid.high << 8) | hash[i];
        uuid.low = (uuid.low << 8) | hash[i + 8];
    }
    return uuid;
}

struct Reservations {
    std::set<Uuid> players, mobs;
};

Reservations reservations(const gameplay::WorldDump& world, std::span<const contracts::PlayerKey> reserved_players) {
    References refs;
    refs.add(world);
    Reservations result{{refs.players.begin(), refs.players.end()}, {refs.mobs.begin(), refs.mobs.end()}};
    for (const auto& inventory : world.players) result.players.insert({inventory.player.hi, inventory.player.lo});
    for (auto key : reserved_players) result.players.insert({key.hi, key.lo});
    return result;
}

std::expected<std::set<Uuid>, std::string> collect_occupied(
    const gameplay::WorldDump& world, std::span<const Identity> identities,
    std::span<const contracts::PlayerKey> reserved_players, Reservations* separate = nullptr) {
    if (!world.next_entity_id) return std::unexpected("invalid next entity id");
    if (world.entity_namespace == Uuid{}) return std::unexpected("missing world namespace");
    struct Saved {
        contracts::DimensionId dimension;
        Uuid uuid;
    };
    std::map<contracts::EntityId, Saved> pending;
    auto refs = reservations(world, reserved_players);
    auto& players = refs.players;
    for (auto id : refs.mobs)
        if (players.contains(id)) return std::unexpected("projectile mob owner conflicts with a player");
    for (const auto& level : world.levels) {
        for (const auto& entity : level.entities) {
            const auto id = entity.id;
            if (!id.value || id.value >= world.next_entity_id)
                return std::unexpected(std::format("invalid entity id {}", id.value));
            if (!world.entity_namespace && entity.uuid != Uuid{}) return std::unexpected("UUID without a world namespace");
            if ((entity.kind == gameplay::EntityKind::trident || entity.kind == gameplay::EntityKind::arrow ||
                 entity.kind == gameplay::EntityKind::splash) &&
                !entity.matches_kind()) return std::unexpected("missing projectile payload");
            const auto [it, added] = pending.emplace(id, Saved{level.dimension, entity.uuid});
            if (!added)
                return std::unexpected(std::format("duplicate entity {} in {} and {}", id.value,
                                                   dimension_name(it->second.dimension), dimension_name(level.dimension)));
        }
    }

    std::set<Uuid> entities;
    for (const auto& [id, uuid] : identities) {
        const auto saved = pending.extract(id);
        if (!saved) return std::unexpected(std::format("unknown or repeated entity {}", id.value));
        if (world.entity_namespace && saved.mapped().uuid != uuid)
            return std::unexpected(std::format("UUID differs from stored entity {}", id.value));
        if (uuid == Uuid{}) return std::unexpected(std::format("zero UUID for entity {}", id.value));
        if (players.contains(uuid))
            return std::unexpected(std::format("entity {} conflicts with player {:016x}{:016x}", id.value, uuid.high, uuid.low));
        if (!entities.insert(uuid).second) {
            const auto owner = std::ranges::find(identities, uuid, &Identity::uuid);
            return std::unexpected(std::format("UUID shared by entities {} and {}", owner->id.value, id.value));
        }
    }
    if (!pending.empty()) return std::unexpected(std::format("missing UUID for entity {}", pending.begin()->first.value));
    for (const auto& player : world.players) {
        for (const auto& perched : player.shoulders) {
            if (!world.entity_namespace || perched.uuid == Uuid{} || players.contains(perched.uuid) ||
                !entities.insert(perched.uuid).second)
                return std::unexpected("invalid or occupied shoulder UUID");
        }
        for (const auto& parked : player.saved_boat) {
            if (!world.entity_namespace || parked.uuid == Uuid{} || players.contains(parked.uuid) ||
                !entities.insert(parked.uuid).second)
                return std::unexpected("invalid or occupied RootVehicle UUID");
        }
        for (const auto& pearl : player.pearls) {
            if (!world.entity_namespace || pearl.uuid == Uuid{} || players.contains(pearl.uuid) ||
                !entities.insert(pearl.uuid).second)
                return std::unexpected("invalid or occupied saved pearl UUID");
        }
    }
    if (separate) {
        *separate = std::move(refs);
    } else {
        entities.merge(players);
        entities.merge(refs.mobs);
    }
    return entities;
}
} // namespace

std::expected<Identity, std::string> Identity::rekey(contracts::EntityId next) const {
    if (!id.value || uuid == Uuid{}) return std::unexpected("invalid saved identity");
    if (!allocatable(next) || next <= id) return std::unexpected("invalid return id");
    return Identity{next, uuid};
}

std::expected<Identity, std::string> birth_identity(
    Uuid world_namespace, contracts::EntityId first, const std::function<bool(Uuid)>& occupied) {
    if (world_namespace == Uuid{}) return std::unexpected("missing world namespace");
    if (!allocatable(first)) return std::unexpected("invalid or exhausted entity id");
    if (!occupied) return std::unexpected("missing UUID occupancy query");
    for (std::uint32_t attempt = 0; attempt < 4; ++attempt) {
        const auto uuid = candidate(world_namespace, first, attempt);
        if (!uuid) return std::unexpected(uuid.error());
        if (!occupied(*uuid)) return Identity{first, *uuid};
    }
    return std::unexpected("entity UUID candidates exhausted");
}

std::expected<void, std::string> validate_identities(const gameplay::WorldDump& world, std::span<const Identity> identities,
                                                      std::span<const contracts::PlayerKey> reserved_players) {
    if (auto occupied = collect_occupied(world, identities, reserved_players); !occupied)
        return std::unexpected(occupied.error());
    return {};
}

std::expected<std::set<Uuid>, std::string> restore_occupied_uuids(
    const gameplay::WorldDump& world, Uuid world_namespace, std::span<const Identity> identities,
    std::span<const contracts::PlayerKey> reserved_players) {
    if (world_namespace == Uuid{}) return std::unexpected("missing world namespace");
    if (world.entity_namespace && *world.entity_namespace != world_namespace)
        return std::unexpected("world namespace mismatch");
    return collect_occupied(world, identities, reserved_players);
}

namespace {
std::expected<std::set<Uuid>, std::string> restore_state(
    const gameplay::WorldDump& world, std::span<const contracts::PlayerKey> reserved_players, Reservations* separate) {
    if (!world.entity_namespace) return std::unexpected("missing world namespace");
    std::vector<Identity> identities;
    for (const auto& level : world.levels)
        for (const auto& entity : level.entities)
            identities.push_back({entity.id, entity.uuid});
    return collect_occupied(world, identities, reserved_players, separate);
}
} // namespace

std::expected<std::set<Uuid>, std::string> restore_occupied_uuids(
    const gameplay::WorldDump& world, std::span<const contracts::PlayerKey> reserved_players) {
    return restore_state(world, reserved_players, nullptr);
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

    if (world.has_entity_identity()) return std::unexpected("format 53 cannot contain persistent entity identities");
    IdentityPlan plan{source, world.time, world_namespace, {}};
    for (const auto& level : world.levels)
        for (const auto& entity : level.entities)
            plan.identities.push_back({entity.id, {0x0043697263756974ULL, entity.id.value}});
    std::ranges::sort(plan.identities, {}, &Identity::id);
    if (auto valid = validate_identities(world, plan.identities, reserved_players); !valid)
        return std::unexpected(valid.error());
    return plan;
}

void References::add(const gameplay::PlayerInventory& inventory) {
    players.push_back({inventory.player.hi, inventory.player.lo});
    // A player-only credit can outlive a departed attacker. The other
    // UUID is deliberately untyped and may name a resident monster.
    if (const auto owner = inventory.profile.contact.player; owner != contracts::PlayerKey{})
        players.push_back({owner.hi, owner.lo});
}

void References::add(const gameplay::MapData& map) {
    for (const auto& holder : map.holders) players.push_back({holder.player.hi, holder.player.lo});
}

void References::add(const gameplay::Presence& presence) {
    players.push_back({presence.player.hi, presence.player.lo});
}

void References::add(const gameplay::BlockEntity& block) {
    for (auto viewer : block.viewers) players.push_back({viewer.hi, viewer.lo});
}

void References::add(const gameplay::Entity& e) {
    if (!e.matches_kind()) return;
    const auto player = [&](contracts::PlayerKey key) {
        if (key != contracts::PlayerKey{}) players.push_back({key.hi, key.lo});
    };
    const auto mob = [&](Uuid id) {
        if (id != Uuid{}) mobs.push_back(id);
    };
    // A shooter may be absent, in a different dimension or referenced
    // by several projectiles. Keep player and mob identities separate.
    if (e.kind == gameplay::EntityKind::trident) {
        player(e.trident().owner);
        mob(e.trident().mob_owner);
    } else if (e.kind == gameplay::EntityKind::splash) {
        mob(e.splash().mob_owner());
    } else if (e.kind == gameplay::EntityKind::arrow && e.arrow().shot) {
        player(e.arrow().shot->player_owner());
        mob(e.arrow().shot->mob_owner());
    }
}

void References::add(const gameplay::WorldDump& state) {
    // The canonical state leaves out an inventory with nothing in it.
    for (const auto& inventory : state.players)
        if (!inventory.empty()) add(inventory);
    for (const auto& map : state.maps) add(map);
    for (const auto& level : state.levels) {
        for (const auto& presence : level.presences) add(presence);
        for (const auto& entity : level.entities) add(entity);
        for (const auto& block : level.block_entities) add(block.second);
    }
}

IdentityIndex::IdentityIndex(const gameplay::WorldDump& state) {
    Reservations refs;
    auto occupied = restore_state(state, {}, &refs);
    if (!occupied) throw std::invalid_argument(occupied.error());
    namespace_ = *state.entity_namespace;
    entities_ = std::move(*occupied);
    begin(state);
}

void IdentityIndex::begin(const gameplay::WorldDump& state) {
    References refs;
    refs.add(state);
    held_.clear();
    mob_owners_.clear();
    begin({}, refs);
}

void IdentityIndex::begin(const References& gone, const References& found) {
    admitted_.clear();
    const auto update = [](auto& held, const std::vector<Uuid>& removed, const std::vector<Uuid>& added) {
        for (auto uuid : added) ++held[uuid];
        for (auto uuid : removed) {
            const auto it = held.find(uuid);
            if (it == held.end()) throw std::logic_error("releasing an unknown reference");
            if (!--it->second) held.erase(it);
        }
    };
    update(held_, gone.players, found.players);
    update(mob_owners_, gone.mobs, found.mobs);
}

bool IdentityIndex::admit(const contracts::CommandBody& body) {
    return contracts::visit([this](const auto& command) {
        if constexpr (requires { command.player.hi; command.player.lo; }) {
            const Uuid uuid{command.player.hi, command.player.lo};
            if (entity_occupied(uuid)) return false;
            admitted_.insert(uuid);
        }
        return true;
    }, body);
}

bool IdentityIndex::can_refer(const gameplay::Entity& entity) const {
    References refs;
    refs.add(entity);
    return std::ranges::all_of(refs.players, [&](Uuid u) { return known_player(u) == true; }) &&
           std::ranges::all_of(refs.mobs, [&](Uuid u) { return known_player(u) == false; });
}

bool IdentityIndex::can_birth(contracts::EntityId first, unsigned count) const {
    if (!count || !first.value || first.value > UINT64_MAX - count) return false;
    // Check the same candidates as successive birth() calls, reserving
    // their results only here until the whole group can be allocated. Full
    // containers and large kill commands ask for hundreds, most others for
    // a few.
    std::array<Uuid, 16> few{};
    std::set<Uuid> many;
    for (unsigned i = 0; i < count; ++i) {
        const auto end = few.begin() + std::min<std::size_t>(i, few.size());
        const auto candidate = birth_identity(namespace_, {first.value + i}, [&](Uuid u) {
            return std::find(few.begin(), end, u) != end || many.contains(u) || entity_occupied(u) || player_reserved(u);
        });
        if (!candidate) return false;
        if (i < few.size()) few[i] = candidate->uuid;
        else many.insert(candidate->uuid);
    }
    return true;
}

Uuid IdentityIndex::birth(contracts::EntityId id) {
    const auto born = birth_identity(namespace_, id, [this](Uuid u) {
        return entity_occupied(u) || player_reserved(u);
    });
    if (!born) throw std::overflow_error(born.error());
    entities_.insert(born->uuid);
    return born->uuid;
}

void IdentityIndex::remove(Uuid uuid) {
    if (!entities_.erase(uuid)) throw std::logic_error("removing an unknown entity UUID");
}

} // namespace circuit::entity
