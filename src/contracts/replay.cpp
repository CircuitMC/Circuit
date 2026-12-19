// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>
#include <algorithm>
#include <bit>
#include <stdexcept>

namespace circuit::contracts {
namespace {
constexpr std::uint8_t magic[4]{'C', 'R', 'P', 'L'};
// 25: player input (tags 49 to 58), animal, wear, placement, item summons and animal interactions (tags from 59 onward);
// 24: closed windows that name their block (tag 35);
// 23: window buttons of creative players (tag 34);
// 22: names typed into anvils (tag 32) and experience changes (tag 33);
// 21: summoned experience orbs carry their value, count and age (tag 31);
// 20: slots enabled and disabled (tag 30);
// 19: window buttons (tag 29);
// 18: closed windows whose items drop (tag 28);
// 17: the world's difficulty (tag 27);
// 16: players use items along their view (tag 26);
// 15: player uses carry the player's yaw (tag 25; tags 7 and 24 read it from the horizontal facing);
// 14: player uses carry where they clicked (tag 24; tag 7 reads as the middle of the block);
// 13: summoned entities (tag 23);
// 12: spawned items may carry a pickup delay and an age (tag 22);
// 11: positions and velocities are doubles (before: 1/4096 block units);
// 10: weather (tag 21); 9: day time (tag 20); 8: game rules (tag 19); 7: typed tickets (tag 16), player presences and levels started; 6: each
// command names its level; 5: stacks carry their data components; 4: the
// block registry id; 3: stacks carry damage, player commands carry their
// player. Commands of versions before 6 are the overworld's. Tickets of
// versions before 7 (tags 5 and 9) read as forced squares.
constexpr std::uint16_t format_version = 25;
constexpr std::uint16_t oldest_version = 3;
// The registry of version 3 records, which store only states that predate it.
constexpr std::string_view version_3_registry = "circuit-blocks-1";

class Writer {
public:
    template <class T>
    void put(T value) {
        if (remaining) return count(sizeof(T));
        using U = std::make_unsigned_t<T>;
        auto bits = static_cast<U>(value);
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            out.push_back(static_cast<std::byte>(bits & 0xFF));
            if constexpr (sizeof(T) > 1) bits = static_cast<U>(bits >> 8);
        }
    }
    void raw(std::span<const std::byte> bytes) {
        if (remaining) return count(bytes.size());
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    void pos(BlockPos p) { put(p.x); put(p.y); put(p.z); }
    void vec(Vec3 v) {
        put(std::bit_cast<std::uint64_t>(v.x));
        put(std::bit_cast<std::uint64_t>(v.y));
        put(std::bit_cast<std::uint64_t>(v.z));
    }
    void stack(const ItemStack& s) {
        put(s.item);
        put(s.count);
        put(s.damage);
        if (!remaining) return write_patch(out, s.components);
        // Count write_patch's protocol, added and removed entries, and typed
        // trailer without materializing repeated copies of shared values.
        const auto& patch = s.components;
        count(4);
        if (!patch.empty()) {
            if (patch.added().size() > UINT16_MAX || patch.removed().size() > UINT16_MAX || patch.value_bytes() > (1u << 20)) {
                too_large = true;
                return;
            }
            count(2 + 6 * patch.added().size() + 2 + 2 * patch.removed().size() + 6);
            count(patch.value_bytes());
        }
    }
    void player(PlayerKey k) { put(k.hi); put(k.lo); }
    std::vector<std::byte> out;
    std::optional<std::size_t> remaining;
    bool too_large{};

private:
    void count(std::size_t n) {
        if (n > *remaining) too_large = true;
        else *remaining -= n;
    }
};

class Reader {
public:
    // `components`: whether stacks carry data components (format 5 and later);
    // `levels`: whether commands name their level (format 6 and later).
    explicit Reader(std::span<const std::byte> in, bool components = true, bool levels = true)
        : in_(in), components_(components), levels_(levels) {}
    template <class T>
    bool get(T& value) {
        if (in_.size() - at_ < sizeof(T)) return false;
        using U = std::make_unsigned_t<T>;
        U bits{};
        for (std::size_t i = 0; i < sizeof(T); ++i)
            bits = static_cast<U>(bits | (static_cast<U>(std::to_integer<std::uint8_t>(in_[at_ + i])) << (8 * i)));
        at_ += sizeof(T);
        value = static_cast<T>(bits);
        return true;
    }
    bool pos(BlockPos& p) { return get(p.x) && get(p.y) && get(p.z); }
    // Doubles (format 11 and later), or 1/4096 block units, converted exactly.
    // Player input can be rejected by the rules. Keep the offending bits
    // so replay rejects it at the same admission, even after a restart.
    bool vec(Vec3& v, bool rejected_input = false) {
        if (doubles_) {
            std::uint64_t x{}, y{}, z{};
            if (!get(x) || !get(y) || !get(z)) return false;
            v = {std::bit_cast<double>(x), std::bit_cast<double>(y), std::bit_cast<double>(z)};
            return rejected_input || finite(v);
        }
        std::int64_t x{}, y{}, z{};
        if (!get(x) || !get(y) || !get(z)) return false;
        v = {static_cast<double>(x) / 4096.0, static_cast<double>(y) / 4096.0, static_cast<double>(z) / 4096.0};
        return true;
    }
    void doubles(bool on) noexcept { doubles_ = on; }
    bool stack(ItemStack& s) {
        if (!get(s.item) || !get(s.count) || !get(s.damage)) return false;
        if (!components_) return true;
        auto rest = in_.subspan(at_);
        const auto size = rest.size();
        auto patch = read_patch(rest);
        if (!patch) return false;
        at_ += size - rest.size();
        s.components = std::move(*patch);
        return true;
    }
    void components(bool on) { components_ = on; }
    void levels(bool on) { levels_ = on; }
    [[nodiscard]] bool levels() const { return levels_; }
    [[nodiscard]] bool current_encoding() const { return components_ && levels_ && doubles_; }
    bool player(PlayerKey& k) { return get(k.hi) && get(k.lo); }
    bool bytes(std::size_t n, std::string& s) {
        if (in_.size() - at_ < n) return false;
        s.assign(reinterpret_cast<const char*>(in_.data() + at_), n);
        at_ += n;
        return true;
    }
    bool storage(Command& command) {
        std::uint16_t size;
        std::string id;
        std::uint32_t length;
        if (!get(size) || size > max_storage_id_bytes || !bytes(size, id) || !valid_storage_id(id) ||
            !get(length) || length > in_.size() - at_) return false;
        auto value = StorageValue::read(in_.subspan(at_, length));
        if (!value) return false;
        at_ += length;
        command.body = CommandStorage{std::move(id), std::move(*value)};
        return true;
    }
    [[nodiscard]] bool finished() const { return at_ == in_.size(); }

private:
    std::span<const std::byte> in_;
    std::size_t at_{};
    bool components_{};
    bool doubles_{true};
    bool levels_{};
};

// Record tags: 0 SetBlock, 1 UseBlock, 2 InsertItem, 3 SpawnItem,
// 4 RemoveEntity, 5 radius ticket without a load radius (read only),
// 6 RemoveTicket, 7 PlayerUse, 8 PlayerBreak, 9 radius ticket (read only),
// 10 SetPlayerSlot, 11 PickUp, 12 DropItem, 13 ContainerClick,
// 14 CloseContainer, 15 PlayerDeath, 16 AddTicket, 17 PlayerPresence,
// 18 LevelsStarted, 19 SetGameRule, 20 SetDayTime, 21 SetWeather,
// 22 SpawnItem with a pickup delay or an age (tag 3 has neither),
// 23 SummonEntity, 24 PlayerUse with where it clicked (tag 7 has none),
// 25 PlayerUse with where it clicked and the player's yaw, 26 PlayerUseItem,
// 27 SetDifficulty, 28 CloseContainer whose items drop (tag 14 returns them),
// 29 ContainerButton, 30 SetSlotEnabled, 31 SummonEntity with an experience
// orb's value, count and age (tag 23 has none), 32 RenameItem,
// 33 ChangeExperience, 34 ContainerButton of a creative player (tag 29's
// players are not), 35 CloseContainer naming its window's block (tags 14 and
// 28 name none), 36 PlayerPresence with the hotbar slot in the main hand
// (tag 17's is the first), 37 PlaceRecipe, 38 KnowRecipes, 39 EditBook,
// 40 SwapHands, 41 SetBeacon, 42 ConsumeItem, 43 WearArmor, 44 WearHeld,
// 45 LoseExperience, 46 PlayerBreak whose tool's wear is spared (tag 8's
// is not), 47 PlayerUse whose held item's wear is spared (tag 25's is
// not), 48 WearArmor with the points spared each piece (tag 43 spares none).
// Tags from 49 onward require player histories. Reserved tags 59, 60 and 61
// encode an animal, a use with a wear stream and a break with a wear stream.
// Reserved tag 62 is command placement with the same payload as direct set (0).
// Tag 85 records a bow release, including the charge and a dedicated random stream.
// Tag 87 grants an item to one recipient. Tag 88 strikes a living animal.
// Tag 96 adds a movement profile and nonzero variant to a cow, chicken or pig.
// Tag 95 stores a qualified resource id and the complete nameless compound.
// Tags 91 through 94 record snowball, egg, experience bottle and ender pearl throws.
// Tag 97 records splash potions using the same hand, rotation and stream layout.
// Tag 98 records a no-NBT animal summon with species and position alone.
// Tag 99 records a cooling hand, using tag 25's fields and an optional
// wear stream. Tags 25, 47 and 60 never imply a running cooldown.
// Tag 100 uses tag 42's fields and resolves the stack's consumption data.
// Each throw has an independent random stream.
// Tag 90 carries a sheep profile and a nonzero wool color.
// Tag 89 assigns one container slot, using the same payload as additive tag 2.
// Tag 86 reports an active shield for a single tick.
// Tag 84 is a forced mode change using tag 50's fields.
// Tag 83 sets the default game mode with one unsigned byte.
// Tag 82 uses tag 50's payload for a v15 adventure switch.
// Tag 81 adds a single species and seven signed short fields to tag 62.
// Tags 63 and 70 are command-summoned items with both counters even if zero.
// Tag 70 alone disables gravity. The payload is identical to tag 63.
// Tags 64 and 65 identify the player, the current simulation ID and the hand.
// They distinguish bucket use from feeding even when the held item changes.
std::uint8_t tag_of(const CommandBody& body) {
    if (std::holds_alternative<ScoreMutation>(body)) return 71;
    if (std::holds_alternative<BossMutation>(body)) return 72;
    if (std::holds_alternative<CommandStorage>(body)) return 95;
    if (std::holds_alternative<PlayerMove>(body)) return 49;
    if (const auto* mode = std::get_if<PlayerMode>(&body)) return mode->forced ? 84 : mode->adventure ? 82 : 50;
    if (std::holds_alternative<PlayerHurt>(body)) return 51;
    if (const auto* e = std::get_if<PlayerEffect>(&body)) return e->hidden || e->ambient ? 56 : 52;
    if (std::holds_alternative<PlayerResume>(body)) return 53;
    if (std::holds_alternative<PlayerRespawn>(body)) return 54;
    if (std::holds_alternative<PlayerAttackAnimal>(body)) return 88;
    if (const auto* item = std::get_if<InsertItem>(&body)) return item->replace ? 89 : 2;
    if (std::holds_alternative<PlayerGive>(body)) return 87;
    if (std::holds_alternative<PlayerShield>(body)) return 86;
    if (std::holds_alternative<PlayerSnowball>(body)) return 91;
    if (std::holds_alternative<PlayerEgg>(body)) return 92;
    if (std::holds_alternative<PlayerBottle>(body)) return 93;
    if (std::holds_alternative<PlayerPearl>(body)) return 94;
    if (std::holds_alternative<PlayerSplash>(body)) return 97;
    if (std::holds_alternative<PlayerBow>(body)) return 85;
    if (std::holds_alternative<SetDefaultGameMode>(body)) return 83;
    if (std::holds_alternative<PlayerWake>(body)) return 80;
    if (std::holds_alternative<SetPlayerSpawn>(body)) return 79;
    if (std::holds_alternative<PlayerAttack>(body)) return 55;
    if (const auto* key = std::get_if<PlayerSneak>(&body)) return key->held ? 58 : 66;
    if (const auto* animal = std::get_if<SpawnAnimal>(&body)) {
        if (animal->natural) return 98;
        if (animal->variant != AnimalVariant::temperate) return 96;
        if (animal->wool_color) return 90;
        if (animal->species == AnimalSpecies::pig) return 78;
        if (animal->mobile_livestock) return animal->species == AnimalSpecies::sheep ? 76 : 77;
        if (animal->controlled_livestock) return animal->species == AnimalSpecies::sheep ? 74 : 75;
        return animal->mobile_cow ? 73 : animal->controlled_cow ? 69 : 59;
    }
    if (const auto* use = std::get_if<PlayerUseAnimal>(&body)) return use->inspect_hand ? 68 : 64;
    if (std::holds_alternative<PlayerFeedAnimal>(body)) return 65;
    if (const auto* use = std::get_if<PlayerUse>(&body); use && use->cooling) return 99;
    if (const auto* use = std::get_if<PlayerUse>(&body); use && use->wear_stream) return 60;
    if (const auto* mine = std::get_if<PlayerBreak>(&body); mine && mine->wear_stream) return 61;
    if (const auto* item = std::get_if<SpawnItem>(&body); item && item->command_summon)
        return item->no_gravity ? 70 : 63;
    if (const auto* set = std::get_if<SetBlock>(&body); set && set->spawner) return 81;
    if (const auto* set = std::get_if<SetBlock>(&body); set && set->command_placement) return 62;
    if (const auto* wear = std::get_if<WearArmor>(&body); wear && wear->spared != std::array<std::int32_t, 4>{}) return 48;
    if (const auto* use = std::get_if<PlayerUse>(&body); use && use->spared) return 47;
    if (const auto* broken = std::get_if<PlayerBreak>(&body); broken && broken->spared) return 46;
    if (std::holds_alternative<LoseExperience>(body)) return 45;
    if (std::holds_alternative<WearHeld>(body)) return 44;
    if (std::holds_alternative<WearArmor>(body)) return 43;
    if (const auto* c = std::get_if<ConsumeItem>(&body)) return c->resolved ? 100 : c->with_components ? 57 : 42;
    if (std::holds_alternative<SetBeacon>(body)) return 41;
    if (std::holds_alternative<SwapHands>(body)) return 40;
    if (std::holds_alternative<EditBook>(body)) return 39;
    if (std::holds_alternative<KnowRecipes>(body)) return 38;
    if (std::holds_alternative<PlaceRecipe>(body)) return 37;
    if (const auto* summon = std::get_if<SummonEntity>(&body); summon && (summon->value != 0 || summon->count != 1 || summon->age != 0))
        return 31;
    if (std::holds_alternative<ChangeExperience>(body)) return 33;
    if (std::holds_alternative<RenameItem>(body)) return 32;
    if (std::holds_alternative<SetSlotEnabled>(body)) return 30;
    if (const auto* button = std::get_if<ContainerButton>(&body)) return button->creative ? 34 : 29;
    if (const auto* close = std::get_if<CloseContainer>(&body); close && close->container) return 35;
    if (const auto* close = std::get_if<CloseContainer>(&body); close && close->drop) return 28;
    if (std::holds_alternative<SummonEntity>(body)) return 23;
    if (std::holds_alternative<PlayerUse>(body)) return 25;
    if (const auto* use = std::get_if<PlayerUseItem>(&body)) return use->trace_view ? 67 : 26;
    if (std::holds_alternative<SetDifficulty>(body)) return 27;
    if (const auto* spawn = std::get_if<SpawnItem>(&body); spawn && (spawn->pickup_delay != 0 || spawn->age != 0)) return 22;
    if (std::holds_alternative<SetGameRule>(body)) return 19;
    if (std::holds_alternative<SetDayTime>(body)) return 20;
    if (std::holds_alternative<SetWeather>(body)) return 21;
    if (std::holds_alternative<AddTicket>(body)) return 16;
    if (const auto* presence = std::get_if<PlayerPresence>(&body)) return presence->held != 0 ? 36 : 17;
    if (std::holds_alternative<LevelsStarted>(body)) return 18;
    if (std::holds_alternative<SetPlayerSlot>(body)) return 10;
    if (std::holds_alternative<PickUp>(body)) return 11;
    if (std::holds_alternative<DropItem>(body)) return 12;
    if (std::holds_alternative<ContainerClick>(body)) return 13;
    if (std::holds_alternative<CloseContainer>(body)) return 14;
    if (std::holds_alternative<PlayerDeath>(body)) return 15;
    return static_cast<std::uint8_t>(body.index());
}

// Preserve the historical writer's treatment of existing commands.
// Validate the new record forms independently of which ones the engine
// currently accepts.
bool valid_extension(const Command& command) {
    return valid_player_extension(command.body, command.dimension);
}

// Tag 71. The numeric discriminants belong to the record and must not
// depend on the order of the C++ alternatives.
enum class ScoreWrite : std::uint8_t {
    create = 0, remove = 1, rename = 2, render = 3, display = 4, set = 5, add = 6, reset = 7, operate = 8
};

void encode_score(Writer& w, const ScoreMutation& mutation) {
    const auto text = [&](std::string_view value) {
        w.put(static_cast<std::uint16_t>(value.size()));
        for (unsigned char c : value) w.put(c);
    };
    const auto optional = [&](const std::optional<std::string>& name) {
        w.put(static_cast<std::uint8_t>(name.has_value()));
        if (name) text(*name);
    };
    const auto key = [&](const ScoreKey& k) { text(k.holder()); text(k.objective()); };
    const auto type = [&](ScoreWrite code) { w.put(static_cast<std::uint8_t>(code)); };
    using M = ScoreMutation;
    std::visit([&]<class T>(const T& v) {
        if constexpr (std::is_same_v<T, M::Create> || std::is_same_v<T, M::Rename>) {
            type(std::is_same_v<T, M::Create> ? ScoreWrite::create : ScoreWrite::rename);
            text(v.objective);
            text(v.display);
        } else if constexpr (std::is_same_v<T, M::Remove>) {
            type(ScoreWrite::remove);
            text(v.objective);
        } else if constexpr (std::is_same_v<T, M::Render>) {
            type(ScoreWrite::render);
            text(v.objective);
            w.put(static_cast<std::uint8_t>(v.hearts));
        } else if constexpr (std::is_same_v<T, M::Display>) {
            type(ScoreWrite::display);
            w.put(v.slot);
            optional(v.objective);
        } else if constexpr (std::is_same_v<T, M::Set>) {
            type(ScoreWrite::set);
            key(v.key);
            w.put(v.value);
        } else if constexpr (std::is_same_v<T, M::Add>) {
            type(ScoreWrite::add);
            key(v.key);
            w.put(v.delta);
        } else if constexpr (std::is_same_v<T, M::Reset>) {
            type(ScoreWrite::reset);
            text(v.holder);
            optional(v.objective);
        } else {
            type(ScoreWrite::operate);
            key(v.target);
            w.put(static_cast<std::uint8_t>(v.op));
            key(v.source);
        }
    }, mutation.write);
}

bool decode_score(Reader& r, Command& command) {
    const auto text = [&](std::string& s, std::size_t cap = max_score_name_bytes) {
        std::uint16_t n{};
        return r.get(n) && n <= cap && r.bytes(n, s);
    };
    const auto optional = [&](std::optional<std::string>& name) {
        std::uint8_t flag{};
        return r.get(flag) && flag <= 1 && (!flag || text(name.emplace()));
    };
    using M = ScoreMutation;
    M mutation;
    std::uint8_t kind{}, value{};
    std::int32_t amount{};
    std::optional<std::string> name;
    std::string a, b, c, d;
    if (!r.get(kind)) return false;
    switch (static_cast<ScoreWrite>(kind)) {
    case ScoreWrite::create:
        if (!text(a) || !text(b, max_score_display_bytes)) return false;
        mutation.write = M::Create{std::move(a), std::move(b)};
        break;
    case ScoreWrite::remove:
        if (!text(a)) return false;
        mutation.write = M::Remove{std::move(a)};
        break;
    case ScoreWrite::rename:
        if (!text(a) || !text(b, max_score_display_bytes)) return false;
        mutation.write = M::Rename{std::move(a), std::move(b)};
        break;
    case ScoreWrite::render:
        if (!text(a) || !r.get(value) || value > 1) return false;
        mutation.write = M::Render{std::move(a), value != 0};
        break;
    case ScoreWrite::display:
        if (!r.get(value) || !optional(name)) return false;
        mutation.write = M::Display{value, std::move(name)};
        break;
    case ScoreWrite::set:
        if (!text(a) || !text(b) || !r.get(amount)) return false;
        mutation.write = M::Set{{a, b}, amount};
        break;
    case ScoreWrite::add:
        if (!text(a) || !text(b) || !r.get(amount)) return false;
        mutation.write = M::Add{{a, b}, amount};
        break;
    case ScoreWrite::reset:
        if (!text(a) || !optional(name)) return false;
        mutation.write = M::Reset{std::move(a), std::move(name)};
        break;
    case ScoreWrite::operate:
        if (!text(a) || !text(b) || !r.get(value) || !text(c) || !text(d)) return false;
        mutation.write = M::Operate{{a, b}, static_cast<ScoreOperation>(value), {c, d}};
        break;
    default: return false;
    }
    command.body = std::move(mutation);
    return valid_extension(command);
}

// Tag 72 uses explicit operation numbers. The resource id is normalized
// and every membership list contains sorted account ids, never peer ids.
enum class BossWrite : std::uint8_t {
    create = 0, remove = 1, rename = 2, value = 3, maximum = 4, color = 5, overlay = 6, visible = 7, players = 8
};

void encode_boss(Writer& w, const BossMutation& mutation) {
    using M = BossMutation;
    const auto text = [&](std::string_view s) {
        w.put(static_cast<std::uint16_t>(s.size()));
        for (unsigned char c : s) w.put(c);
    };
    const auto start = [&](BossWrite type) {
        w.put(static_cast<std::uint8_t>(type));
        text(mutation.id);
    };
    std::visit([&]<class T>(const T& field) {
        if constexpr (std::is_same_v<T, M::Create> || std::is_same_v<T, M::Rename>) {
            start(std::is_same_v<T, M::Create> ? BossWrite::create : BossWrite::rename);
            text(field.name.text);
            text(field.name.color);
            w.put(field.name.present);
            w.put(field.name.enabled);
        } else if constexpr (std::is_same_v<T, M::Remove>) {
            start(BossWrite::remove);
        } else if constexpr (std::is_same_v<T, M::Value> || std::is_same_v<T, M::Maximum>) {
            start(std::is_same_v<T, M::Value> ? BossWrite::value : BossWrite::maximum);
            w.put(field.amount);
        } else if constexpr (std::is_same_v<T, M::Color>) {
            start(BossWrite::color);
            w.put(static_cast<std::uint8_t>(field.color));
        } else if constexpr (std::is_same_v<T, M::Overlay>) {
            start(BossWrite::overlay);
            w.put(static_cast<std::uint8_t>(field.overlay));
        } else if constexpr (std::is_same_v<T, M::Visible>) {
            start(BossWrite::visible);
            w.put(static_cast<std::uint8_t>(field.visible));
        } else {
            static_assert(std::is_same_v<T, M::Players>);
            start(BossWrite::players);
            w.put(static_cast<std::uint16_t>(field.members.size()));
            for (auto player : field.members) w.player(player);
        }
    }, mutation.write);
}

bool decode_boss(Reader& r, Command& command) {
    using M = BossMutation;
    const auto text = [&](std::string& s, std::size_t limit) {
        std::uint16_t n;
        return r.get(n) && n <= limit && r.bytes(n, s);
    };
    M mutation;
    std::uint8_t kind, value;
    if (!r.get(kind) || !text(mutation.id, max_boss_id_bytes) || !valid_boss_id(mutation.id)) return false;
    const auto operation = static_cast<BossWrite>(kind);
    switch (operation) {
    case BossWrite::create:
    case BossWrite::rename: {
        BossTitle name;
        if (!text(name.text, max_boss_text_bytes) || !text(name.color, 12) ||
            !r.get(name.present) || !r.get(name.enabled)) return false;
        if (operation == BossWrite::create) mutation.write = M::Create{std::move(name)};
        else mutation.write = M::Rename{std::move(name)};
        break;
    }
    case BossWrite::remove:
        mutation.write = M::Remove{};
        break;
    case BossWrite::value:
    case BossWrite::maximum: {
        std::int32_t amount;
        if (!r.get(amount)) return false;
        if (operation == BossWrite::value) mutation.write = M::Value{amount};
        else mutation.write = M::Maximum{amount};
        break;
    }
    case BossWrite::color:
        if (!r.get(value)) return false;
        mutation.write = M::Color{static_cast<BossColor>(value)};
        break;
    case BossWrite::overlay:
        if (!r.get(value)) return false;
        mutation.write = M::Overlay{static_cast<BossOverlay>(value)};
        break;
    case BossWrite::visible:
        if (!r.get(value) || value > 1) return false;
        mutation.write = M::Visible{value != 0};
        break;
    case BossWrite::players: {
        std::uint16_t count;
        if (!r.get(count) || count > max_boss_players) return false;
        auto& members = mutation.write.emplace<M::Players>().members;
        members.resize(count);
        for (auto& player : members)
            if (!r.player(player)) return false;
        break;
    }
    default: return false;
    }
    command.body = std::move(mutation);
    return valid_extension(command);
}

void encode_command(Writer& w, const Command& c) {
    w.put(c.admission);
    w.put(tag_of(c.body));
    w.put(static_cast<std::uint8_t>(c.dimension));
    std::visit([&](const auto& body) {
        using T = std::decay_t<decltype(body)>;
        if constexpr (std::is_same_v<T, ScoreMutation>) {
            encode_score(w, body);
        } else if constexpr (std::is_same_v<T, BossMutation>) {
            encode_boss(w, body);
        } else if constexpr (std::is_same_v<T, CommandStorage>) {
            static_assert(max_storage_id_bytes <= UINT16_MAX && StorageValue::max_bytes <= UINT32_MAX);
            w.put(static_cast<std::uint16_t>(body.id.size()));
            w.raw(std::as_bytes(std::span(body.id)));
            w.put(static_cast<std::uint32_t>(body.value.bytes().size()));
            w.raw(body.value.bytes());
        } else if constexpr (std::is_same_v<T, SetBlock>) {
            w.pos(body.pos);
            w.put(body.state);
            w.put(static_cast<std::uint8_t>(body.expected_generation.has_value()));
            if (body.expected_generation) w.put(body.expected_generation->value);
            if (body.spawner) {
                const auto& cage = *body.spawner;
                w.put(static_cast<std::uint8_t>(cage.species));
                w.put(cage.delay);
                w.put(cage.min_delay);
                w.put(cage.max_delay);
                w.put(cage.count);
                w.put(cage.nearby);
                w.put(cage.activation_range);
                w.put(cage.spawn_range);
            }
        } else if constexpr (std::is_same_v<T, UseBlock>) {
            w.pos(body.pos);
        } else if constexpr (std::is_same_v<T, InsertItem>) {
            w.pos(body.pos);
            w.put(body.slot);
            w.stack(body.stack);
        } else if constexpr (std::is_same_v<T, SpawnAnimal>) {
            w.put(static_cast<std::uint8_t>(body.species));
            w.vec(body.position);
            if (body.natural) return;
            w.put(body.age);
            w.put(body.in_love);
            w.put(static_cast<std::uint8_t>(body.egg_lay_time.has_value()));
            if (body.egg_lay_time) w.put(*body.egg_lay_time);
            if (body.species == AnimalSpecies::pig || body.wool_color || body.variant != AnimalVariant::temperate) {
                const bool mobile = body.mobile_livestock || body.mobile_cow;
                const bool controlled = body.controlled_livestock || body.controlled_cow;
                w.put(static_cast<std::uint8_t>(mobile ? 2 : controlled ? 1 : 0));
            }
            if (body.wool_color) w.put(body.wool_color);
            if (body.variant != AnimalVariant::temperate) w.put(static_cast<std::uint8_t>(body.variant));
        } else if constexpr (std::is_same_v<T, SpawnItem>) {
            w.vec(body.position);
            w.vec(body.velocity);
            w.stack(body.stack);
            if (body.command_summon || body.pickup_delay != 0 || body.age != 0) {
                w.put(body.pickup_delay);
                w.put(body.age);
            }
        } else if constexpr (std::is_same_v<T, RemoveEntity>) {
            w.put(body.id.value);
        } else if constexpr (std::is_same_v<T, SetGameRule>) {
            w.put(static_cast<std::uint8_t>(body.name.size()));
            for (const char ch : body.name) w.put(static_cast<std::uint8_t>(ch));
            w.put(body.value);
        } else if constexpr (std::is_same_v<T, SummonEntity>) {
            w.put(static_cast<std::uint8_t>(body.type.size()));
            for (const char ch : body.type) w.put(static_cast<std::uint8_t>(ch));
            w.vec(body.position);
            w.vec(body.velocity);
            w.put(body.fuse);
            w.put(body.fire);
            if (tag_of(CommandBody{body}) == 31) {
                w.put(body.value);
                w.put(body.count);
                w.put(body.age);
            }
        } else if constexpr (std::is_same_v<T, SetDayTime>) {
            w.put(body.time);
        } else if constexpr (std::is_same_v<T, SetDefaultGameMode>) {
            w.put(body.mode);
        } else if constexpr (std::is_same_v<T, SetDifficulty>) {
            w.put(body.difficulty);
        } else if constexpr (std::is_same_v<T, SetWeather>) {
            w.put(static_cast<std::uint8_t>(body.kind));
            w.put(body.duration);
        } else if constexpr (std::is_same_v<T, AddTicket>) {
            w.put(body.ticket);
            w.put(body.center.x);
            w.put(body.center.z);
            w.put(body.radius);
            w.put(static_cast<std::uint8_t>(body.type));
            w.put(body.level);
            w.put(body.lifetime);
        } else if constexpr (std::is_same_v<T, RemoveTicket>) {
            w.put(body.ticket);
        } else if constexpr (std::is_same_v<T, PlayerUse>) {
            w.player(body.player);
            w.put(body.slot);
            w.pos(body.pos);
            w.put(static_cast<std::uint8_t>(body.face));
            w.put(static_cast<std::uint8_t>(body.horizontal));
            w.put(static_cast<std::uint8_t>(body.look));
            w.put(static_cast<std::uint8_t>(body.sneaking));
            w.put(static_cast<std::uint8_t>(body.survival));
            w.put(body.reach);
            w.put(body.free);
            w.put(std::bit_cast<std::uint32_t>(body.cursor_x));
            w.put(std::bit_cast<std::uint32_t>(body.cursor_y));
            w.put(std::bit_cast<std::uint32_t>(body.cursor_z));
            w.put(std::bit_cast<std::uint32_t>(body.yaw));
            if (body.cooling) w.put(static_cast<std::uint8_t>(body.wear_stream.has_value()));
            if (body.wear_stream) w.put(*body.wear_stream);
        } else if constexpr (std::is_same_v<T, PlayerUseItem>) {
            w.player(body.player);
            w.put(body.slot);
            w.vec(body.eye);
            w.put(std::bit_cast<std::uint32_t>(body.yaw));
            w.put(std::bit_cast<std::uint32_t>(body.pitch));
            w.put(std::bit_cast<std::uint64_t>(body.reach));
            w.put(static_cast<std::uint8_t>(body.survival));
            w.put(static_cast<std::uint8_t>(body.hit.has_value()));
            if (body.hit) {
                w.pos(body.hit->pos);
                w.put(static_cast<std::uint8_t>(body.hit->face));
                w.put(std::bit_cast<std::uint32_t>(body.hit->cursor_x));
                w.put(std::bit_cast<std::uint32_t>(body.hit->cursor_y));
                w.put(std::bit_cast<std::uint32_t>(body.hit->cursor_z));
            }
        } else if constexpr (std::is_same_v<T, PlayerBreak>) {
            w.player(body.player);
            w.pos(body.pos);
            w.put(static_cast<std::uint8_t>(body.survival));
            w.put(body.slot);
            if (body.wear_stream) w.put(*body.wear_stream);
        } else if constexpr (std::is_same_v<T, SetPlayerSlot>) {
            w.player(body.player);
            w.put(body.slot);
            w.stack(body.stack);
        } else if constexpr (std::is_same_v<T, PickUp>) {
            w.player(body.player);
            w.put(body.entity.value);
            w.put(body.selected);
            w.put(static_cast<std::uint8_t>(body.creative));
        } else if constexpr (std::is_same_v<T, DropItem>) {
            w.player(body.player);
            w.put(body.slot);
            w.put(static_cast<std::uint8_t>(body.whole_stack));
            w.vec(body.position);
            w.vec(body.velocity);
        } else if constexpr (std::is_same_v<T, ContainerClick>) {
            w.player(body.player);
            w.put(static_cast<std::uint8_t>(body.container.has_value()));
            if (body.container) w.pos(*body.container);
            w.put(body.slot);
            w.put(body.button);
            w.put(body.mode);
            w.put(static_cast<std::uint8_t>(body.creative));
            w.vec(body.drop_position);
            w.vec(body.drop_velocity);
        } else if constexpr (std::is_same_v<T, CloseContainer>) {
            w.player(body.player);
            w.vec(body.drop_position);
            w.vec(body.drop_velocity);
            if (body.container) {
                w.put(static_cast<std::uint8_t>(body.drop));
                w.pos(*body.container);
            }
        } else if constexpr (std::is_same_v<T, ContainerButton>) {
            w.player(body.player);
            w.put(static_cast<std::uint8_t>(body.container.has_value()));
            if (body.container) w.pos(*body.container);
            w.put(body.button);
        } else if constexpr (std::is_same_v<T, SetSlotEnabled>) {
            w.player(body.player);
            w.put(static_cast<std::uint8_t>(body.container.has_value()));
            if (body.container) w.pos(*body.container);
            w.put(body.slot);
            w.put(static_cast<std::uint8_t>(body.enabled));
        } else if constexpr (std::is_same_v<T, RenameItem>) {
            w.player(body.player);
            w.put(static_cast<std::uint16_t>(body.name.size()));
            for (const char ch : body.name) w.put(static_cast<std::uint8_t>(ch));
            w.put(static_cast<std::uint8_t>(body.creative));
        } else if constexpr (std::is_same_v<T, SwapHands>) {
            w.player(body.player);
            w.put(body.slot);
        } else if constexpr (std::is_same_v<T, ConsumeItem>) {
            w.player(body.player);
            w.put(body.slot);
            w.stack(body.stack);
            w.put(static_cast<std::uint8_t>(body.creative));
            w.vec(body.eye);
        } else if constexpr (std::is_same_v<T, WearArmor>) {
            w.player(body.player);
            w.put(body.amount);
            w.put(static_cast<std::uint8_t>(body.fire));
            if (body.spared != std::array<std::int32_t, 4>{})
                for (const auto spared : body.spared) w.put(spared);
        } else if constexpr (std::is_same_v<T, WearHeld>) {
            w.player(body.player);
            w.put(body.slot);
            w.put(body.item);
            w.put(body.amount);
        } else if constexpr (std::is_same_v<T, LoseExperience>) {
            w.player(body.player);
            w.vec(body.at);
            w.put(static_cast<std::uint8_t>(body.drops));
        } else if constexpr (std::is_same_v<T, SetBeacon>) {
            w.player(body.player);
            w.put(static_cast<std::uint8_t>(body.container.has_value()));
            if (body.container) w.pos(*body.container);
            // Each power as an effect id plus one, 0 for none.
            w.put(body.primary ? *body.primary + 1 : 0);
            w.put(body.secondary ? *body.secondary + 1 : 0);
        } else if constexpr (std::is_same_v<T, EditBook>) {
            const auto text = [&](const std::string& s) {
                w.put(static_cast<std::uint16_t>(s.size()));
                for (const char ch : s) w.put(static_cast<std::uint8_t>(ch));
            };
            w.player(body.player);
            w.put(body.slot);
            w.put(static_cast<std::uint8_t>(body.pages.size()));
            for (const auto& p : body.pages) text(p);
            w.put(static_cast<std::uint8_t>(body.title.has_value()));
            if (body.title) text(*body.title);
            text(body.author);
        } else if constexpr (std::is_same_v<T, KnowRecipes>) {
            w.player(body.player);
            w.put(static_cast<std::uint32_t>(body.recipes.size()));
            for (const auto r : body.recipes) w.put(r);
            w.put(static_cast<std::uint8_t>(body.known | body.replace << 1));
        } else if constexpr (std::is_same_v<T, PlaceRecipe>) {
            w.player(body.player);
            w.put(static_cast<std::uint8_t>(body.container.has_value()));
            if (body.container) w.pos(*body.container);
            w.put(body.kind);
            w.put(body.recipe);
            w.put(static_cast<std::uint8_t>(body.all));
            w.put(body.selected);
        } else if constexpr (std::is_same_v<T, ChangeExperience>) {
            w.player(body.player);
            w.put(body.amount);
            w.put(static_cast<std::uint8_t>(body.levels));
            w.put(static_cast<std::uint8_t>(body.set));
        } else if constexpr (std::is_same_v<T, PlayerDeath>) {
            w.player(body.player);
            w.vec(body.position);
        } else if constexpr (std::is_same_v<T, PlayerMove>) {
            w.player(body.player);
            w.vec(body.position);
            w.put(std::bit_cast<std::uint32_t>(body.yaw));
            w.put(std::bit_cast<std::uint32_t>(body.pitch));
            w.put(static_cast<std::uint8_t>(body.on_ground | (body.sprinting << 1)));
        } else if constexpr (std::is_same_v<T, PlayerUseAnimal> || std::is_same_v<T, PlayerFeedAnimal>) {
            w.player(body.player);
            w.put(body.target.value);
            w.put(body.hand);
        } else if constexpr (std::is_same_v<T, PlayerSneak> || std::is_same_v<T, PlayerWake>) {
            w.player(body.player);
        } else if constexpr (std::is_same_v<T, SetPlayerSpawn>) {
            w.player(body.player);
            w.pos(body.position);
            w.put(std::bit_cast<std::uint32_t>(body.angle));
        } else if constexpr (std::is_same_v<T, PlayerRespawn>) {
            w.player(body.player);
            w.vec(body.position);
        } else if constexpr (std::is_same_v<T, PlayerAttack>) {
            w.player(body.player);
            w.player(body.target);
            w.put(body.charge_ticks);
            w.put(body.shield_slot);
            w.put(static_cast<std::uint8_t>(body.sprinting));
        } else if constexpr (std::is_same_v<T, PlayerResume>) {
            w.player(body.player);
            w.put(body.held);
        } else if constexpr (std::is_same_v<T, PlayerGive>) {
            w.player(body.player);
            w.stack(body.unit);
            w.put(body.count);
            w.put(body.stream);
            w.put(static_cast<std::uint8_t>(body.crouching));
        } else if constexpr (std::is_same_v<T, PlayerAttackAnimal>) {
            w.player(body.player);
            w.put(body.target.value);
            w.put(body.charge_ticks);
            w.put(static_cast<std::uint8_t>(body.sprinting));
        } else if constexpr (std::is_same_v<T, PlayerShield>) {
            w.player(body.player);
            w.put(body.slot);
        } else if constexpr (std::is_same_v<T, PlayerBow> || std::is_same_v<T, PlayerSnowball> ||
                             std::is_same_v<T, PlayerEgg> || std::is_same_v<T, PlayerBottle> ||
                             std::is_same_v<T, PlayerPearl> || std::is_same_v<T, PlayerSplash>) {
            w.player(body.player);
            w.put(body.slot);
            if constexpr (std::is_same_v<T, PlayerBow>) w.put(body.ticks);
            w.put(std::bit_cast<std::uint32_t>(body.yaw));
            w.put(std::bit_cast<std::uint32_t>(body.pitch));
            w.put(body.stream);
        } else if constexpr (std::is_same_v<T, PlayerMode>) {
            w.player(body.player);
            w.put(body.mode);
        } else if constexpr (std::is_same_v<T, PlayerHurt>) {
            w.player(body.player);
            w.put(std::bit_cast<std::uint32_t>(body.amount));
            w.put(body.kind);
        } else if constexpr (std::is_same_v<T, PlayerEffect>) {
            w.player(body.player);
            w.put(body.id);
            w.put(body.amplifier);
            w.put(body.duration);
            if (body.hidden || body.ambient) w.put(static_cast<std::uint8_t>(body.hidden | (body.ambient << 1)));
        } else if constexpr (std::is_same_v<T, PlayerPresence>) {
            w.player(body.player);
            w.vec(body.position);
            w.put(static_cast<std::uint8_t>(body.spectator));
            w.put(static_cast<std::uint8_t>(body.present));
            if (body.held != 0) w.put(body.held);
        }
    }, c.body);
}

void write_tick(Writer& w, const TickInput& input) {
    w.put(input.tick);
    w.put(static_cast<std::uint32_t>(input.commands.size()));
    for (const auto& c : input.commands) {
        encode_command(w, c);
        if (w.too_large) break;
    }
}

bool decode_command(Reader& r, Command& c, bool player_commands) {
    std::uint8_t tag{};
    if (!r.get(c.admission) || !r.get(tag)) return false;
    c.dimension = DimensionId::overworld;
    if (r.levels()) {
        std::uint8_t level{};
        if (!r.get(level) || !valid_dimension(level)) return false;
        c.dimension = static_cast<DimensionId>(level);
    }
    if (tag >= 49 && !player_commands) return false;
    if (tag >= 59 && !r.current_encoding()) return false;
    switch (tag) {
    case 71: return decode_score(r, c);
    case 72: return decode_boss(r, c);
    case 95: return r.storage(c) && valid_extension(c);
    case 49: {
        PlayerMove body;
        std::uint32_t yaw{}, pitch{};
        std::uint8_t flags{};
        if (!r.player(body.player) || !r.vec(body.position, true) || !r.get(yaw) || !r.get(pitch) || !r.get(flags) || flags > 3) return false;
        body.yaw = std::bit_cast<float>(yaw);
        body.pitch = std::bit_cast<float>(pitch);
        body.on_ground = flags & 1;
        body.sprinting = flags & 2;
        c.body = body;
        return true;
    }
    case 88: {
        PlayerAttackAnimal hit;
        std::uint8_t sprint{};
        if (!r.player(hit.player) || !r.get(hit.target.value) || !r.get(hit.charge_ticks) ||
            !r.get(sprint) || sprint > 1) return false;
        hit.sprinting = sprint;
        c.body = hit;
        return valid_extension(c);
    }
    case 87: {
        PlayerGive give;
        std::uint8_t crouch{};
        if (!r.player(give.player) || !r.stack(give.unit) || !r.get(give.count) ||
            !r.get(give.stream) || !r.get(crouch) || crouch > 1) return false;
        give.crouching = crouch;
        c.body = std::move(give);
        return valid_extension(c);
    }
    case 86: {
        PlayerShield shield;
        if (!r.player(shield.player) || !r.get(shield.slot)) return false;
        c.body = shield;
        return valid_extension(c);
    }
    case 91: case 92: case 93: case 94: case 97: {
        PlayerKey player;
        std::uint8_t slot{};
        std::uint32_t yaw{}, pitch{};
        std::uint64_t stream{};
        if (!r.player(player) || !r.get(slot) || !r.get(yaw) || !r.get(pitch) || !r.get(stream)) return false;
        const auto horizontal = std::bit_cast<float>(yaw), vertical = std::bit_cast<float>(pitch);
        if (tag == 91) c.body = PlayerSnowball{player, slot, horizontal, vertical, stream};
        else if (tag == 92) c.body = PlayerEgg{player, slot, horizontal, vertical, stream};
        else if (tag == 93) c.body = PlayerBottle{player, slot, horizontal, vertical, stream};
        else if (tag == 94) c.body = PlayerPearl{player, slot, horizontal, vertical, stream};
        else c.body = PlayerSplash{player, slot, horizontal, vertical, stream};
        return valid_extension(c);
    }
    case 85: {
        PlayerBow bow;
        std::uint32_t yaw{}, pitch{};
        if (!r.player(bow.player) || !r.get(bow.slot) || !r.get(bow.ticks) ||
            !r.get(yaw) || !r.get(pitch) || !r.get(bow.stream)) return false;
        bow.yaw = std::bit_cast<float>(yaw);
        bow.pitch = std::bit_cast<float>(pitch);
        c.body = bow;
        return valid_extension(c);
    }
    case 83: {
        SetDefaultGameMode mode;
        if (!r.get(mode.mode)) return false;
        c.body = mode;
        return valid_extension(c);
    }
    case 50: case 82: case 84: {
        PlayerMode body;
        body.adventure = tag == 82;
        body.forced = tag == 84;
        if (!r.player(body.player) || !r.get(body.mode)) return false;
        c.body = body;
        return valid_extension(c);
    }
    case 51: {
        PlayerHurt body;
        std::uint32_t amount{};
        if (!r.player(body.player) || !r.get(amount) || !r.get(body.kind)) return false;
        body.amount = std::bit_cast<float>(amount);
        c.body = body;
        return true;
    }
    case 64: case 65: case 68: {
        PlayerKey player;
        EntityId target;
        std::uint8_t hand{};
        if (!r.player(player) || !r.get(target.value) || !r.get(hand)) return false;
        if (tag == 65) c.body = PlayerFeedAnimal{player, target, hand};
        else c.body = PlayerUseAnimal{player, target, hand, tag == 68};
        return valid_player_extension(c.body, c.dimension);
    }
    case 98: {
        SpawnAnimal body;
        std::uint8_t species{};
        if (!r.get(species) || !r.vec(body.position)) return false;
        body.species = static_cast<AnimalSpecies>(species);
        body.natural = true;
        c.body = body;
        return valid_extension(c);
    }
    case 59: case 69: case 73: case 74: case 75: case 76: case 77: case 78: case 90: case 96: {
        SpawnAnimal body;
        body.controlled_cow = tag == 69;
        body.mobile_cow = tag == 73;
        body.controlled_livestock = tag == 74 || tag == 75;
        body.mobile_livestock = tag == 76 || tag == 77;
        std::uint8_t species{}, timer{};
        if (!r.get(species) || !r.vec(body.position) || !within_border(body.position) ||
            !r.get(body.age) || !r.get(body.in_love) || !r.get(timer) || timer > 1) return false;
        body.species = static_cast<AnimalSpecies>(species);
        if ((tag != 96 && (tag == 78) != (body.species == AnimalSpecies::pig)) ||
            ((tag == 74 || tag == 76 || tag == 90) && body.species != AnimalSpecies::sheep) ||
            ((tag == 75 || tag == 77) && body.species != AnimalSpecies::chicken) ||
            !valid_animal(body.species, timer != 0)) return false;
        if (timer && !r.get(body.egg_lay_time.emplace())) return false;
        if (tag == 78 || tag == 90 || tag == 96) {
            std::uint8_t mode{};
            if (!r.get(mode) || mode > 2) return false;
            if (body.species == AnimalSpecies::cow) {
                body.controlled_cow = mode == 1;
                body.mobile_cow = mode == 2;
            } else {
                body.controlled_livestock = mode == 1;
                body.mobile_livestock = mode == 2;
            }
        }
        if (tag == 96) {
            std::uint8_t variant{};
            if (!r.get(variant) || !variant) return false;
            body.variant = static_cast<AnimalVariant>(variant);
        }
        if (tag == 90 && (!r.get(body.wool_color) || !body.wool_color)) return false;
        c.body = body;
        return valid_player_extension(c.body, c.dimension);
    }
    case 80: {
        PlayerWake body;
        if (!r.player(body.player)) return false;
        c.body = body;
        return valid_player_extension(c.body, c.dimension);
    }
    case 79: {
        SetPlayerSpawn body;
        std::uint32_t angle;
        if (!r.player(body.player) || !r.pos(body.position) || !r.get(angle)) return false;
        body.angle = std::bit_cast<float>(angle);
        c.body = body;
        return valid_player_extension(c.body, c.dimension);
    }
    case 58: case 66: {
        PlayerSneak body;
        if (!r.player(body.player)) return false;
        body.held = tag == 58;
        c.body = body;
        return valid_player_extension(c.body, c.dimension);
    }
    case 54: {
        PlayerRespawn body;
        if (!r.player(body.player) || !r.vec(body.position, true)) return false;
        c.body = body;
        return true;
    }
    case 55: {
        PlayerAttack body;
        std::uint8_t sprint;
        if (!r.player(body.player) || !r.player(body.target) || !r.get(body.charge_ticks) ||
            !r.get(body.shield_slot) || !r.get(sprint) || sprint > 1) return false;
        body.sprinting = sprint;
        c.body = body;
        return true;
    }
    case 53: {
        PlayerResume body;
        if (!r.player(body.player) || !r.get(body.held)) return false;
        c.body = body;
        return true;
    }
    case 52: case 56: {
        PlayerEffect body;
        if (!r.player(body.player) || !r.get(body.id) || !r.get(body.amplifier) || !r.get(body.duration)) return false;
        if (tag == 56) {
            std::uint8_t flags;
            if (!r.get(flags) || !flags || flags > 3) return false;
            body.hidden = (flags & 1) != 0;
            body.ambient = (flags & 2) != 0;
        }
        c.body = body;
        return true;
    }
    case 0: case 62: case 81: {
        SetBlock b;
        b.command_placement = tag != 0;
        std::uint8_t has{};
        if (!r.pos(b.pos) || !r.get(b.state) || !r.get(has) || has > 1) return false;
        if (has) {
            Generation g;
            if (!r.get(g.value)) return false;
            b.expected_generation = g;
        }
        if (tag == 81) {
            if (c.dimension != DimensionId::overworld) return false;
            PassiveSpawner cage;
            std::uint8_t species{};
            if (!r.get(species) || !r.get(cage.delay) || !r.get(cage.min_delay) || !r.get(cage.max_delay) ||
                !r.get(cage.count) || !r.get(cage.nearby) || !r.get(cage.activation_range) || !r.get(cage.spawn_range))
                return false;
            cage.species = static_cast<AnimalSpecies>(species);
            if (!cage.valid()) return false;
            b.spawner = cage;
        }
        c.body = b;
        return true;
    }
    case 1: { UseBlock b; if (!r.pos(b.pos)) return false; c.body = b; return true; }
    case 2:
    case 89: {
        InsertItem b;
        if (!r.pos(b.pos) || !r.get(b.slot) || !r.stack(b.stack)) return false;
        b.replace = tag == 89;
        c.body = std::move(b);
        return valid_extension(c);
    }
    case 3: {
        SpawnItem b;
        if (!r.vec(b.position) || !r.vec(b.velocity) || !r.stack(b.stack)) return false;
        c.body = b;
        return true;
    }
    case 4: { RemoveEntity b; if (!r.get(b.id.value)) return false; c.body = b; return true; }
    case 5: {
        AddTicket b; // a forced square
        if (!r.get(b.ticket) || !r.get(b.center.x) || !r.get(b.center.z) || !r.get(b.radius)) return false;
        c.body = b;
        return true;
    }
    case 6: { RemoveTicket b; if (!r.get(b.ticket)) return false; c.body = b; return true; }
    case 7: case 24: case 25: case 47: case 60: case 99: {
        PlayerUse b;
        std::uint8_t face{}, horizontal{}, look{}, sneaking{}, survival{};
        if (!r.player(b.player) || !r.get(b.slot) || !r.pos(b.pos) || !r.get(face) || !r.get(horizontal) || !r.get(look)
            || !r.get(sneaking) || !r.get(survival) || !r.get(b.reach) || !r.get(b.free))
            return false;
        if (face > 5 || horizontal > 5 || look > 5 || sneaking > 1 || survival > 1 || b.reach > 3 || b.free > 3) return false;
        if (tag >= 24) {
            std::uint32_t x{}, y{}, z{};
            if (!r.get(x) || !r.get(y) || !r.get(z)) return false;
            b.cursor_x = std::bit_cast<float>(x);
            b.cursor_y = std::bit_cast<float>(y);
            b.cursor_z = std::bit_cast<float>(z);
            for (const float v : {b.cursor_x, b.cursor_y, b.cursor_z})
                if (!(v >= 0.0f && v <= 1.0f)) return false;
        }
        if (tag == 25 || tag == 47 || tag == 60 || tag == 99) {
            std::uint32_t yaw{};
            if (!r.get(yaw)) return false;
            b.yaw = std::bit_cast<float>(yaw);
            if (!(b.yaw >= -360.0f && b.yaw <= 360.0f)) return false;
        }
        b.face = static_cast<Direction>(face);
        b.horizontal = static_cast<Direction>(horizontal);
        b.look = static_cast<Direction>(look);
        if (!is_horizontal(b.horizontal)) return false;
        // Earlier uses have the yaw of their horizontal facing.
        if (tag == 7 || tag == 24)
            b.yaw = b.horizontal == Direction::south ? 0.0f : b.horizontal == Direction::west ? 90.0f : b.horizontal == Direction::north ? 180.0f : 270.0f;
        b.sneaking = sneaking == 1;
        b.survival = survival == 1;
        b.spared = tag == 47;
        std::uint8_t stream = tag == 60;
        b.cooling = tag == 99;
        if (b.cooling && (!r.get(stream) || stream > 1)) return false;
        if (stream && !r.get(b.wear_stream.emplace())) return false;
        c.body = b;
        return !b.cooling || valid_player_extension(c.body, c.dimension);
    }
    case 26: case 67: {
        PlayerUseItem b;
        b.trace_view = tag == 67;
        std::uint32_t yaw{}, pitch{};
        std::uint64_t reach{};
        std::uint8_t survival{}, hit{};
        if (!r.player(b.player) || !r.get(b.slot) || !r.vec(b.eye) || !r.get(yaw) || !r.get(pitch) || !r.get(reach) || !r.get(survival)
            || !r.get(hit))
            return false;
        b.yaw = std::bit_cast<float>(yaw);
        b.pitch = std::bit_cast<float>(pitch);
        b.reach = std::bit_cast<double>(reach);
        if (!(b.yaw >= -360.0f && b.yaw <= 360.0f) || !(b.pitch >= -90.0f && b.pitch <= 90.0f) || !(b.reach >= 0.0 && b.reach <= 64.0)
            || survival > 1 || hit > 1)
            return false;
        b.survival = survival == 1;
        if (hit == 1) {
            BlockHit h;
            std::uint8_t face{};
            std::uint32_t x{}, y{}, z{};
            if (!r.pos(h.pos) || !r.get(face) || face > 5 || !r.get(x) || !r.get(y) || !r.get(z)) return false;
            h.face = static_cast<Direction>(face);
            h.cursor_x = std::bit_cast<float>(x);
            h.cursor_y = std::bit_cast<float>(y);
            h.cursor_z = std::bit_cast<float>(z);
            for (const float v : {h.cursor_x, h.cursor_y, h.cursor_z})
                if (!(v >= 0.0f && v <= 1.0f)) return false;
            b.hit = h;
        }
        c.body = b;
        return valid_player_extension(c.body, c.dimension);
    }
    case 8: case 46: case 61: {
        PlayerBreak b;
        std::uint8_t survival{};
        if (!r.player(b.player) || !r.pos(b.pos) || !r.get(survival) || survival > 1 || !r.get(b.slot)) return false;
        b.survival = survival == 1;
        b.spared = tag == 46;
        if (tag == 61 && !r.get(b.wear_stream.emplace())) return false;
        c.body = b;
        return true;
    }
    case 9: {
        AddTicket b; // a forced square; the load radius is not kept
        std::uint8_t load_radius{};
        if (!r.get(b.ticket) || !r.get(b.center.x) || !r.get(b.center.z) || !r.get(b.radius) || !r.get(load_radius)) return false;
        c.body = b;
        return true;
    }
    case 10: {
        SetPlayerSlot b;
        if (!r.player(b.player) || !r.get(b.slot) || !r.stack(b.stack)) return false;
        c.body = b;
        return true;
    }
    case 11: {
        PickUp b;
        std::uint8_t creative{};
        if (!r.player(b.player) || !r.get(b.entity.value) || !r.get(b.selected) || !r.get(creative) || creative > 1) return false;
        b.creative = creative == 1;
        c.body = b;
        return true;
    }
    case 12: {
        DropItem b;
        std::uint8_t whole{};
        if (!r.player(b.player) || !r.get(b.slot) || !r.get(whole) || whole > 1 || !r.vec(b.position) || !r.vec(b.velocity)) return false;
        b.whole_stack = whole == 1;
        c.body = b;
        return true;
    }
    case 13: {
        ContainerClick b;
        std::uint8_t has{}, creative{};
        if (!r.player(b.player) || !r.get(has) || has > 1) return false;
        if (has) {
            BlockPos p;
            if (!r.pos(p)) return false;
            b.container = p;
        }
        if (!r.get(b.slot) || !r.get(b.button) || !r.get(b.mode) || b.mode > 6 || !r.get(creative) || creative > 1
            || !r.vec(b.drop_position) || !r.vec(b.drop_velocity))
            return false;
        b.creative = creative == 1;
        c.body = b;
        return true;
    }
    case 14:
    case 28:
    case 35: {
        CloseContainer b;
        if (!r.player(b.player) || !r.vec(b.drop_position) || !r.vec(b.drop_velocity)) return false;
        b.drop = tag == 28;
        if (tag == 35) {
            std::uint8_t drop{};
            BlockPos p;
            if (!r.get(drop) || drop > 1 || !r.pos(p)) return false;
            b.drop = drop == 1;
            b.container = p;
        }
        c.body = b;
        return true;
    }
    case 15: {
        PlayerDeath b;
        if (!r.player(b.player) || !r.vec(b.position)) return false;
        c.body = b;
        return true;
    }
    case 16: {
        AddTicket b;
        std::uint8_t type{};
        if (!r.get(b.ticket) || !r.get(b.center.x) || !r.get(b.center.z) || !r.get(b.radius) || !r.get(type) || !r.get(b.level)
            || !r.get(b.lifetime) || type >= ticket_type_count)
            return false;
        b.type = static_cast<TicketType>(type);
        c.body = b;
        return true;
    }
    case 17:
    case 36: {
        PlayerPresence b;
        std::uint8_t spectator{}, present{};
        if (!r.player(b.player) || !r.vec(b.position, player_commands) || !r.get(spectator) || !r.get(present) || spectator > 1 || present > 1) return false;
        if (tag == 36 && (!r.get(b.held) || b.held == 0 || (!player_commands && b.held > 8))) return false;
        b.spectator = spectator == 1;
        b.present = present == 1;
        c.body = b;
        return true;
    }
    case 18: c.body = LevelsStarted{}; return true;
    case 19: {
        SetGameRule b;
        std::uint8_t length{};
        if (!r.get(length) || length == 0 || length > max_game_rule_name || !r.bytes(length, b.name) || !r.get(b.value)) return false;
        if (!std::ranges::all_of(b.name, [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'); })) return false;
        c.body = b;
        return true;
    }
    case 20: {
        SetDayTime b;
        if (!r.get(b.time) || b.time < 0) return false;
        c.body = b;
        return true;
    }
    case 27: {
        SetDifficulty b;
        if (!r.get(b.difficulty) || b.difficulty > max_difficulty) return false;
        c.body = b;
        return true;
    }
    case 29:
    case 34: {
        ContainerButton b;
        b.creative = tag == 34;
        std::uint8_t has{};
        if (!r.player(b.player) || !r.get(has) || has > 1) return false;
        if (has) {
            BlockPos p;
            if (!r.pos(p)) return false;
            b.container = p;
        }
        if (!r.get(b.button)) return false;
        c.body = b;
        return true;
    }
    case 32: {
        RenameItem b;
        std::uint16_t length{};
        std::uint8_t creative{};
        if (!r.player(b.player) || !r.get(length) || length > 4 * max_item_name || !r.bytes(length, b.name) || !r.get(creative) || creative > 1)
            return false;
        b.creative = creative == 1;
        c.body = b;
        return true;
    }
    case 33: {
        ChangeExperience b;
        std::uint8_t levels{}, set{};
        if (!r.player(b.player) || !r.get(b.amount) || !r.get(levels) || levels > 1 || !r.get(set) || set > 1) return false;
        b.levels = levels == 1;
        b.set = set == 1;
        c.body = b;
        return true;
    }
    case 41: {
        SetBeacon b;
        std::uint8_t has{};
        std::int32_t primary{}, secondary{};
        if (!r.player(b.player) || !r.get(has) || has > 1) return false;
        if (has) {
            BlockPos p;
            if (!r.pos(p)) return false;
            b.container = p;
        }
        if (!r.get(primary) || !r.get(secondary) || primary < 0 || secondary < 0 || primary > max_beacon_effect + 1
            || secondary > max_beacon_effect + 1)
            return false;
        if (primary > 0) b.primary = primary - 1;
        if (secondary > 0) b.secondary = secondary - 1;
        c.body = b;
        return true;
    }
    case 45: {
        LoseExperience b;
        std::uint8_t drops{};
        if (!r.player(b.player) || !r.vec(b.at) || !r.get(drops) || drops > 1) return false;
        b.drops = drops == 1;
        c.body = b;
        return true;
    }
    case 44: {
        WearHeld b;
        if (!r.player(b.player) || !r.get(b.slot)
            || ((b.slot < hotbar_first || b.slot >= hotbar_first + 9) && b.slot != offhand_slot && (b.slot < 5 || b.slot > 8)) || !r.get(b.item)
            || !r.get(b.amount)
            || b.amount < 1 || b.amount > max_held_wear)
            return false;
        c.body = b;
        return true;
    }
    case 43: case 48: {
        WearArmor b;
        std::uint8_t fire{};
        if (!r.player(b.player) || !r.get(b.amount) || b.amount < 1 || b.amount > max_armor_wear || !r.get(fire) || fire > 1) return false;
        b.fire = fire == 1;
        if (tag == 48) {
            for (auto& spared : b.spared)
                if (!r.get(spared) || spared < 0 || spared > b.amount) return false;
            if (b.spared == std::array<std::int32_t, 4>{}) return false; // tag 43's form
        }
        c.body = b;
        return true;
    }
    case 42: case 57: case 100: {
        ConsumeItem b;
        b.with_components = tag == 57;
        b.resolved = tag == 100;
        std::uint8_t creative{};
        if (!r.player(b.player) || !r.get(b.slot) || !(b.slot == offhand_slot || (b.slot >= hotbar_first && b.slot < hotbar_first + 9)))
            return false;
        if (!r.stack(b.stack) || !r.get(creative) || creative > 1 || !r.vec(b.eye)) return false;
        b.creative = creative == 1;
        c.body = b;
        return valid_extension(c);
    }
    case 40: {
        SwapHands b;
        if (!r.player(b.player) || !r.get(b.slot) || b.slot < hotbar_first || b.slot >= hotbar_first + 9) return false;
        c.body = b;
        return true;
    }
    case 39: {
        EditBook b;
        const auto text = [&](std::string& s, std::size_t max) {
            std::uint16_t n{};
            return r.get(n) && n <= max && r.bytes(n, s);
        };
        std::uint8_t pages{}, titled{};
        if (!r.player(b.player) || !r.get(b.slot) || !(b.slot == offhand_slot || (b.slot >= hotbar_first && b.slot < hotbar_first + 9))) return false;
        if (!r.get(pages) || pages > max_book_pages) return false;
        b.pages.resize(pages);
        for (auto& p : b.pages)
            if (!text(p, 3 * max_page_units)) return false;
        if (!r.get(titled) || titled > 1) return false;
        if (titled) {
            std::string title;
            if (!text(title, 3 * max_title_units)) return false;
            b.title = std::move(title);
        }
        if (!text(b.author, max_author_bytes)) return false;
        c.body = std::move(b);
        return true;
    }
    case 38: {
        KnowRecipes b;
        std::uint32_t n{};
        std::uint8_t flags{};
        if (!r.player(b.player) || !r.get(n) || n > max_known_recipes) return false;
        b.recipes.resize(n);
        for (auto& recipe : b.recipes)
            if (!r.get(recipe)) return false;
        if (!r.get(flags) || flags > 3) return false;
        b.known = (flags & 1) != 0;
        b.replace = (flags & 2) != 0;
        c.body = std::move(b);
        return true;
    }
    case 37: {
        PlaceRecipe b;
        std::uint8_t has{}, all{};
        if (!r.player(b.player) || !r.get(has) || has > 1) return false;
        if (has) {
            BlockPos p;
            if (!r.pos(p)) return false;
            b.container = p;
        }
        if (!r.get(b.kind) || b.kind > 3 || !r.get(b.recipe) || !r.get(all) || all > 1 || !r.get(b.selected)) return false;
        if (b.selected < hotbar_first || b.selected >= hotbar_first + 9) return false;
        b.all = all == 1;
        c.body = b;
        return true;
    }
    case 30: {
        SetSlotEnabled b;
        std::uint8_t has{}, enabled{};
        if (!r.player(b.player) || !r.get(has) || has > 1) return false;
        if (has) {
            BlockPos p;
            if (!r.pos(p)) return false;
            b.container = p;
        }
        if (!r.get(b.slot) || !r.get(enabled) || enabled > 1) return false;
        b.enabled = enabled == 1;
        c.body = b;
        return true;
    }
    case 22: case 63: case 70: {
        SpawnItem b;
        b.command_summon = tag != 22;
        b.no_gravity = tag == 70;
        if (!r.vec(b.position) || !r.vec(b.velocity) || !r.stack(b.stack) || !r.get(b.pickup_delay) || !r.get(b.age)) return false;
        if (tag == 22 && b.pickup_delay == 0 && b.age == 0) return false; // written as tag 3
        c.body = b;
        return valid_extension(c);
    }
    case 23: case 31: {
        SummonEntity b;
        std::uint8_t length{};
        if (!r.get(length) || length == 0 || length > max_entity_type || !r.bytes(length, b.type) || !r.vec(b.position)
            || !r.vec(b.velocity) || !r.get(b.fuse) || !r.get(b.fire))
            return false;
        if (tag == 31 && (!r.get(b.value) || !r.get(b.count) || !r.get(b.age) || (b.value == 0 && b.count == 1 && b.age == 0))) return false;
        if (!valid_entity_type(b.type)) return false;
        c.body = b;
        return true;
    }
    case 21: {
        SetWeather b;
        std::uint8_t kind{};
        if (!r.get(kind) || kind >= weather_kind_count || !r.get(b.duration) || b.duration < 0) return false;
        b.kind = static_cast<WeatherKind>(kind);
        c.body = b;
        return true;
    }
    default: return false;
    }
}

Result<void> check_structure(const ReplayLog& log, const ReplayLimits& limits) {
    if (log.bundle_id.empty() || log.bundle_id.size() > limits.max_bundle_id) return std::unexpected(ErrorCode::malformed_record);
    if (log.rules_id.empty() || log.rules_id.size() > limits.max_bundle_id) return std::unexpected(ErrorCode::malformed_record);
    if (log.block_registry_id.empty() || log.block_registry_id.size() > limits.max_bundle_id)
        return std::unexpected(ErrorCode::malformed_record);
    if (log.ticks.size() > limits.max_ticks) return std::unexpected(ErrorCode::record_too_large);
    std::optional<Tick> last_tick;
    std::optional<std::uint64_t> last_admission;
    for (const auto& t : log.ticks) {
        if (last_tick && t.tick <= *last_tick) return std::unexpected(ErrorCode::malformed_record);
        last_tick = t.tick;
        if (t.commands.size() > limits.max_commands_per_tick) return std::unexpected(ErrorCode::record_too_large);
        for (const auto& c : t.commands) {
            if (!valid_dimension(static_cast<std::uint8_t>(c.dimension))) return std::unexpected(ErrorCode::malformed_record);
            if (const auto* p = std::get_if<PlayerPresence>(&c.body); p && !has_player_rules(log.rules_id) &&
                (p->held > 8 || !finite(p->position))) return std::unexpected(ErrorCode::malformed_record);
            const auto tag = tag_of(c.body);
            if (tag >= 49 && !has_player_rules(log.rules_id)) return std::unexpected(ErrorCode::rules_mismatch);
            if (!valid_extension(c)) return std::unexpected(ErrorCode::malformed_record);
            // New extensions use the same rule-set gate as replay and admission.
            // Keep the historical checks above for the original tags.
            if (tag >= 69 && !supports_extension(c, log.rules_id, log.bundle_id))
                return std::unexpected(ErrorCode::rules_mismatch);
            if (last_admission && c.admission <= *last_admission) return std::unexpected(ErrorCode::malformed_record);
            last_admission = c.admission;
        }
    }
    return {};
}
} // namespace

Result<std::vector<std::byte>> encode_replay(const ReplayLog& log, const ReplayLimits& limits) {
    if (auto ok = check_structure(log, limits); !ok) return std::unexpected(ok.error());
    Writer w;
    for (auto b : magic) w.put(b);
    w.put(has_player_rules(log.rules_id) ? format_version : std::uint16_t{24});
    for (const auto* id : {&log.bundle_id, &log.rules_id, &log.block_registry_id}) {
        w.put(static_cast<std::uint16_t>(id->size()));
        for (char ch : *id) w.put(static_cast<std::uint8_t>(ch));
    }
    w.put(log.seed);
    w.put(static_cast<std::uint32_t>(log.ticks.size()));
    for (const auto& t : log.ticks) {
        write_tick(w, t);
        if (w.out.size() > limits.max_bytes) return std::unexpected(ErrorCode::record_too_large);
    }
    if (w.out.size() > limits.max_bytes) return std::unexpected(ErrorCode::record_too_large);
    return std::move(w.out);
}

Result<ReplayLog> decode_replay(std::span<const std::byte> bytes, const ReplayLimits& limits) {
    if (bytes.size() > limits.max_bytes) return std::unexpected(ErrorCode::record_too_large);
    Reader r(bytes);
    for (auto expected : magic) {
        std::uint8_t b{};
        if (!r.get(b) || b != expected) return std::unexpected(ErrorCode::malformed_record);
    }
    std::uint16_t version{}, id_length{};
    if (!r.get(version) || version < oldest_version || version > format_version) return std::unexpected(ErrorCode::malformed_record);
    r.components(version >= 5);
    r.levels(version >= 6);
    r.doubles(version >= 11);
    ReplayLog log;
    std::vector<std::string*> ids{&log.bundle_id, &log.rules_id};
    if (version >= 4) ids.push_back(&log.block_registry_id);
    else log.block_registry_id = version_3_registry;
    for (auto* id : ids) {
        if (!r.get(id_length) || id_length == 0 || id_length > limits.max_bundle_id || !r.bytes(id_length, *id))
            return std::unexpected(ErrorCode::malformed_record);
    }
    if ((version == 25) != (has_player_rules(log.rules_id))) return std::unexpected(ErrorCode::rules_mismatch);
    std::uint32_t tick_count{};
    if (!r.get(log.seed) || !r.get(tick_count)) return std::unexpected(ErrorCode::malformed_record);
    if (tick_count > limits.max_ticks) return std::unexpected(ErrorCode::record_too_large);
    log.ticks.reserve(tick_count);
    for (std::uint32_t i = 0; i < tick_count; ++i) {
        TickInput t;
        std::uint32_t count{};
        if (!r.get(t.tick) || !r.get(count)) return std::unexpected(ErrorCode::malformed_record);
        if (count > limits.max_commands_per_tick) return std::unexpected(ErrorCode::record_too_large);
        t.commands.resize(count);
        for (auto& c : t.commands)
            if (!decode_command(r, c, version >= 25 && has_player_rules(log.rules_id))) return std::unexpected(ErrorCode::malformed_record);
        log.ticks.push_back(std::move(t));
    }
    if (!r.finished()) return std::unexpected(ErrorCode::malformed_record);
    if (auto ok = check_structure(log, limits); !ok) return std::unexpected(ok.error());
    return log;
}

std::vector<std::byte> encode_tick_input(const TickInput& input) {
    if (!std::ranges::all_of(input.commands, valid_extension)) throw std::invalid_argument("invalid player extension");
    Writer w;
    write_tick(w, input);
    return std::move(w.out);
}

Result<std::vector<std::byte>> encode_tick_input(const TickInput& input, const ReplayLimits& limits) {
    if (input.commands.size() > limits.max_commands_per_tick || input.commands.size() > UINT32_MAX)
        return std::unexpected(ErrorCode::record_too_large);
    if (!std::ranges::all_of(input.commands, valid_extension)) return std::unexpected(ErrorCode::malformed_record);
    Writer counter;
    counter.remaining = limits.max_bytes;
    write_tick(counter, input);
    if (counter.too_large) return std::unexpected(ErrorCode::record_too_large);

    Writer w;
    w.out.reserve(limits.max_bytes - *counter.remaining);
    write_tick(w, input);
    if (w.out.size() > limits.max_bytes) return std::unexpected(ErrorCode::record_too_large);
    return std::move(w.out);
}

Result<TickInput> decode_tick_input(std::span<const std::byte> bytes, const ReplayLimits& limits, bool components, bool levels,
                                    bool doubles, bool player_commands) {
    if (bytes.size() > limits.max_bytes) return std::unexpected(ErrorCode::record_too_large);
    Reader r(bytes, components, levels);
    r.doubles(doubles);
    TickInput t;
    std::uint32_t count{};
    if (!r.get(t.tick) || !r.get(count)) return std::unexpected(ErrorCode::malformed_record);
    if (count > limits.max_commands_per_tick) return std::unexpected(ErrorCode::record_too_large);
    t.commands.resize(count);
    for (auto& c : t.commands)
        if (!decode_command(r, c, player_commands)) return std::unexpected(ErrorCode::malformed_record);
    if (!r.finished()) return std::unexpected(ErrorCode::malformed_record);
    return t;
}

Result<void> check_replay_rules(const ReplayLog& log, const VersionBundle& bundle) noexcept {
    if (!bundle.rules) return std::unexpected(ErrorCode::unsupported_version);
    if (log.bundle_id != bundle.id || log.rules_id != bundle.rules->id || log.block_registry_id != bundle.rules->block_registry)
        return std::unexpected(ErrorCode::rules_mismatch);
    for (const auto& tick : log.ticks)
        if (!supports_extensions(tick.commands, log.rules_id, log.bundle_id)) return std::unexpected(ErrorCode::unsupported);
    return {};
}

} // namespace circuit::contracts
