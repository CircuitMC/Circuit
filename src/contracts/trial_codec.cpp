// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/spawner_plan.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <bit>
#include <stdexcept>
#include <type_traits>

namespace circuit::contracts::trial {
namespace {
// Replay and storage use the same bounded payload. The enclosing tag
// selects its type. All scalar fields in the payload are little endian.
struct Output {
    static constexpr bool reading = false;
    std::vector<std::byte> bytes;
    template <class T> bool value(T n) {
        if constexpr (std::is_same_v<T, bool>) return value(static_cast<std::uint8_t>(n));
        else if constexpr (std::is_same_v<T, float>) return value(std::bit_cast<std::uint32_t>(n));
        else if constexpr (std::is_same_v<T, double>) return value(std::bit_cast<std::uint64_t>(n));
        else {
            auto u = static_cast<std::make_unsigned_t<T>>(n);
            for (std::size_t i = 0; i < sizeof(T); ++i) bytes.push_back(static_cast<std::byte>(u >> (i * 8)));
            return true;
        }
    }
    bool text(std::string_view s) {
        if (s.size() > max_storage_id_bytes) return false;
        value(static_cast<std::uint16_t>(s.size()));
        for (unsigned char c : s) bytes.push_back(static_cast<std::byte>(c));
        return true;
    }
    bool patch(const ComponentPatch& p) {
        write_patch(bytes, p);
        return bytes.size() <= max_payload;
    }
};
struct Input {
    static constexpr bool reading = true;
    std::span<const std::byte> bytes;
    template <class T> bool value(T& n) {
        if constexpr (std::is_same_v<T, bool>) {
            std::uint8_t raw{};
            if (!value(raw) || raw > 1) return false;
            n = raw != 0;
        } else if constexpr (std::is_floating_point_v<T>) {
            std::conditional_t<sizeof(T) == 8, std::uint64_t, std::uint32_t> bits{};
            if (!value(bits)) return false;
            n = std::bit_cast<T>(bits);
        } else {
            if (bytes.size() < sizeof(T)) return false;
            std::uint64_t bits{};
            for (std::size_t i = 0; i < sizeof(T); ++i)
                bits |= std::to_integer<std::uint64_t>(bytes[i]) << (i * 8);
            n = std::bit_cast<T>(static_cast<std::make_unsigned_t<T>>(bits));
            bytes = bytes.subspan(sizeof(T));
        }
        return true;
    }
    bool text(std::string& s) {
        std::uint16_t n{};
        if (!value(n) || n > max_storage_id_bytes || n > bytes.size()) return false;
        s.assign(reinterpret_cast<const char*>(bytes.data()), n);
        bytes = bytes.subspan(n);
        return true;
    }
    bool patch(ComponentPatch& out) {
        auto p = read_patch(bytes);
        if (!p) return false;
        out = std::move(*p);
        return true;
    }
};

template <class IO, class T, class F> bool optional(IO& io, T& v, F visit) {
    bool present = v.has_value();
    if (!io.value(present)) return false;
    if (!present) return true;
    if constexpr (IO::reading) v.emplace();
    return visit(*v);
}

template <class IO, class T, class F> bool list(IO& io, T& rows, std::size_t limit, F visit) {
    auto n = static_cast<std::uint16_t>(rows.size());
    if (!io.value(n) || n > limit) return false;
    if constexpr (IO::reading) rows.resize(n);
    for (auto& row : rows) if (!visit(row)) return false;
    return true;
}

bool item(auto& io, auto& stack) {
    return io.value(stack.item) && io.value(stack.count) && io.value(stack.damage) && io.patch(stack.components);
}
bool mob(auto& io, auto& m) {
    return io.text(m.id) && optional(io, m.position, [&](auto& p) {
        return io.value(p.x) && io.value(p.y) && io.value(p.z);
    }) && io.text(m.equipment) && io.value(m.drop_chance) &&
        optional(io, m.size, [&](auto& size) { return io.value(size); }) &&
        io.value(m.baby) && io.value(m.no_ai) && io.value(m.no_gravity) && io.value(m.persistent) && io.value(m.silent);
}
template <class IO, class ProfileType> bool profile(IO& io, ProfileType& p) {
    bool named = std::holds_alternative<std::string>(p);
    if (!io.value(named)) return false;
    if (named) {
        if constexpr (IO::reading) p = std::string{};
        return io.text(std::get<std::string>(p));
    }
    auto& cfg = std::get<Config>(p);
    return io.value(cfg.range) && io.value(cfg.interval) && io.value(cfg.total) &&
           io.value(cfg.simultaneous) && io.value(cfg.total_per_player) && io.value(cfg.simultaneous_per_player) &&
           list(io, cfg.potentials, max_choices, [&](auto& e) { return io.value(e.weight) && mob(io, e.data); }) &&
           list(io, cfg.rewards, max_choices, [&](auto& e) { return io.value(e.weight) && io.text(e.data); }) &&
           io.text(cfg.hazards);
}
bool players(auto& io, auto& keys) {
    return list(io, keys, max_players, [&](auto& k) { return io.value(k.hi) && io.value(k.lo); });
}
bool cage(auto& io, auto& c) {
    return profile(io, c.normal) && profile(io, c.ominous) && io.value(c.radius) && io.value(c.cooldown) &&
           players(io, c.players) && list(io, c.mobs, max_players, [&](auto& k) {
               return io.value(k.high) && io.value(k.low);
           }) && io.value(c.spawned) && io.value(c.next) && io.value(c.ends) &&
           optional(io, c.selected, [&](auto& m) { return mob(io, m); }) && io.text(c.reward) &&
           io.value(c.next_item) && list(io, c.items, max_choices, [&](auto& e) {
               return io.value(e.weight) && item(io, e.data);
           });
}
bool vault_cell(auto& io, auto& v) {
    return io.text(v.loot) && io.text(v.preview) && io.value(v.activation) && io.value(v.deactivation) && item(io, v.key) &&
           players(io, v.rewarded) && players(io, v.connected) &&
           list(io, v.pending, max_choices, [&](auto& s) { return item(io, s); }) &&
           io.value(v.total) && io.value(v.resumes) && io.value(v.particle_range) && item(io, v.display) &&
           optional(io, v.last_failure, [&](auto& t) { return io.value(t); });
}
} // namespace

std::vector<std::byte> encode(const Record& value) {
    if (!value.valid()) throw std::invalid_argument("invalid trial record");
    Output io;
    const auto* v = value.vault();
    if (!(v ? vault_cell(io, *v) : cage(io, *value.spawner())) || io.bytes.size() > max_payload)
        throw std::length_error("trial payload limit");
    return std::move(io.bytes);
}

std::optional<Record> decode(std::span<const std::byte> payload, bool vault) {
    if (payload.empty() || payload.size() > max_payload) return {};
    Input io{payload};
    Record decoded;
    if (vault) {
        Vault value;
        if (!vault_cell(io, value)) return {};
        decoded = Record(std::move(value));
    } else {
        Spawner value;
        if (!cage(io, value)) return {};
        decoded = Record(std::move(value));
    }
    if (!io.bytes.empty() || !decoded.valid()) return {};
    return decoded;
}
} // namespace circuit::contracts::trial

namespace circuit::contracts::cage_plan {
namespace {
bool plan(auto& io, auto& p) {
    const auto candidate = [&](auto& c) {
        return trial::mob(io, c.creature) && trial::optional(io, c.light, [&](auto& l) {
            return io.value(l.block_min) && io.value(l.block_max) && io.value(l.sky_min) && io.value(l.sky_max);
        });
    };
    return candidate(p.current) && trial::list(io, p.potentials, trial::max_choices, [&](auto& row) {
        return io.value(row.weight) && candidate(row.data);
    });
}
} // namespace

std::vector<std::byte> encode(const Record& value) {
    if (!value || !value->valid()) throw std::invalid_argument("invalid spawner plan");
    trial::Output io;
    if (!plan(io, *value) || io.bytes.size() > trial::max_payload) throw std::length_error("spawner plan limit");
    return std::move(io.bytes);
}

std::optional<Record> decode(std::span<const std::byte> payload) {
    if (payload.empty() || payload.size() > trial::max_payload) return {};
    trial::Input io{payload};
    Plan value;
    if (!plan(io, value) || !io.bytes.empty() || !value.valid()) return {};
    return Record(std::move(value));
}
} // namespace circuit::contracts::cage_plan
