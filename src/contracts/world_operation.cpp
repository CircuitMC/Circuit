// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/world_operation.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <type_traits>

namespace circuit::contracts {
namespace {
template <class... F> struct Overload : F... { using F::operator()...; };

bool valid_actors(const std::vector<BoundActor>& actors) noexcept {
    // Duplicate identities are refused by the command that binds them. A
    // repeated target would only repeat an idempotent edit.
    return !actors.empty() && actors.size() <= max_operation_actors &&
           std::ranges::all_of(actors, &BoundActor::valid);
}

bool valid_name(const std::string& id) noexcept {
    return id.size() <= max_operation_name && valid_storage_id(id);
}

bool in_level(BlockPos p) noexcept { return within_border(p) && p.y >= -4096 && p.y <= 4096; }

struct Writer {
    std::vector<std::byte>& out;
    template <class T> void put(T value) {
        using U = std::make_unsigned_t<T>;
        const auto bits = static_cast<U>(value);
        for (std::size_t i = 0; i < sizeof(T); ++i) out.push_back(static_cast<std::byte>(bits >> (8 * i) & 0xFF));
    }
    void flag(bool value) { put(static_cast<std::uint8_t>(value)); }
    void real(float value) { put(std::bit_cast<std::uint32_t>(value)); }
    void text(const std::string& value) {
        put(static_cast<std::uint16_t>(value.size()));
        const auto bytes = std::as_bytes(std::span(value));
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    void pos(BlockPos p) { put(p.x); put(p.y); put(p.z); }
    void actor(const BoundActor& a) {
        put(a.id.value);
        put(a.high);
        put(a.low);
        put(static_cast<std::uint8_t>(a.level));
    }
    void actors(const std::vector<BoundActor>& list) {
        put(static_cast<std::uint16_t>(list.size()));
        for (const auto& a : list) actor(a);
    }
    void maybe(const std::optional<BoundActor>& a) {
        flag(a.has_value());
        if (a) actor(*a);
    }
};

struct Reader {
    std::span<const std::byte> in;
    std::size_t at{};
    template <class T> bool get(T& value) {
        if (in.size() - at < sizeof(T)) return false;
        std::make_unsigned_t<T> bits{};
        for (std::size_t i = 0; i < sizeof(T); ++i)
            bits = static_cast<decltype(bits)>(bits | static_cast<decltype(bits)>(
                static_cast<decltype(bits)>(std::to_integer<std::uint8_t>(in[at + i])) << (8 * i)));
        at += sizeof(T);
        value = static_cast<T>(bits);
        return true;
    }
    bool flag(bool& value) {
        std::uint8_t raw{};
        if (!get(raw) || raw > 1) return false;
        value = raw != 0;
        return true;
    }
    template <class E> bool choice(E& value, E last) {
        std::uint8_t raw{};
        if (!get(raw) || raw > static_cast<std::uint8_t>(last)) return false;
        value = static_cast<E>(raw);
        return true;
    }
    bool real(float& value) {
        std::uint32_t bits{};
        if (!get(bits)) return false;
        value = std::bit_cast<float>(bits);
        return true;
    }
    bool real(double& value) {
        std::uint64_t bits{};
        if (!get(bits)) return false;
        value = std::bit_cast<double>(bits);
        return true;
    }
    bool text(std::string& value, std::size_t limit) {
        std::uint16_t size{};
        if (!get(size) || size > limit || in.size() - at < size) return false;
        value.assign(reinterpret_cast<const char*>(in.data() + at), size);
        at += size;
        return true;
    }
    bool pos(BlockPos& p) { return get(p.x) && get(p.y) && get(p.z); }
    bool actor(BoundActor& a) {
        return get(a.id.value) && get(a.high) && get(a.low) && choice(a.level, DimensionId::the_end);
    }
    bool actors(std::vector<BoundActor>& list) {
        std::uint16_t size{};
        if (!get(size) || !size || size > max_operation_actors) return false;
        list.resize(size);
        for (auto& a : list) if (!actor(a)) return false;
        return true;
    }
    bool maybe(std::optional<BoundActor>& a) {
        bool present{};
        return flag(present) && (!present || actor(a.emplace()));
    }
};

void write(Writer& w, const EditTags& op) {
    w.flag(op.remove);
    w.text(op.name);
    w.actors(op.targets);
}
bool read(Reader& r, EditTags& op) {
    return r.flag(op.remove) && r.text(op.name, max_operation_tag) && r.actors(op.targets);
}

void write(Writer& w, const RideAction& op) {
    w.actor(op.rider);
    w.maybe(op.vehicle);
}
bool read(Reader& r, RideAction& op) { return r.actor(op.rider) && r.maybe(op.vehicle); }

void write(Writer& w, const DamageAction& op) {
    w.actor(op.target);
    w.real(op.amount);
    w.text(op.type);
    w.flag(op.at.has_value());
    if (op.at)
        for (const auto part : {op.at->x, op.at->y, op.at->z}) w.put(std::bit_cast<std::uint64_t>(part));
    w.maybe(op.direct);
    w.maybe(op.cause);
}
bool read(Reader& r, DamageAction& op) {
    bool placed{};
    if (!r.actor(op.target) || !r.real(op.amount) || !r.text(op.type, max_operation_name) || !r.flag(placed)) return false;
    if (placed) {
        auto& at = op.at.emplace();
        if (!r.real(at.x) || !r.real(at.y) || !r.real(at.z)) return false;
    }
    return r.maybe(op.direct) && r.maybe(op.cause);
}

void write(Writer& w, const EnchantAction& op) {
    w.text(op.enchantment);
    w.put(op.level);
    w.actors(op.targets);
}
bool read(Reader& r, EnchantAction& op) {
    return r.text(op.enchantment, max_operation_name) && r.get(op.level) && r.actors(op.targets);
}

void write(Writer& w, const StateFilter& filter) {
    w.put(static_cast<std::uint16_t>(filter.bits.size()));
    w.out.insert(w.out.end(), filter.bits.begin(), filter.bits.end());
}
bool read(Reader& r, StateFilter& filter) {
    std::uint16_t size{};
    if (!r.get(size) || size > max_state_filter_bytes || r.in.size() - r.at < size) return false;
    const auto bytes = r.in.subspan(r.at, size);
    filter.bits.assign(bytes.begin(), bytes.end());
    r.at += size;
    return true;
}

void write(Writer& w, const CloneAction& op) {
    w.put(static_cast<std::uint8_t>(op.source));
    w.put(static_cast<std::uint8_t>(op.target));
    w.pos(op.first);
    w.pos(op.last);
    w.pos(op.to);
    w.put(static_cast<std::uint8_t>(op.mask));
    w.put(static_cast<std::uint8_t>(op.mode));
    w.flag(op.strict);
    if (op.mask != CloneAction::Mask::filtered) return;
    write(w, op.filter);
}
bool read(Reader& r, CloneAction& op) {
    if (!r.choice(op.source, DimensionId::the_end) || !r.choice(op.target, DimensionId::the_end) ||
        !r.pos(op.first) || !r.pos(op.last) || !r.pos(op.to) || !r.choice(op.mask, CloneAction::Mask::filtered) ||
        !r.choice(op.mode, CloneAction::Mode::move) || !r.flag(op.strict)) return false;
    return op.mask != CloneAction::Mask::filtered || read(r, op.filter);
}

void write(Writer& w, const FillBlocks& op) {
    w.pos(op.first);
    w.pos(op.last);
    w.put(op.state);
    w.put(static_cast<std::uint8_t>(op.mode));
    w.flag(op.single);
    w.flag(op.strict);
    w.flag(op.filtered);
    if (op.filtered) write(w, op.filter);
}
bool read(Reader& r, FillBlocks& op) {
    return r.pos(op.first) && r.pos(op.last) && r.get(op.state) && r.choice(op.mode, FillBlocks::Mode::outline) &&
        r.flag(op.single) && r.flag(op.strict) && r.flag(op.filtered) && (!op.filtered || read(r, op.filter));
}

void write(Writer& w, const FillBiome& op) {
    w.pos(op.first);
    w.pos(op.last);
    w.text(op.biome);
    w.flag(op.filtered);
    if (!op.filtered) return;
    w.put(static_cast<std::uint16_t>(op.filter.size()));
    for (const auto& id : op.filter) w.text(id);
}
bool read(Reader& r, FillBiome& op) {
    if (!r.pos(op.first) || !r.pos(op.last) || !r.text(op.biome, max_operation_name) || !r.flag(op.filtered)) return false;
    if (!op.filtered) return true;
    std::uint16_t size{};
    if (!r.get(size) || size > max_biome_filters) return false;
    op.filter.resize(size);
    for (auto& id : op.filter) if (!r.text(id, max_operation_name)) return false;
    return true;
}

void write(Writer& w, const SpreadPlayers& op) {
    for (const auto part : {op.x, op.z, op.distance, op.range}) w.real(part);
    w.flag(op.below.has_value());
    if (op.below) w.put(*op.below);
    w.flag(op.teams);
    w.actors(op.targets);
}
bool read(Reader& r, SpreadPlayers& op) {
    bool limited{};
    if (!r.real(op.x) || !r.real(op.z) || !r.real(op.distance) || !r.real(op.range) || !r.flag(limited)) return false;
    if (limited && !r.get(op.below.emplace())) return false;
    return r.flag(op.teams) && r.actors(op.targets);
}

void write(Writer& w, const RandomAction& op) {
    w.put(static_cast<std::uint8_t>(op.kind));
    w.put(op.first);
    w.put(op.last);
    w.text(op.sequence);
    w.flag(op.seed.has_value());
    if (!op.seed) return;
    w.put(op.seed->salt);
    w.flag(op.seed->world_seed);
    w.flag(op.seed->sequence_id);
}
bool read(Reader& r, RandomAction& op) {
    bool seeded{};
    if (!r.choice(op.kind, RandomAction::Kind::reset_all) || !r.get(op.first) || !r.get(op.last) ||
        !r.text(op.sequence, max_operation_name) || !r.flag(seeded)) return false;
    if (!seeded) return true;
    auto& seed = op.seed.emplace();
    return r.get(seed.salt) && r.flag(seed.world_seed) && r.flag(seed.sequence_id);
}

void write(Writer& w, const ScheduleFunction& op) {
    w.text(op.id);
    w.flag(op.tag);
    w.put(op.delay);
    w.flag(op.append);
}
bool read(Reader& r, ScheduleFunction& op) {
    return r.text(op.id, max_operation_name) && r.flag(op.tag) && r.get(op.delay) && r.flag(op.append);
}

void write(Writer& w, const ClearSchedule& op) {
    w.text(op.id);
    w.flag(op.tag);
}
bool read(Reader& r, ClearSchedule& op) { return r.text(op.id, max_operation_name) && r.flag(op.tag); }

void write(Writer& w, const RunCommand& op) {
    w.text(op.text);
    w.put(op.player.hi);
    w.put(op.player.lo);
}
bool read(Reader& r, RunCommand& op) {
    return r.text(op.text, max_operation_command) && r.get(op.player.hi) && r.get(op.player.lo);
}

void write(Writer& w, const SummonData& op) {
    w.text(op.kind);
    for (const auto part : {op.at.x, op.at.y, op.at.z}) w.put(std::bit_cast<std::uint64_t>(part));
    w.text(op.data);
}
bool read(Reader& r, SummonData& op) {
    return r.text(op.kind, max_operation_name) && r.real(op.at.x) && r.real(op.at.y) && r.real(op.at.z) &&
        r.text(op.data, max_summon_data);
}

void write(Writer& w, const SetActorItem& op) {
    w.actors(op.targets);
    w.put(op.slot);
    w.put(op.stack.item);
    w.put(op.stack.count);
    w.put(op.stack.damage);
    write_patch(w.out, op.stack.components);
}
bool read(Reader& r, SetActorItem& op) {
    if (!r.actors(op.targets) || !r.get(op.slot) || !r.get(op.stack.item) || !r.get(op.stack.count) || !r.get(op.stack.damage))
        return false;
    auto rest = r.in.subspan(r.at);
    auto patch = read_patch(rest);
    if (!patch) return false;
    r.at = r.in.size() - rest.size();
    op.stack.components = std::move(*patch);
    return true;
}

void write(Writer& w, const SetAttribute& op) {
    w.actor(op.target);
    w.put(static_cast<std::uint8_t>(op.attribute));
    w.put(static_cast<std::uint8_t>(op.write));
    w.put(std::bit_cast<std::uint64_t>(op.amount));
    w.text(op.modifier);
    w.put(static_cast<std::uint8_t>(op.operation));
}
bool read(Reader& r, SetAttribute& op) {
    std::uint8_t key{};
    std::uint64_t amount{};
    if (!r.actor(op.target) || !r.get(key) || key >= attribute_keys || !r.choice(op.write, SetAttribute::Write::modifier_remove) ||
        !r.get(amount) || !r.text(op.modifier, SavedAttributes::max_id) ||
        !r.choice(op.operation, AttributeOperation::add_multiplied_total)) return false;
    op.attribute = static_cast<AttributeKey>(key);
    op.amount = std::bit_cast<double>(amount);
    return true;
}

void write(Writer& w, const ClientLoading& op) {
    w.put(op.player.hi);
    w.put(op.player.lo);
    w.put(op.turns);
}
bool read(Reader& r, ClientLoading& op) { return r.get(op.player.hi) && r.get(op.player.lo) && r.get(op.turns); }
void write(Writer& w, const DifficultyLock& op) { w.flag(op.locked); }
bool read(Reader& r, DifficultyLock& op) { return r.flag(op.locked); }
void write(Writer& w, const EditEntity& op) {
    w.actor(op.target);
    w.text(op.fields);
    w.put(static_cast<std::uint16_t>(op.removed.size()));
    for (const auto& name : op.removed) w.text(name);
    w.put(op.value);
}
bool read(Reader& r, EditEntity& op) {
    std::uint16_t count{};
    if (!r.actor(op.target) || !r.text(op.fields, max_summon_data) || !r.get(count) || count > max_removed_fields) return false;
    op.removed.resize(count);
    return std::ranges::all_of(op.removed, [&](auto& name) { return r.text(name, max_operation_name); }) && r.get(op.value);
}

void write(Writer& w, const MoveActors& op) {
    // 0: turn only, 1: within the level, 2: into the level that follows.
    w.put(static_cast<std::uint8_t>(op.to ? op.level ? 2 : 1 : 0));
    if (op.to && op.level) w.put(static_cast<std::uint8_t>(*op.level));
    if (op.to)
        for (const auto part : {op.to->x, op.to->y, op.to->z}) w.put(std::bit_cast<std::uint64_t>(part));
    w.actors(op.targets);
    w.flag(!op.looks.empty());
    for (const auto& look : op.looks) {
        w.real(look.yaw);
        w.real(look.pitch);
    }
}
bool read(Reader& r, MoveActors& op) {
    std::uint8_t moves{};
    bool turns{};
    if (!r.get(moves) || moves > 2) return false;
    if (moves == 2 && !r.choice(op.level.emplace(), DimensionId::the_end)) return false;
    if (moves) {
        auto& to = op.to.emplace();
        if (!r.real(to.x) || !r.real(to.y) || !r.real(to.z)) return false;
    }
    if (!r.actors(op.targets) || !r.flag(turns)) return false;
    if (!turns) return true;
    op.looks.resize(op.targets.size());
    return std::ranges::all_of(op.looks, [&](auto& look) { return r.real(look.yaw) && r.real(look.pitch); });
}

template <std::size_t I = 0>
bool read_as(Reader& r, std::size_t index, std::optional<WorldOperation>& result) {
    if constexpr (I == std::variant_size_v<WorldOperation>) return false;
    else {
        if (index != I) return read_as<I + 1>(r, index, result);
        std::variant_alternative_t<I, WorldOperation> op;
        if (!read(r, op)) return false;
        result.emplace(std::move(op));
        return true;
    }
}
} // namespace

std::optional<StateFilter> StateFilter::of(std::span<const std::uint32_t> states) {
    StateFilter result;
    for (const auto state : states) {
        if (state >= max_state_filter_bytes * 8) return {};
        if (state / 8 >= result.bits.size()) result.bits.resize(state / 8 + 1);
        result.bits[state / 8] |= std::byte{1} << (state % 8);
    }
    return result;
}

bool valid_operation(const WorldOperation& op) noexcept {
    return std::visit(Overload{
        [](const EditTags& o) {
            return !o.name.empty() && o.name.size() <= max_operation_tag && valid_actors(o.targets);
        },
        [](const RideAction& o) { return o.rider.valid() && (!o.vehicle || o.vehicle->valid()); },
        [](const DamageAction& o) {
            return o.target.valid() && std::isfinite(o.amount) && o.amount >= 0 && valid_name(o.type) &&
                (!o.at || (!o.direct && finite(*o.at))) && (!o.direct || o.direct->valid()) &&
                (!o.cause || (o.direct && o.cause->valid()));
        },
        [](const EnchantAction& o) {
            return valid_name(o.enchantment) && o.level >= 0 && o.level <= 255 && valid_actors(o.targets);
        },
        [](const CloneAction& o) {
            return valid_dimension(static_cast<std::uint8_t>(o.source)) &&
                valid_dimension(static_cast<std::uint8_t>(o.target)) && in_level(o.first) && in_level(o.last) &&
                in_level(o.to) && o.mask <= CloneAction::Mask::filtered && o.mode <= CloneAction::Mode::move &&
                o.filter.valid() && (o.mask == CloneAction::Mask::filtered || o.filter.bits.empty());
        },
        [](const FillBlocks& o) {
            using enum FillBlocks::Mode;
            return in_level(o.first) && in_level(o.last) && o.mode <= outline &&
                (!o.single || (o.first == o.last && o.mode <= destroy && !o.filtered)) &&
                (!o.strict || o.mode == replace) && o.filter.valid() && (o.filtered || o.filter.bits.empty()) &&
                (!o.filtered || o.mode != keep);
        },
        [](const FillBiome& o) {
            return in_level(o.first) && in_level(o.last) && valid_name(o.biome) &&
                (o.filtered || o.filter.empty()) && o.filter.size() <= max_biome_filters &&
                std::ranges::all_of(o.filter, valid_name);
        },
        [](const SpreadPlayers& o) {
            return std::isfinite(o.x) && std::isfinite(o.z) && std::isfinite(o.distance) && std::isfinite(o.range) &&
                o.distance >= 0 && o.range >= 1 && valid_actors(o.targets);
        },
        [](const RandomAction& o) {
            using enum RandomAction::Kind;
            if (o.kind > reset_all || (!o.sequence.empty() && !valid_name(o.sequence))) return false;
            if (o.kind <= roll) return !o.seed && o.first <= o.last;
            return !o.first && !o.last && o.sequence.empty() == (o.kind == reset_all);
        },
        [](const ScheduleFunction& o) { return valid_name(o.id) && o.delay > 0; },
        [](const ClearSchedule& o) { return valid_name(o.id); },
        [](const RunCommand& o) {
            return !o.text.empty() && o.text.size() <= max_operation_command && !o.text.contains('\0') && o.player != PlayerKey{};
        },
        [](const SummonData& o) {
            return valid_name(o.kind) && finite(o.at) && within_border(o.at) && std::abs(o.at.y) <= 4096 && !o.data.empty() &&
                o.data.size() <= max_summon_data;
        },
        [](const SetActorItem& o) {
            return valid_actors(o.targets) && std::ranges::all_of(o.targets, [](const auto& t) { return t.id.value != 0; }) &&
                o.slot <= 600 && (o.stack.empty() ? o.stack == ItemStack{} : o.stack.count <= 99);
        },
        [](const ClientLoading& o) { return o.player != PlayerKey{} && o.turns <= ClientLoading::longest; },
        [](const DifficultyLock&) { return true; },
        [](const EditEntity& o) {
            return o.target.valid() && o.target.id.value && !o.fields.empty() && o.fields.size() <= max_summon_data &&
                o.removed.size() <= max_removed_fields && o.value > 0 &&
                std::ranges::all_of(o.removed, [](const auto& name) { return name.size() <= max_operation_name; });
        },
        [](const MoveActors& o) {
            return (o.to || !o.looks.empty()) && valid_actors(o.targets) &&
                (!o.to || (finite(*o.to) && within_border(*o.to) && std::abs(o.to->y) <= 4096)) &&
                std::ranges::all_of(o.targets, [&](const auto& t) { return t.id.value && t.level == o.targets.front().level; }) &&
                (!o.level || (o.to && valid_dimension(static_cast<std::uint8_t>(*o.level)) && *o.level != o.targets.front().level)) &&
                (o.looks.empty() || o.looks.size() == o.targets.size()) &&
                std::ranges::all_of(o.looks, [](const auto& look) {
                    return std::isfinite(look.yaw) && std::abs(look.yaw) < 360 && std::abs(look.pitch) <= 90;
                });
        },
        [](const SetAttribute& o) {
            using enum SetAttribute::Write;
            return o.target.valid() && o.attribute < AttributeKey::count && o.write <= modifier_remove &&
                std::isfinite(o.amount) && (o.write == base_set || o.write == modifier_add || o.amount == 0) &&
                (o.write >= modifier_add ? valid_name(o.modifier) : o.modifier.empty()) &&
                o.operation <= AttributeOperation::add_multiplied_total &&
                (o.write == modifier_add || o.operation == AttributeOperation::add_value);
        },
    }, op);
}

std::size_t operation_work(const WorldOperation& op) noexcept {
    return std::visit([](const auto& o) -> std::size_t {
        if constexpr (requires { o.targets; }) return o.targets.size();
        else return 1;
    }, op);
}

void write_operation(std::vector<std::byte>& out, const WorldOperation& op) {
    Writer w{out};
    w.put(static_cast<std::uint8_t>(operation_id(op)));
    std::visit([&](const auto& body) { write(w, body); }, op);
}

std::optional<WorldOperation> read_operation(std::span<const std::byte> in, std::size_t& used) {
    Reader r{in};
    std::uint8_t id{};
    std::optional<WorldOperation> result;
    if (!r.get(id) || !id) return {};
    if (!read_as(r, id - 1u, result) || !valid_operation(*result)) return {};
    used = r.at;
    return result;
}
} // namespace circuit::contracts
