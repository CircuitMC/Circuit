// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/equipment_record.hpp>
#include <utility>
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
        component_patch(s.components);
    }
    void component_patch(const ComponentPatch& patch) {
        if (!remaining) return write_patch(out, patch);
        // Count write_patch's protocol, added and removed entries, and typed
        // trailer without materializing repeated copies of shared values.
        count(4);
        if (!patch.empty()) {
            if (patch.added().size() > UINT16_MAX || patch.removed().size() > UINT16_MAX) {
                too_large = true;
                return;
            }
            count(2 + 6 * patch.added().size() + 2 + 2 * patch.removed().size() + 6);
            count(patch.value_bytes());
        }
    }
    void player(PlayerKey k) { put(k.hi); put(k.lo); }
    void actor(const BoundActor& a) {
        put(a.id.value);
        put(a.high);
        put(a.low);
        put(std::to_underlying(a.level));
    }
    void read(const SlotRead& value) {
        player(value.player);
        put(value.slot);
        stack(value.stack);
    }
    std::vector<std::byte> out;
    std::optional<std::size_t> remaining;
    bool too_large{};

private:
    void count(std::size_t n) {
        if (n > *remaining) too_large = true;
        else *remaining -= n;
    }
};

// Tag 309 begins with the hardcore flag of the server rules, or with this
// before an item use that the spawn protection binds.
constexpr std::uint8_t guarded_use = 2;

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
    bool operation(std::optional<WorldOperation>& value) {
        std::size_t used{};
        value = read_operation(in_.subspan(at_), used);
        at_ += used;
        return value.has_value();
    }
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
        return !components_ || component_patch(s.components);
    }
    bool component_patch(ComponentPatch& result) {
        auto rest = in_.subspan(at_);
        const auto size = rest.size();
        auto patch = read_patch(rest);
        if (!patch) return false;
        at_ += size - rest.size();
        result = std::move(*patch);
        return true;
    }
    void components(bool on) { components_ = on; }
    void levels(bool on) { levels_ = on; }
    [[nodiscard]] bool levels() const { return levels_; }
    [[nodiscard]] bool current_encoding() const { return components_ && levels_ && doubles_; }
    bool player(PlayerKey& k) { return get(k.hi) && get(k.lo); }
    bool actor(BoundActor& a) {
        std::uint8_t level{};
        if (!get(a.id.value) || !get(a.high) || !get(a.low) || !get(level) || !valid_dimension(level)) return false;
        a.level = static_cast<DimensionId>(level);
        return true;
    }
    bool read(SlotRead& value) { return player(value.player) && get(value.slot) && stack(value.stack); }
    bool bytes(std::size_t n, std::string& s) {
        if (in_.size() - at_ < n) return false;
        s.assign(reinterpret_cast<const char*>(in_.data() + at_), n);
        at_ += n;
        return true;
    }
    bool read_hive(apiary::Record& value) {
        std::uint32_t size{};
        if (!get(size) || size > apiary::max_payload || size > in_.size() - at_) return false;
        auto decoded = apiary::decode(in_.subspan(at_, size));
        if (!decoded) return false;
        value = std::move(*decoded);
        at_ += size;
        return true;
    }
    bool read_plan(cage_plan::Record& value) {
        std::uint32_t size{};
        if (!get(size) || size > trial::max_payload || size > in_.size() - at_) return false;
        auto decoded = cage_plan::decode(in_.subspan(at_, size));
        if (!decoded) return false;
        value = std::move(*decoded);
        at_ += size;
        return true;
    }
    bool read_editor(editor::Record& value) {
        std::uint32_t size{};
        if (!get(size) || size > in_.size() - at_) return false;
        auto decoded = editor::decode(in_.subspan(at_, size));
        if (!decoded) return false;
        value = std::move(*decoded);
        at_ += size;
        return true;
    }
    bool read_template(editor::TemplateHandle& value) {
        std::uint32_t size{};
        if (!get(size) || size > in_.size() - at_) return false;
        auto decoded = editor::decode_template(in_.subspan(at_, size));
        if (!decoded) return false;
        value = std::make_shared<const editor::Template>(std::move(*decoded));
        at_ += size;
        return true;
    }
    bool trial_cell(trial::Record& value, bool vault) {
        std::uint32_t size{};
        if (!get(size) || size > trial::max_payload || size > in_.size() - at_) return false;
        auto decoded = trial::decode(in_.subspan(at_, size), vault);
        if (!decoded) return false;
        value = std::move(*decoded);
        at_ += size;
        return true;
    }
    bool component(Blob& value) {
        std::uint32_t size{};
        if (!get(size) || size > CommandMemory::max_component || size > in_.size() - at_) return false;
        const auto part = in_.subspan(at_, size);
        value = Blob(std::vector<std::byte>(part.begin(), part.end()));
        at_ += size;
        return true;
    }
    bool literal(StorageLiteral& value, std::size_t& remaining) {
        std::uint32_t size{};
        if (!get(size) || size > remaining || size > in_.size() - at_) return false;
        auto decoded = StorageLiteral::read(in_.subspan(at_, size));
        if (!decoded) return false;
        at_ += size;
        remaining -= size;
        value = std::move(*decoded);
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

// 178 binds a player's accepted login name for in-world commands.
// 168 toggles the host's command block setting, 169 supplies a full
// memory on placement, 170 edits one from an authorized player and
// 171 captures a placement result with its memory. 172 changes a
// placed memory after checking the exact expected contents.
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
// Tags 101 and 102 append a single bundle index to tags 13 and 12
// respectively. An ordinary click or drop keeps its original bytes.
// Tags 193..195 add a command cart summon, a cart editor input and
// command cart placement. Earlier cart tags keep their old ranges.
// Tag 164 adds device data to a furnace or TNT cart summon.
// Tag 165 is a rail placement with a required cart item code, and
// tag 166 a hand use on a furnace cart, with no attack variant.
// Tag 167 follows tag 105 with a nonzero u16 internal item id. The
// command can only place that item on a supported plain surface.
// Tags 137, 138 and 140 use tag 105's layout for sponges, bells and
// campfires. On 138 and 140, bit 2 selects placement. A clear bit
// requests a bell strike or an insertion into a campfire.
// Tag 141 uses bit 2 to preserve an inside hit on scaffolding.
// Tag 145 uses it to distinguish placement from interaction with an existing
// sign. Tag 146 records the submitting player, cell, face and four lines.
// Tag 147 records the horn user and the inventory hand slot.
// Tag 149 stores the crystal orientation, base, immunity and optional beam.
// Historical tag 23 does not imply a crystal with defaults.
// Tag 144 uses a discriminator before the position. Zero selects a
// husk. Four selects a wither skeleton. Tag 111 stays limited to 1..3.
// Tag 136 extends tag 38 by one named player journal. A zero length clears it.
// Tag 135 opens one addressed chest with its observed signed seed.
// Tags 129 (jukebox), 132 (flower pot), 133 (tripwire) and 134 (decorated pot) follow the layout of 105.
// Tag 105 restricts a block use to launching a firework. The flag
// byte after yaw carries a wear stream (bit 0) and cooling (bit 1).
// Tag 104 has tag 85's hand, time, aim and stream, but a distinct
// weapon. A zero duration releases already stored projectiles.
// Tags 103 (zombie) and 107 (drowned) share a body. The high bit alone
// denotes no NBT. Otherwise motion, rotation, health, fire, a six-slot
// equipment mask and one stack per occupied slot follow.
// Each throw has an independent random stream.
// Tag 90 carries a sheep profile and a nonzero wool color.
// Tag 89 assigns one container slot, using the same payload as additive tag 2.
// Tag 86 reports an active shield for a single tick.
// Tag 84 is a forced mode change using tag 50's fields.
// Tag 83 sets the default game mode with one unsigned byte.
// Tag 82 uses tag 50's payload for a v15 adventure switch.
// Tag 81 adds a single species and seven signed short fields to tag 62.
// Tag 125 retains the seven shorts but requires a non-farm spawner code.
// 127/128 use the layouts of 10/67 for protocol 772 body and saddle slots.
// Tags 63 and 70 are command-summoned items with both counters even if zero.
// Tag 70 alone disables gravity. The payload is identical to tag 63.
// Tags 64 and 65 identify the player, the current simulation ID and the hand.
// They distinguish bucket use from feeding even when the held item changes.
// A single byte through tag 254. Escape 255 introduces a little-endian
// u16 tag, with no second representation for the old command bytes.
std::uint16_t tag_of(const CommandBody& body) {
    if (const auto* set = contracts::get_if<SetBlock>(&body); set && set->editor) return 308;
    if (contracts::holds_alternative<EditEditor>(body)) return 308;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->barred) return 308;
    if (const auto* set = contracts::get_if<SetBlock>(&body); set && set->plan) return 305;
    if (const auto* set = contracts::get_if<SetBlock>(&body); set && set->heart) return 297;
    if (const auto* set = contracts::get_if<SetBlock>(&body); set && set->hive) return set->hive->has_extra() ? 324 : 292;
    if (const auto* set = contracts::get_if<SetBlock>(&body); set && set->treasure) return 255;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->brush_only) return 254;
    if (const auto* edit = contracts::get_if<ScoreMutation>(&body)) {
        if (std::holds_alternative<TeamWrite>(edit->write)) return 212;
        if (const auto* def = std::get_if<ScoreMutation::Create>(&edit->write); def && def->extended()) return 213;
        return std::holds_alternative<ScoreControl>(edit->write) ? 214 : 71;
    }
    if (contracts::holds_alternative<BossMutation>(body)) return 72;
    if (contracts::holds_alternative<CommandStorage>(body)) return 95;
    if (const auto* set = contracts::get_if<SetCommandBlocks>(&body)) return set->force_modes ? 202 : 168;
    if (const auto* change = contracts::get_if<ChangeBlockData>(&body)) return change->output ? 196 : 172;
    if (contracts::holds_alternative<BindPlayerName>(body)) return 178;
    if (const auto* set = contracts::get_if<SetBlock>(&body); set && set->trial) return set->trial.vault() ? 177 : 176;
    if (const auto* set = contracts::get_if<SetBlock>(&body); set && set->program) return 169;
    if (const auto* edit = contracts::get_if<EditCommandBlock>(&body)) return edit->cart.value ? 194 : 170;
    if (const auto* place = contracts::get_if<StoredPlacement>(&body); place && place->loot && place->loot->extended()) return 325;
    if (const auto* place = contracts::get_if<StoredPlacement>(&body))
        return place->read ? 317 : place->operation ? (std::holds_alternative<SetAttribute>(*place->operation) ? 326 : 303) : place->effect ? 211 : !place->actors.empty() ? 210 : place->summon ? 209 : place->loot ? 199 : place->writes_block_data() ? 197 : place->program ? 171 : place->conditional() ? 124 : 122;
    if (contracts::holds_alternative<PlayerFishing>(body)) return 123;
    if (contracts::holds_alternative<PlayerMove>(body)) return 49;
    if (const auto* mode = contracts::get_if<PlayerMode>(&body)) return mode->forced ? 84 : mode->adventure ? 82 : 50;
    if (contracts::holds_alternative<PlayerHurt>(body)) return 51;
    if (const auto* e = contracts::get_if<PlayerEffect>(&body)) return e->hidden || e->ambient ? 56 : 52;
    if (contracts::holds_alternative<PlayerResume>(body)) return 53;
    if (contracts::holds_alternative<PlayerRespawn>(body)) return 54;
    if (const auto* hit = contracts::get_if<PlayerAttackAnimal>(&body)) return hit->dragon_part ? 157 : 88;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->dragon) return 156;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->cart)
        return summon->cart->loot ? 299 : std::holds_alternative<CommandCart>(summon->cart->device) ? 193 :
               std::holds_alternative<std::monostate>(summon->cart->device) ? 154 : 164;
    if (const auto* close = contracts::get_if<CloseContainer>(&body); close && close->cart.value) return 155;
    if (contracts::holds_alternative<PlayerMount>(body)) return 242;
    if (const auto* boat = contracts::get_if<PlayerBoat>(&body)) {
        if (boat->action == PlayerBoat::Action::place) return 204;
        if (boat->action == PlayerBoat::Action::rail_input) return 301;
        return boat->action >= PlayerBoat::Action::paddles ? 207 : 206;
    }
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->boat) return summon->boat->loot ? 300 : 205;
    if (const auto* cart = contracts::get_if<PlayerCart>(&body)) return cart->stoke ? 166 : 151;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->trial_egg_only) return 174;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->vault_key_only) return 175;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->place_item) return 167;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->cart_only)
        return use->cart_item == CartItem::command ? 195 : use->cart_item == CartItem::standard ? 152 : 165;
    if (const auto* click = contracts::get_if<ContainerClick>(&body); click && click->cart.value) return 153;
    if (contracts::holds_alternative<PlayerHorn>(body)) return 147;
    if (contracts::holds_alternative<PlayerSignUpdate>(body)) return 146;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && (use->sign_only || use->place_sign_only)) return 145;
    if (contracts::holds_alternative<PlayerStatistic>(body)) return 142;
    if (contracts::holds_alternative<PlayerHitBlock>(body)) return 312;
    if (contracts::holds_alternative<LootGrant>(body)) return 143;
    if (contracts::holds_alternative<ResolveLoot>(body)) return 135;
    if (const auto* item = contracts::get_if<InsertItem>(&body)) return item->read ? 316 : item->replace ? 89 : 2;
    if (contracts::holds_alternative<PlayerGive>(body)) return 87;
    if (contracts::holds_alternative<PlayerShield>(body)) return 86;
    if (contracts::holds_alternative<PlayerSnowball>(body)) return 91;
    if (contracts::holds_alternative<PlayerEgg>(body)) return 92;
    if (contracts::holds_alternative<PlayerBottle>(body)) return 93;
    if (contracts::holds_alternative<PlayerPearl>(body)) return 94;
    if (contracts::holds_alternative<PlayerLingering>(body)) return 200;
    if (contracts::holds_alternative<PlayerWindCharge>(body)) return 192;
    if (contracts::holds_alternative<PlayerSplash>(body)) return 97;
    if (const auto* spawn = contracts::get_if<SpawnZombie>(&body))
        return spawn->husk ? 144 : spawn->zombified_piglin ? 114 : spawn->drowned ? 107 : 103;
    if (const auto* spawn = contracts::get_if<SpawnSkeleton>(&body))
        return spawn->species == SkeletonSpecies::wither_skeleton ? 144 : 111;
    if (const auto* resident = contracts::get_if<SpawnResident>(&body)) {
        if (!resident->history.empty()) return resident->infected ? 237 : 236;
        return resident->infected ? 184 : 183;
    }
    if (contracts::holds_alternative<PlayerVisit>(body)) return 185;
    if (const auto* trade = contracts::get_if<PlayerMerchant>(&body)) return trade->extended() ? 238 : 186;
    if (contracts::holds_alternative<SpawnFish>(body)) return 115;
    if (contracts::holds_alternative<PlayerBow>(body)) return 85;
    if (contracts::holds_alternative<PlayerCrossbow>(body)) return 104;
    if (contracts::holds_alternative<PlayerTrident>(body)) return 108;
    if (contracts::holds_alternative<PlayerSpinTick>(body)) return 109;
    if (contracts::holds_alternative<PlayerFrozenTick>(body)) return 117;
    if (contracts::holds_alternative<PlayerGlide>(body)) return 118;
    if (contracts::holds_alternative<PlayerBoost>(body)) return 119;
    if (contracts::holds_alternative<SpawnSpider>(body)) return 126;
    if (const auto* mob = contracts::get_if<SpawnGroundMob>(&body))
        return mob->species == GroundSpecies::horse ? 215 :
               mob->species == GroundSpecies::armor_stand ? 218 :
               mob->species == GroundSpecies::camel ? 221 :
               mob->species == GroundSpecies::allay ? 224 :
               mob->species == GroundSpecies::hoglin ? 227 :
               mob->species == GroundSpecies::piglin ? 230 :
               mob->species == GroundSpecies::piglin_brute ? 233 :
               mob->species == GroundSpecies::zoglin ? 239 :
               mob->species == GroundSpecies::strider ? 244 :
               mob->species == GroundSpecies::donkey ? 245 :
               mob->species == GroundSpecies::mule ? 246 :
               mob->species == GroundSpecies::skeleton_horse ? 247 :
               mob->species == GroundSpecies::zombie_horse ? 248 :
               mob->species == GroundSpecies::llama ? 249 :
               mob->species == GroundSpecies::trader_llama ? 250 :
               mob->species == GroundSpecies::happy_ghast ? 252 :
               mob->species == GroundSpecies::bat ? 271 :
               mob->species == GroundSpecies::parrot ? 272 :
               mob->species == GroundSpecies::wolf ? 273 :
               mob->species == GroundSpecies::ocelot ? 274 :
               mob->species == GroundSpecies::turtle ? 275 :
               mob->species == GroundSpecies::squid ? 276 :
               mob->species == GroundSpecies::glow_squid ? 277 :
               mob->species == GroundSpecies::dolphin ? 278 :
               mob->species == GroundSpecies::axolotl ? 279 :
               mob->species == GroundSpecies::frog ? 280 :
               mob->species == GroundSpecies::tadpole ? 281 :
               mob->species == GroundSpecies::bee ? 282 :
               mob->species == GroundSpecies::armadillo ? 283 :
               mob->species == GroundSpecies::goat ? 284 :
               mob->species == GroundSpecies::panda ? 285 :
               mob->species == GroundSpecies::fox ? 286 :
               mob->species == GroundSpecies::rabbit ? 287 :
               mob->species == GroundSpecies::polar_bear ? 288 :
               mob->species == GroundSpecies::mooshroom ? 289 :
               mob->species == GroundSpecies::sniffer ? 290 :
               mob->species == GroundSpecies::wandering_trader ? 291 :
               mob->species == GroundSpecies::giant ? 295 :
               mob->species == GroundSpecies::creaking ? 296 :
               mob->species == GroundSpecies::wither ? 263 :
               mob->species == GroundSpecies::snow_golem ? 264 :
               mob->species == GroundSpecies::shulker ? 265 :
               mob->species == GroundSpecies::guardian ? 266 :
               mob->species == GroundSpecies::elder_guardian ? 267 :
               mob->species == GroundSpecies::phantom ? 268 :
               mob->species == GroundSpecies::pillager ? 256 :
               mob->species == GroundSpecies::vindicator ? 257 :
               mob->species == GroundSpecies::evoker ? 258 :
               mob->species == GroundSpecies::ravager ? 259 :
               mob->species == GroundSpecies::vex ? 260 :
               mob->species == GroundSpecies::illusioner ? 261 :
               mob->species == GroundSpecies::breeze ? 189 :
               mob->species == GroundSpecies::cat ? 180 :
               mob->species == GroundSpecies::witch ? 179 :
               mob->species == GroundSpecies::blaze ? 162 :
               mob->species == GroundSpecies::ghast ? 163 :
               mob->species == GroundSpecies::warden ? 150 :
               mob->species == GroundSpecies::enderman ? 148 :
               slime_species(mob->species) ? 139 : mob->species == GroundSpecies::iron_golem ? 131 : 130;
    if (contracts::holds_alternative<SpawnCreeper>(body)) return 120;
    if (contracts::holds_alternative<PlayerIgniteCreeper>(body)) return 121;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->ominous_item) return 187;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->eye) return 298;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->exhibit) return 294;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->hanging) return 293;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->fangs) return 262;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->crystal) return 149;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->projectile) {
        if (summon->projectile->lingering) return 201;
        if (summon->projectile->directional)
            return summon->type == "minecraft:wither_skull" ? 269 :
                   summon->type == "minecraft:shulker_bullet" ? 270 :
                   summon->type == "minecraft:llama_spit" ? 251 :
                   summon->type == "minecraft:wind_charge" ? 190 :
                   summon->type == "minecraft:breeze_wind_charge" ? 191 :
                   summon->type == "minecraft:dragon_fireball" ? 159 : summon->type == "minecraft:small_fireball" ? 160 : 161;
        return summon->projectile->flight ? 112 : 110;
    }
    if (contracts::holds_alternative<SetDefaultGameMode>(body)) return 83;
    if (contracts::holds_alternative<PlayerWake>(body)) return 80;
    if (contracts::holds_alternative<SetPlayerSpawn>(body)) return 79;
    if (contracts::holds_alternative<WaypointChange>(body)) return 302;
    if (contracts::holds_alternative<SetHostRules>(body)) return 309;
    if (contracts::holds_alternative<SetWorldSpawn>(body)) return 203;
    if (contracts::holds_alternative<WorldBorderChange>(body)) return 304;
    if (contracts::holds_alternative<PlayerPick>(body)) return 311;
    if (contracts::holds_alternative<PlayerTransport>(body)) return 208;
    if (contracts::holds_alternative<PlayerAttack>(body)) return 55;
    if (const auto* key = contracts::get_if<PlayerSneak>(&body)) return key->held ? 58 : 66;
    if (const auto* animal = contracts::get_if<SpawnAnimal>(&body)) {
        if (animal->pig) return 243;
        if (animal->natural) return 98;
        if (animal->variant != AnimalVariant::temperate) return 96;
        if (animal->wool_color) return 90;
        if (animal->species == AnimalSpecies::pig) return 78;
        if (animal->mobile_livestock) return animal->species == AnimalSpecies::sheep ? 76 : 77;
        if (animal->controlled_livestock) return animal->species == AnimalSpecies::sheep ? 74 : 75;
        return animal->mobile_cow ? 73 : animal->controlled_cow ? 69 : 59;
    }
    if (const auto* use = contracts::get_if<PlayerUseAnimal>(&body))
        return use->knot ? 253 : use->hit_height ? 219 : use->sneaking ? 216 : use->inspect_hand ? 68 : 64;
    if (contracts::holds_alternative<PlayerFeedAnimal>(body)) return 65;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && (use->cook_only || use->place_campfire_only)) return 140;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && (use->ring_bell_only || use->mount_bell_only)) return 138;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->scaffold_only) return 141;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->sponge_only) return 137;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->decorated_pot_only) return 134;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->tripwire_only) return 133;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->flower_pot_only) return 132;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->jukebox_only) return 129;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->launch_only) return 105;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->cooling) return 99;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->wear_stream) return 60;
    if (const auto* mine = contracts::get_if<PlayerBreak>(&body); mine && mine->wear_stream) return 61;
    if (const auto* item = contracts::get_if<SpawnItem>(&body); item && item->command_summon)
        return item->no_gravity ? 70 : 63;
    if (const auto* set = contracts::get_if<SetBlock>(&body); set && set->spawner)
        return set->spawner->extended() ? 125 : 81;
    if (const auto* set = contracts::get_if<SetBlock>(&body); set && set->command_placement) return 62;
    if (const auto* wear = contracts::get_if<WearArmor>(&body); wear && wear->spared != std::array<std::int32_t, 4>{}) return 48;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->spared) return 47;
    if (const auto* broken = contracts::get_if<PlayerBreak>(&body); broken && broken->spared) return 46;
    if (contracts::holds_alternative<LoseExperience>(body)) return 45;
    if (contracts::holds_alternative<WearHeld>(body)) return 44;
    if (contracts::holds_alternative<WearArmor>(body)) return 43;
    if (const auto* c = contracts::get_if<ConsumeItem>(&body)) return c->resolved ? 100 : c->with_components ? 57 : 42;
    if (contracts::holds_alternative<SetBeacon>(body)) return 41;
    if (contracts::holds_alternative<SwapHands>(body)) return 40;
    if (contracts::holds_alternative<EditBook>(body)) return 39;
    if (const auto* update = contracts::get_if<KnowRecipes>(&body)) return update->journal ? 136 : 38;
    if (contracts::holds_alternative<PlaceRecipe>(body)) return 37;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && (summon->value != 0 || summon->count != 1 || summon->age != 0))
        return 31;
    if (contracts::holds_alternative<ChangeExperience>(body)) return 33;
    if (contracts::holds_alternative<RenameItem>(body)) return 32;
    if (contracts::holds_alternative<SetSlotEnabled>(body)) return 30;
    if (const auto* button = contracts::get_if<ContainerButton>(&body)) return button->creative ? 34 : 29;
    if (const auto* close = contracts::get_if<CloseContainer>(&body); close && close->container) return 35;
    if (const auto* close = contracts::get_if<CloseContainer>(&body); close && close->drop) return 28;
    if (contracts::holds_alternative<SummonEntity>(body)) return 23;
    if (contracts::holds_alternative<PlayerUse>(body)) return 25;
    if (const auto* use = contracts::get_if<PlayerUseItem>(&body))
        return use->guard ? 309 : use->extra ? 128 : use->fish_bucket ? 116 : use->trace_view ? 67 : 26;
    if (contracts::holds_alternative<SetDifficulty>(body)) return 27;
    if (const auto* spawn = contracts::get_if<SpawnItem>(&body); spawn && (spawn->pickup_delay != 0 || spawn->age != 0)) return 22;
    if (contracts::holds_alternative<SetGameRule>(body)) return 19;
    if (contracts::holds_alternative<SetDayTime>(body)) return 20;
    if (contracts::holds_alternative<SetWeather>(body)) return 21;
    if (contracts::holds_alternative<AddTicket>(body)) return 16;
    if (const auto* presence = contracts::get_if<PlayerPresence>(&body)) return presence->held != 0 ? 36 : 17;
    if (contracts::holds_alternative<LevelsStarted>(body)) return 18;
    if (const auto* set = contracts::get_if<SetPlayerSlot>(&body)) return set->guarded ? 315 : set->ender ? 198 : set->extra ? 127 : 10;
    if (contracts::holds_alternative<PickUp>(body)) return 11;
    if (const auto* action = contracts::get_if<DropItem>(&body)) return action->bundle_index == -1 ? 12 : 102;
    if (const auto* action = contracts::get_if<ContainerClick>(&body)) return action->bundle_index == -1 ? 13 : 101;
    if (contracts::holds_alternative<CloseContainer>(body)) return 14;
    if (contracts::holds_alternative<PlayerDeath>(body)) return 15;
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
    const auto title = [&](const BossTitle& value) {
        text(value.text);
        text(value.color);
        w.put(value.present);
        w.put(value.enabled);
    };
    using M = ScoreMutation;
    std::visit([&]<class T>(const T& v) {
        if constexpr (std::is_same_v<T, M::Create> || std::is_same_v<T, M::Rename>) {
            if constexpr (std::is_same_v<T, M::Create>) {
                if (v.extended()) {
                    text(v.objective);
                    text(v.display);
                    text(v.criterion);
                    title(v.style);
                    return;
                }
            }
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
        } else if constexpr (std::is_same_v<T, ScoreControl>) {
            w.put(static_cast<std::uint8_t>(v.action));
            text(v.objective);
            text(v.holder);
            w.put(v.number);
            w.put(static_cast<std::uint8_t>(v.format.kind));
            title(v.format.value);
            w.put(static_cast<std::uint8_t>(v.display.has_value()));
            if (v.display) title(*v.display);
        } else if constexpr (std::is_same_v<T, TeamWrite>) {
            w.put(static_cast<std::uint8_t>(v.action));
            text(v.team);
            text(v.member);
            text(v.text.text);
            text(v.text.color);
            w.put(v.text.present);
            w.put(v.text.enabled);
            w.put(v.option);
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

void encode_spawner(Writer& w, const PassiveSpawner& cage) {
    w.put(cage.code());
    w.put(cage.delay);
    w.put(cage.min_delay);
    w.put(cage.max_delay);
    w.put(cage.count);
    w.put(cage.nearby);
    w.put(cage.activation_range);
    w.put(cage.spawn_range);
}

bool decode_spawner(Reader& r, PassiveSpawner& cage, bool extended = false, bool empty = false) {
    std::uint8_t species{};
    if (!r.get(species) || !r.get(cage.delay) || !r.get(cage.min_delay) || !r.get(cage.max_delay) ||
        !r.get(cage.count) || !r.get(cage.nearby) || !r.get(cage.activation_range) || !r.get(cage.spawn_range))
        return false;
    if (extended) cage.mob = static_cast<SpawnerMob>(species);
    else cage.species = static_cast<AnimalSpecies>(species);
    if (empty && !extended && !species) {
        auto copy = cage;
        copy.species = AnimalSpecies::pig;
        return copy.valid();
    }
    return cage.valid();
}

// Tag 122. Carry all destination names by value, with the same two-string
// score keys as tag 71. Storage scales use their exact IEEE binary64 bits.
void encode_program(Writer& w, const CommandMemory& m) {
    w.put(static_cast<std::uint32_t>(m.command.size()));
    w.raw(std::as_bytes(std::span(m.command)));
    w.put(m.success);
    w.put(m.last);
    w.put(static_cast<std::uint8_t>(m.track | m.remember << 1 | m.automatic << 2 | m.powered << 3 | m.condition << 4));
    for (const auto* value : {&m.name, &m.output}) {
        w.put(static_cast<std::uint32_t>(value->bytes().size()));
        w.raw(value->bytes());
    }
}

bool decode_program(Reader& r, CommandRecord& value) {
    CommandMemory m;
    std::uint32_t size{};
    std::uint8_t mask{};
    if (!r.get(size) || size > 3 * m.max_command || !r.bytes(size, m.command) ||
        !r.get(m.success) || !r.get(m.last) || !r.get(mask) || mask > 31 ||
        !r.component(m.name) || !r.component(m.output)) return false;
    m.track = mask & 1;
    m.remember = mask & 2;
    m.automatic = mask & 4;
    m.powered = mask & 8;
    m.condition = mask & 16;
    if (!m.valid()) return false;
    value = CommandRecord(std::move(m));
    return true;
}

void encode_history(Writer& w, const ResidentHistory& h) {
    w.put(static_cast<std::uint8_t>(h.inventory.size()));
    for (const auto& item : h.inventory) w.stack(item);
    w.put(static_cast<std::uint16_t>(h.gossips.size()));
    for (const auto& report : h.gossips) {
        w.player(report.target);
        w.put(std::to_underlying(report.type));
        w.put(report.value);
    }
    std::uint8_t present{};
    unsigned index{};
    for (const auto* site : {&h.home, &h.work, &h.meeting, &h.potential_job}) {
        if (*site) present |= static_cast<std::uint8_t>(1u << index);
        ++index;
    }
    for (const auto* time : {&h.last_work, &h.last_slept, &h.last_woken}) {
        if (*time) present |= static_cast<std::uint8_t>(1u << index);
        ++index;
    }
    w.put(present);
    for (const auto* site : {&h.home, &h.work, &h.meeting, &h.potential_job}) if (*site) {
        w.put(std::to_underlying((*site)->dimension));
        w.pos((*site)->position);
    }
    for (const auto* time : {&h.last_work, &h.last_slept, &h.last_woken}) if (*time) w.put(**time);
    w.put(h.restock);
    w.put(h.decay);
    w.put(h.restocks);
}

bool decode_history(Reader& r, ResidentHistory& h) {
    std::uint8_t slots{}, present{};
    std::uint16_t lines{};
    if (!r.get(slots) || slots > 8) return false;
    for (unsigned i = 0; i < slots; ++i) if (!r.stack(h.inventory.emplace_back())) return false;
    if (!r.get(lines) || lines > 256) return false;
    for (unsigned i = 0; i < lines; ++i) {
        auto& report = h.gossips.emplace_back();
        std::uint8_t type{};
        if (!r.get(report.target.hi) || !r.get(report.target.lo) || !r.get(type) || !r.get(report.value))
            return false;
        report.type = static_cast<GossipType>(type);
    }
    if (!r.get(present) || (present & 128u)) return false;
    unsigned index{};
    for (auto* site : {&h.home, &h.work, &h.meeting, &h.potential_job}) {
        if (!(present & (1u << index++))) continue;
        auto& point = site->emplace();
        std::uint8_t level{};
        if (!r.get(level) || !valid_dimension(level) || !r.pos(point.position)) return false;
        point.dimension = static_cast<DimensionId>(level);
    }
    for (auto* time : {&h.last_work, &h.last_slept, &h.last_woken})
        if ((present & (1u << index++)) && !r.get(time->emplace())) return false;
    return r.get(h.restock) && r.get(h.decay) && r.get(h.restocks) && !h.empty();
}
void encode_resident(Writer& w, const SpawnResident& v) {
    w.vec(v.position);
    const auto flags = v.no_ai | (v.no_gravity << 1) | (v.persistent << 2) | (v.left_handed << 3) |
        (v.silent << 4) | (v.glowing << 5) | (v.invulnerable << 6) | (v.name_visible << 7) |
        (v.can_pick_up << 8) | (v.baby << 9) | (v.random_job << 10) | (v.can_break_doors << 11) |
        (v.empty_offers << 12) | (v.natural << 15);
    w.put(static_cast<std::uint16_t>(flags));
    if (v.natural) return;
    w.vec(v.velocity);
    for (float number : {v.yaw, v.pitch, v.health}) w.put(std::bit_cast<std::uint32_t>(number));
    w.put(v.fire);
    w.component_patch(v.name);
    w.put(static_cast<std::uint16_t>(v.tags.size()));
    for (const auto& label : v.tags) {
        w.put(static_cast<std::uint16_t>(label.size()));
        w.raw(std::as_bytes(std::span(label)));
    }
    if (v.infected) {
        w.put(v.curing);
        if (v.curing >= 0) w.player(v.healer);
    } else {
        w.put(v.age);
        w.put(v.forced_age);
        w.put(v.food);
    }
    const auto& p = v.profile;
    w.put(std::to_underlying(p.data.type));
    w.put(std::to_underlying(p.data.job));
    w.put(p.data.level);
    w.put(p.data.xp);
    w.put(static_cast<std::uint8_t>(p.offers.size()));
    for (const auto& row : p.offers) {
        w.stack(row.buy);
        w.stack(row.second);
        w.stack(row.sell);
        for (auto value : {row.uses, row.max_uses, row.xp, row.demand, row.special_price}) w.put(value);
        w.put(std::bit_cast<std::uint32_t>(row.price_multiplier));
        w.put(static_cast<std::uint8_t>(row.reward));
    }
}

bool decode_resident(Reader& r, Command& c, bool infected) {
    auto& v = c.body.emplace<SpawnResident>();
    v.infected = infected;
    std::uint16_t flags{};
    if (!r.vec(v.position) || !r.get(flags)) return false;
    if (flags == 0x8000) {
        v.natural = true;
        return valid_extension(c);
    }
    if (flags > 0x1fff) return false;
    v.no_ai = flags & 1;
    v.no_gravity = flags & 2;
    v.persistent = flags & 4;
    v.left_handed = flags & 8;
    v.silent = flags & 16;
    v.glowing = flags & 32;
    v.invulnerable = flags & 64;
    v.name_visible = flags & 128;
    v.can_pick_up = flags & 256;
    v.baby = flags & 512;
    v.random_job = flags & 1024;
    v.can_break_doors = flags & 2048;
    v.empty_offers = flags & 4096;
    if (!r.vec(v.velocity)) return false;
    std::uint32_t raw{};
    for (float* number : {&v.yaw, &v.pitch, &v.health}) {
        if (!r.get(raw)) return false;
        *number = std::bit_cast<float>(raw);
    }
    std::uint16_t labels{};
    if (!r.get(v.fire) || !r.component_patch(v.name) || !r.get(labels) || labels > max_projectile_tags) return false;
    auto remaining = max_projectile_tag_bytes;
    for (unsigned i = 0; i < labels; ++i) {
        std::uint16_t bytes{};
        if (!r.get(bytes) || bytes > remaining || !r.bytes(bytes, v.tags.emplace_back())) return false;
        remaining -= bytes;
    }
    if (infected) {
        if (!r.get(v.curing) || (v.curing >= 0 && (!r.get(v.healer.hi) || !r.get(v.healer.lo)))) return false;
    } else if (!r.get(v.age) || !r.get(v.forced_age) || !r.get(v.food)) return false;
    auto& p = v.profile;
    std::uint8_t type{}, job{}, count{};
    if (!r.get(type) || !r.get(job) || !r.get(p.data.level) || !r.get(p.data.xp) || !r.get(count)) return false;
    p.data.type = static_cast<VillagerType>(type);
    p.data.job = static_cast<Profession>(job);
    if (!p.data.valid()) return false;
    for (unsigned i = 0; i < count; ++i) {
        auto& row = p.offers.emplace_back();
        std::uint8_t reward{};
        if (!r.stack(row.buy) || !r.stack(row.second) || !r.stack(row.sell) || !r.get(row.uses) ||
            !r.get(row.max_uses) || !r.get(row.xp) || !r.get(row.demand) || !r.get(row.special_price) ||
            !r.get(raw) || !r.get(reward) || reward > 1) return false;
        row.price_multiplier = std::bit_cast<float>(raw);
        row.reward = reward != 0;
        if (!row.valid()) return false;
    }
    return valid_extension(c);
}

void encode_grant(Writer& w, const LootGrant& body) {
    if (body.own) throw std::logic_error("a loot table of a running command in a log");
    w.player(body.source);
    w.put(static_cast<std::uint8_t>(body.mode));
    w.put(static_cast<std::uint16_t>(body.tables.size()));
    for (const auto& table : body.tables) {
        w.put(static_cast<std::uint16_t>(table.size()));
        for (unsigned char ch : table) w.put(ch);
    }
    if (body.mode == LootGrant::Mode::give) {
        w.put(static_cast<std::uint16_t>(body.recipients.size()));
        for (const auto p : body.recipients) w.player(p);
    }
    if (body.mode == LootGrant::Mode::spawn || body.mode == LootGrant::Mode::insert) w.vec(body.destination);
}

bool decode_grant(Reader& r, LootGrant& grant, bool framed) {
    std::uint8_t mode{};
    std::uint16_t count{};
    if (!r.player(grant.source) || !r.get(mode) || mode > static_cast<unsigned>(LootGrant::Mode::insert) ||
        !r.get(count) || (!framed && !count) || count > (framed ? 1 : 1024)) return false;
    grant.mode = static_cast<LootGrant::Mode>(mode);
    grant.tables.resize(count);
    for (auto& name : grant.tables) {
        std::uint16_t size{};
        if (!r.get(size) || size > max_storage_id_bytes || !r.bytes(size, name)) return false;
    }
    if (grant.mode == LootGrant::Mode::give) {
        if (!r.get(count) || !count || count > 1024) return false;
        grant.recipients.resize(count);
        for (auto& p : grant.recipients) if (!r.player(p)) return false;
    }
    if ((grant.mode == LootGrant::Mode::spawn || grant.mode == LootGrant::Mode::insert) && !r.vec(grant.destination))
        return false;
    return grant.valid(framed);
}

// Tag 325. Only the recorded source/destination pairs have encodings.
void encode_loot_request(Writer& w, const LootGrant& grant) {
    if (grant.own) throw std::logic_error("a loot table of a running command in a log");
    w.put(static_cast<std::uint8_t>(grant.executor.has_value()));
    if (grant.executor) w.actor(*grant.executor);
    w.put(static_cast<std::uint8_t>(grant.mine.has_value()));
    if (grant.mine) {
        w.pos(grant.mine->pos);
        w.put(std::uint8_t{3}); // explicit stack
        w.stack(grant.mine->tool);
        w.put(std::to_underlying(grant.mode));
        w.vec(grant.destination);
    } else {
        const auto& table = grant.tables.front();
        w.put(static_cast<std::uint16_t>(table.size()));
        w.raw(std::as_bytes(std::span(table)));
        w.put(std::to_underlying(grant.mode));
        const auto& slots = *grant.slots;
        w.put(static_cast<std::uint16_t>(slots.targets.size()));
        for (const auto& actor : slots.targets) w.actor(actor);
        w.put(slots.first);
        w.put(static_cast<std::uint8_t>(slots.count.has_value()));
        if (slots.count) w.put(*slots.count);
    }
}

bool decode_loot_request(Reader& r, LootGrant& grant) {
    std::uint8_t present{}, source{}, mode{};
    if (!r.get(present) || present > 1 || (present && !r.actor(grant.executor.emplace())) ||
        !r.get(source) || source > 1) return false;
    if (source) {
        auto& mine = grant.mine.emplace();
        std::uint8_t tool{};
        grant.mode = LootGrant::Mode::spawn;
        return r.pos(mine.pos) && r.get(tool) && tool == 3 && r.stack(mine.tool) &&
               r.get(mode) && mode == std::to_underlying(grant.mode) && r.vec(grant.destination);
    }
    grant.mode = LootGrant::Mode::replace_entity;
    std::uint16_t n{};
    if (!r.get(n) || !n || n > max_storage_id_bytes || !r.bytes(n, grant.tables.emplace_back()) ||
        !r.get(mode) || mode != std::to_underlying(grant.mode) || !r.get(n) || !n ||
        n > StoredPlacement::max_targets) return false;
    auto& slots = grant.slots.emplace();
    slots.targets.resize(n);
    for (auto& actor : slots.targets) if (!r.actor(actor)) return false;
    return r.get(slots.first) && r.get(present) && present <= 1 && (!present || r.get(slots.count.emplace()));
}

void encode_command(Writer&, const Command&);
bool decode_command(Reader&, Command&, bool player_commands, bool child = false);

void encode_placement(Writer& w, const StoredPlacement& body) {
    const auto text = [&](std::string_view name) {
        w.put(static_cast<std::uint16_t>(name.size()));
        w.raw(std::as_bytes(std::span(name)));
    };
    w.pos(body.from);
    if (!body.actors.empty() || body.summon || body.loot || body.operation) {
        if (body.operation) {
            std::vector<std::byte> bytes;
            write_operation(bytes, *body.operation);
            w.raw(bytes);
            if (body.read) w.read(*body.read);
        } else if (!body.actors.empty()) {
            w.put(static_cast<std::uint16_t>(body.actors.size()));
            for (const auto& actor : body.actors) w.actor(actor);
            if (body.effect) {
                w.put(body.effect->id);
                w.put(body.effect->amplifier);
                w.put(body.effect->duration);
                w.put(static_cast<std::uint8_t>(body.effect->hidden));
            }
        } else if (body.summon) encode_command(w, body.summon.command());
        else if (body.loot->extended()) encode_loot_request(w, *body.loot);
        else encode_grant(w, *body.loot);
        w.put(static_cast<std::uint8_t>(body.conditional() | (body.writes_block_data() ? 2 : 0)));
    } else {
        w.pos(body.to);
        w.put(body.state);
        w.put(static_cast<std::uint8_t>(body.fill | (body.spawner.has_value() << 1)));
        if (body.spawner) encode_spawner(w, *body.spawner);
        if (body.writes_block_data())
            w.put(static_cast<std::uint8_t>(body.conditional() | (body.program ? 2 : 0)));
        else if (body.program) w.put(static_cast<std::uint8_t>(body.conditional()));
        if (body.program) encode_program(w, *body.program);
    }
    w.put(static_cast<std::uint8_t>(body.stores.size()));
    for (const auto& entry : body.stores) {
        const auto* path = std::get_if<StorePath>(&entry.target);
        // Tag 122 keeps its original flags and payload. Only tag 124
        // carries branch predicates, constants and typed storage edits.
        const auto when = static_cast<std::uint8_t>(entry.when);
        const bool edit = path && path->edit;
        const auto* block = std::get_if<StoreBlock>(&entry.target);
        w.put(static_cast<std::uint8_t>(entry.success | (path ? 2 : 0) | (when << 2) |
                                        (edit ? 16 : 0) | (block ? 32 : 0)));
        if (when && !edit) w.put(entry.constant);
        if (block) {
            w.pos(block->pos);
            w.put(block->order);
            w.put(static_cast<std::uint8_t>(block->field));
            w.put(static_cast<std::uint8_t>(block->type));
            w.put(std::bit_cast<std::uint64_t>(block->scale));
        } else if (path) {
            text(path->id);
            text(path->path);
            if (edit) {
                const auto& op = *path->edit;
                w.put(static_cast<std::uint8_t>(op.kind));
                if (op.kind == StoreEdit::Kind::insert) w.put(op.index);
                if (op.kind != StoreEdit::Kind::remove) {
                    const auto bytes = op.literal.bytes();
                    w.put(static_cast<std::uint32_t>(bytes.size()));
                    w.raw(bytes);
                }
            } else {
                w.put(static_cast<std::uint8_t>(path->type));
                w.put(std::bit_cast<std::uint64_t>(path->scale));
            }
        } else {
            const auto& keys = std::get<std::vector<ScoreKey>>(entry.target);
            w.put(static_cast<std::uint16_t>(keys.size()));
            for (const auto& key : keys) {
                text(key.holder());
                text(key.objective());
            }
        }
    }
}

bool decode_placement(Reader& r, Command& command, bool conditional, bool program = false, bool blocks = false, unsigned loot = 0, bool summon = false, bool actors = false, bool effect = false, bool operation = false, bool read = false) {
    const auto text = [&](std::string& value, std::size_t limit, bool empty = false) {
        std::uint16_t size{};
        return r.get(size) && (size || empty) && size <= limit && r.bytes(size, value);
    };
    StoredPlacement body;
    std::uint8_t flags{}, count{};
    if (!r.pos(body.from)) return false;
    if (loot || summon || actors || operation) {
        if (operation) {
            if (!r.operation(body.operation) || (read && !r.read(body.read.emplace()))) return false;
        } else if (actors) {
            std::uint16_t n{};
            if (!r.get(n) || !n || n > StoredPlacement::max_targets) return false;
            body.actors.resize(n);
            for (auto& actor : body.actors) if (!r.actor(actor)) return false;
            if (effect) {
                auto& op = body.effect.emplace();
                std::uint8_t hidden{};
                if (!r.get(op.id) || !r.get(op.amplifier) || !r.get(op.duration) || !r.get(hidden) || hidden > 1) return false;
                op.hidden = hidden != 0;
            }
        } else if (summon) {
            Command child;
            if (!decode_command(r, child, true, true) || !body.summon.assign(std::move(child))) return false;
        } else if (loot == 325) {
            if (!decode_loot_request(r, body.loot.emplace())) return false;
        } else if (!decode_grant(r, body.loot.emplace(), true)) return false;
        if (!r.get(flags) || flags > 3) return false;
        body.to = body.from;
        conditional = flags & 1;
        blocks = flags & 2;
    } else {
        if (!r.pos(body.to) || !body.volume() || !r.get(body.state) ||
            !r.get(flags) || flags > 2) return false;
        body.fill = flags == 1;
        if (flags == 2 && !decode_spawner(r, body.spawner.emplace())) return false;
        if (program || blocks) {
            std::uint8_t extra{};
            if (!r.get(extra) || extra > (blocks ? 3 : 1)) return false;
            conditional = extra & 1;
            if (blocks) program = extra & 2;
            if (program && (flags > 1 || !decode_program(r, body.program))) return false;
        }
    }
    if (!r.get(count) || (!count && !conditional) || count > StoredPlacement::max_destinations) return false;
    body.return_only = !count;
    std::size_t remaining = StoredPlacement::max_targets, bytes = StorageValue::max_bytes;
    for (std::size_t i = 0; i < count; ++i) {
        if (!remaining || !r.get(flags)) return false;
        const bool block = flags & 32;
        if ((block && (!blocks || (flags & 18))) || (flags & ~32) > (conditional ? 31 : 3)) return false;
        const bool success = flags & 1, edit = flags & 16;
        const auto when = static_cast<StoreWhen>((flags >> 2) & 3);
        if (when > StoreWhen::unchanged || (success && when != StoreWhen::always) ||
            (edit && (!(flags & 2) || when == StoreWhen::always))) return false;
        std::int32_t value{};
        if (when != StoreWhen::always && !edit && !r.get(value)) return false;
        if (block) {
            StoreBlock target;
            std::uint8_t field{}, type{};
            std::uint64_t bits{};
            if (!r.pos(target.pos) || !r.get(target.order) || !r.get(field) || !r.get(type) || !r.get(bits)) return false;
            target.field = static_cast<StoreBlock::Field>(field);
            target.type = static_cast<StoreNumber>(type);
            target.scale = std::bit_cast<double>(bits);
            if (!target.valid()) return false;
            body.stores.push_back({success, target, when, value});
            --remaining;
        } else if (flags & 2) {
            StorePath path;
            std::uint8_t type{};
            if (!text(path.id, max_storage_id_bytes) || !text(path.path, StorePath::max_bytes, edit) ||
                !r.get(type)) return false;
            if (edit) {
                auto& op = path.edit.emplace();
                op.kind = static_cast<StoreEdit::Kind>(type);
                if (op.kind < StoreEdit::Kind::set || op.kind > StoreEdit::Kind::remove ||
                    (op.kind == StoreEdit::Kind::insert && !r.get(op.index)) ||
                    (op.kind != StoreEdit::Kind::remove && !r.literal(op.literal, bytes))) return false;
            } else {
                std::uint64_t bits{};
                if (!r.get(bits)) return false;
                path.type = static_cast<StoreNumber>(type);
                path.scale = std::bit_cast<double>(bits);
            }
            if (!path.valid()) return false;
            body.stores.push_back({success, std::move(path), when, value});
            --remaining;
        } else {
            std::uint16_t size{};
            if (!r.get(size) || !size || size > remaining) return false;
            std::vector<ScoreKey> keys;
            for (std::size_t j = 0; j < size; ++j) {
                std::string holder, objective;
                if (!text(holder, max_score_name_bytes) || !text(objective, max_score_name_bytes) ||
                    !valid_score_holder(holder) || !valid_score_objective(objective)) return false;
                keys.emplace_back(holder, objective);
            }
            body.stores.push_back({success, std::move(keys), when, value});
            remaining -= size;
        }
    }
    if (body.conditional() != conditional || body.writes_block_data() != blocks) return false;
    command.body = std::move(body);
    return valid_extension(command);
}

void encode_command(Writer& w, const Command& c) {
    w.put(c.admission);
    const auto tag = tag_of(c.body);
    w.put(static_cast<std::uint8_t>(tag < 255 ? tag : 255));
    if (tag >= 255) w.put(tag);
    w.put(static_cast<std::uint8_t>(c.dimension));
    contracts::visit([&](const auto& body) {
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
        } else if constexpr (std::is_same_v<T, StoredPlacement>) {
            encode_placement(w, body);
        } else if constexpr (std::is_same_v<T, SetBlock>) {
            if (body.editor) w.put(std::uint8_t{0});
            w.pos(body.pos);
            w.put(body.state);
            w.put(static_cast<std::uint8_t>(body.expected_generation.has_value()));
            if (body.expected_generation) w.put(body.expected_generation->value);
            if (body.spawner) encode_spawner(w, *body.spawner);
            if (body.plan) {
                const auto payload = cage_plan::encode(body.plan);
                w.put(static_cast<std::uint32_t>(payload.size()));
                w.raw(payload);
            }
            if (body.editor) {
                const auto payload = editor::encode(body.editor);
                w.put(static_cast<std::uint32_t>(payload.size()));
                w.raw(payload);
            }
            if (body.program) encode_program(w, *body.program);
            if (body.heart) {
                w.put(body.heart->high);
                w.put(body.heart->low);
            }
            if (body.hive) {
                const auto payload = apiary::encode(body.hive);
                w.put(static_cast<std::uint32_t>(payload.size()));
                w.raw(payload);
            }
            if (body.treasure) {
                const auto& e = *body.treasure;
                w.stack(e.item);
                w.put(static_cast<std::uint16_t>(e.table.size()));
                w.raw(std::as_bytes(std::span(e.table)));
                w.put(e.seed);
            }
            if (body.trial) {
                const auto payload = trial::encode(body.trial);
                w.put(static_cast<std::uint32_t>(payload.size()));
                w.raw(payload);
            }
        } else if constexpr (std::is_same_v<T, EditEditor>) {
            w.put(static_cast<std::uint8_t>(body.offered ? 2 : 1));
            w.player(body.player);
            w.pos(body.pos);
            w.put(static_cast<std::uint8_t>(body.action));
            if (body.action == editor::Action::generate) {
                w.put(static_cast<std::uint32_t>(body.levels));
                w.put(static_cast<std::uint8_t>(body.keep_jigsaws));
            } else {
                const auto payload = editor::encode(body.cell);
                w.put(static_cast<std::uint32_t>(payload.size()));
                w.raw(payload);
                w.put(static_cast<std::uint32_t>(body.refused_name.size()));
                w.raw(std::as_bytes(std::span(body.refused_name)));
                if (body.offered) {
                    const auto file = editor::encode(*body.offered);
                    w.put(static_cast<std::uint32_t>(file.size()));
                    w.raw(file);
                }
            }
        } else if constexpr (std::is_same_v<T, BindPlayerName>) {
            w.player(body.player);
            w.put(static_cast<std::uint8_t>(body.name.size()));
            w.raw(std::as_bytes(std::span(body.name)));
        } else if constexpr (std::is_same_v<T, SetCommandBlocks>) {
            w.put(static_cast<std::uint8_t>(body.enabled));
        } else if constexpr (std::is_same_v<T, SetHostRules>) {
            w.put(static_cast<std::uint8_t>(body.rules.hardcore));
            w.put(static_cast<std::uint8_t>(body.rules.pvp));
            w.put(static_cast<std::uint8_t>(body.rules.nether));
            w.put(body.rules.size);
            w.put(body.rules.chain);
        } else if constexpr (std::is_same_v<T, ChangeBlockData>) {
            if (!body.valid()) throw std::invalid_argument("invalid block data change");
            w.pos(body.pos);
            if (body.output) {
                w.put(body.output->before);
                w.put(body.output->after);
            } else {
                encode_program(w, *body.before);
                encode_program(w, *body.after);
            }
        } else if constexpr (std::is_same_v<T, EditCommandBlock>) {
            w.player(body.player);
            if (body.cart.value) w.put(body.cart.value);
            else {
                w.pos(body.pos);
                w.put(static_cast<std::uint8_t>(body.mode));
            }
            w.put(static_cast<std::uint8_t>(body.track | body.conditional << 1 | body.automatic << 2));
            w.put(static_cast<std::uint32_t>(body.command.size()));
            w.raw(std::as_bytes(std::span(body.command)));
        } else if constexpr (std::is_same_v<T, UseBlock>) {
            w.pos(body.pos);
        } else if constexpr (std::is_same_v<T, LootGrant>) {
            encode_grant(w, body);
        } else if constexpr (std::is_same_v<T, PlayerMount>) {
            w.player(body.player);
            w.put(body.target.value);
            w.put(std::to_underlying(body.action));
            w.put(body.data);
            if (body.action == PlayerMount::Action::move) {
                w.vec(body.position);
                w.put(std::bit_cast<std::uint32_t>(body.yaw));
                w.put(std::bit_cast<std::uint32_t>(body.pitch));
            }
        } else if constexpr (std::is_same_v<T, PlayerBoat>) {
            using A = PlayerBoat::Action;
            w.player(body.player);
            if (body.action != A::place) {
                w.put(body.target.value);
                w.put(std::to_underlying(body.action));
            }
            w.put(body.data);
            if (body.action == A::strike) w.put(body.charge_ticks);
            if (body.action == A::move) w.vec(body.position);
            if (body.action == A::place || body.action == A::move) {
                w.put(std::bit_cast<std::uint32_t>(body.yaw));
                w.put(std::bit_cast<std::uint32_t>(body.pitch));
            }
        } else if constexpr (std::is_same_v<T, PlayerCart>) {
            w.player(body.player);
            w.put(body.target.value);
            w.put(static_cast<std::uint8_t>(body.attack ? 2 : body.hand));
            if (body.attack) w.put(body.charge_ticks);
        } else if constexpr (std::is_same_v<T, PlayerHorn>) {
            w.player(body.player);
            w.put(body.slot);
        } else if constexpr (std::is_same_v<T, PlayerSignUpdate>) {
            w.player(body.player);
            w.pos(body.pos);
            w.put(static_cast<std::uint8_t>(body.front));
            for (const auto& line : body.lines) {
                w.put(static_cast<std::uint16_t>(line.size()));
                for (unsigned char c : line) w.put(c);
            }
        } else if constexpr (std::is_same_v<T, PlayerHitBlock>) {
            w.player(body.player);
            w.pos(body.pos);
        } else if constexpr (std::is_same_v<T, PlayerStatistic>) {
            w.player(body.player);
            w.put(static_cast<std::uint8_t>(body.action));
        } else if constexpr (std::is_same_v<T, ResolveLoot>) {
            w.pos(body.pos);
            w.put(body.expected_seed);
        } else if constexpr (std::is_same_v<T, InsertItem>) {
            w.pos(body.pos);
            w.put(body.slot);
            w.stack(body.stack);
            if (body.read) w.read(*body.read);
        } else if constexpr (std::is_same_v<T, SpawnZombie> || std::is_same_v<T, SpawnSkeleton>) {
            std::uint8_t species_flags{};
            if constexpr (std::is_same_v<T, SpawnSkeleton>) {
                w.put(static_cast<std::uint8_t>(body.species));
                species_flags = body.sheared;
            } else {
                if (body.husk) w.put(std::uint8_t{});
                species_flags = body.baby | (body.can_break_doors << 6);
            }
            w.vec(body.position);
            w.put(static_cast<std::uint8_t>(species_flags | (body.no_ai << 1) | (body.no_gravity << 2) |
                (body.persistent << 3) | (body.left_handed << 4) | (body.can_pick_up_loot << 5) | (body.natural << 7)));
            if (body.natural) return;
            w.vec(body.velocity);
            w.put(std::bit_cast<std::uint32_t>(body.yaw));
            w.put(std::bit_cast<std::uint32_t>(body.pitch));
            w.put(std::bit_cast<std::uint32_t>(body.health));
            w.put(body.fire);
            w.put(body.slots);
            for (const auto& item : body.equipment) w.stack(item);
        } else if constexpr (std::is_same_v<T, SpawnResident>) {
            encode_resident(w, body);
            if (!body.history.empty()) encode_history(w, body.history);
        } else if constexpr (std::is_same_v<T, PlayerMerchant>) {
            w.player(body.player);
            w.put(body.target.value);
            w.put(std::to_underlying(body.action));
            if (body.action == PlayerMerchant::Action::select) w.put(body.offer);
            if (body.action == PlayerMerchant::Action::click) {
                w.put(body.slot);
                w.put(body.button);
                w.put(body.mode);
            }
            if (body.extended()) {
                w.put(body.bundle_index);
                w.put(static_cast<std::uint8_t>(body.sneaking));
            }
        } else if constexpr (std::is_same_v<T, SpawnFish> || std::is_same_v<T, SpawnCreeper> ||
                             std::is_same_v<T, SpawnSpider> || std::is_same_v<T, SpawnGroundMob>) {
            constexpr bool ground = std::is_same_v<T, SpawnGroundMob>;
            constexpr bool fish = std::is_same_v<T, SpawnFish>;
            constexpr bool spider = std::is_same_v<T, SpawnSpider>;
            if constexpr (ground) {
                if (slime_species(body.species)) {
                    w.put(static_cast<std::uint8_t>((body.species == GroundSpecies::magma_cube) |
                          (body.was_on_ground << 1) | (body.implicit_health << 2)));
                    w.put(body.slime_size);
                }
            }
            if constexpr (spider) w.put(static_cast<std::uint8_t>(body.cave));
            if constexpr (fish) w.put(static_cast<std::uint8_t>(body.species));
            w.vec(body.position);
            auto flags = body.no_ai | (body.no_gravity << 1) | (body.persistent << 2) |
                (body.left_handed << 3) | (body.silent << 4) | (body.glowing << 5) |
                (body.invulnerable << 6) | (body.name_visible << 8) | (!body.name.empty() << 9) |
                (!body.tags.empty() << 10) | (body.natural << 15);
            if constexpr (fish) flags |= body.from_bucket << 7;
            else if constexpr (ground) flags |= body.player_created << 7;
            else if constexpr (!spider) flags |= (body.powered << 7) | (body.ignited << 11);
            w.put(static_cast<std::uint16_t>(flags));
            if (body.natural) return;
            w.vec(body.velocity);
            w.put(std::bit_cast<std::uint32_t>(body.yaw));
            w.put(std::bit_cast<std::uint32_t>(body.pitch));
            w.put(std::bit_cast<std::uint32_t>(body.health));
            if constexpr (fish) w.put(body.variant);
            else if constexpr (ground) {
                if (body.equipment) {
                    const auto write = [&](const auto& x) {
                        using U = std::remove_cvref_t<decltype(x)>;
                        if constexpr (std::is_same_v<U, ItemStack>) w.stack(x);
                        else if constexpr (std::is_same_v<U, PlayerKey>) w.player(x);
                        else if constexpr (std::is_same_v<U, bool>) w.put(static_cast<std::uint8_t>(x));
                        else if constexpr (std::is_same_v<U, double>) w.put(std::bit_cast<std::uint64_t>(x));
                        else if constexpr (std::is_same_v<U, float>) w.put(std::bit_cast<std::uint32_t>(x));
                        else w.put(x);
                        return true;
                    };
                    if (!equipment_record(*body.equipment, write)) throw std::invalid_argument("invalid summon equipment");
                }
                if (body.species == GroundSpecies::cat) {
                    const auto& cat = body.cat;
                    w.put(static_cast<std::uint8_t>(cat.variant));
                    w.put(cat.collar);
                    w.put(static_cast<std::uint8_t>(cat.sitting | (cat.owner.has_value() << 1) |
                                                    (cat.love_cause.has_value() << 2)));
                    w.put(cat.age);
                    w.put(cat.forced_age);
                    w.put(cat.in_love);
                    if (cat.owner) w.player(*cat.owner);
                    if (cat.love_cause) w.player(*cat.love_cause);
                }
                if (body.species == GroundSpecies::witch) w.put(static_cast<std::uint8_t>(body.can_join_raid));
                if (body.species == GroundSpecies::ghast) w.put(body.ghast_power);
                if (body.species == GroundSpecies::warden) w.put(body.warden_dig);
                if (body.species == GroundSpecies::enderman) {
                    w.put(body.carried);
                    w.put(body.anger_time);
                    if (body.anger_time) w.player(body.angry_at);
                }
            }
            else if constexpr (!spider && !ground) w.put(body.fuse);
            w.put(body.fire);
            if constexpr (fish) w.put(body.puff);
            else if constexpr (!spider && !ground) w.put(body.explosion_radius);
            if (!body.name.empty()) w.component_patch(body.name);
            if (!body.tags.empty()) {
                w.put(static_cast<std::uint16_t>(body.tags.size()));
                for (const auto& label : body.tags) {
                    w.put(static_cast<std::uint16_t>(label.size()));
                    w.raw(std::as_bytes(std::span(label)));
                }
            }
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
            if (body.pig || body.variant != AnimalVariant::temperate) w.put(static_cast<std::uint8_t>(body.variant));
            if (body.pig) {
                const auto& p = *body.pig;
                w.put(static_cast<std::uint8_t>(p.saddled | (p.silent << 1) | (p.fixed_gravity << 2)));
                w.put(std::bit_cast<std::uint32_t>(p.drop));
                w.component_patch(p.components);
            }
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
            const auto sealed = [&](const VehicleLoot& loot) {
                w.put(static_cast<std::uint16_t>(loot.table.size()));
                for (const auto ch : loot.table) w.put(static_cast<std::uint8_t>(ch));
                w.put(loot.seed);
            };
            if (const auto& h = body.boat) {
                w.put(std::bit_cast<std::uint32_t>(h->yaw));
                w.put(std::bit_cast<std::uint32_t>(h->pitch));
                w.put(static_cast<std::uint8_t>(h->invulnerable | h->silent << 1 | h->glowing << 2 |
                                                h->no_gravity << 3 | h->name_visible << 4 | h->on_ground << 5));
                w.component_patch(h->name);
                if (h->loot) return sealed(*h->loot);
                for (const auto& slot : h->slots) w.stack(slot);
                return;
            }
            if (const auto& cart = body.cart) {
                w.put(static_cast<std::uint8_t>((cart->disabled ? 1U : 0U) |
                                                (cart->cage && cart->cage->extended() ? 2U : 0U)));
                w.component_patch(cart->name);
                if (cart->loot) return sealed(*cart->loot);
                for (const auto& slot : cart->slots) w.stack(slot);
                if (cart->cage) encode_spawner(w, *cart->cage);
                if (const auto* drive = std::get_if<FurnaceCart>(&cart->device)) {
                    w.put(drive->fuel);
                    w.put(std::bit_cast<std::uint64_t>(drive->push_x));
                    w.put(std::bit_cast<std::uint64_t>(drive->push_z));
                } else if (const auto* bomb = std::get_if<ExplosiveCart>(&cart->device)) {
                    w.put(bomb->fuse);
                    w.put(std::bit_cast<std::uint32_t>(bomb->power));
                    w.put(std::bit_cast<std::uint32_t>(bomb->speed_factor));
                } else if (const auto* drive = std::get_if<CommandCart>(&cart->device)) {
                    if (!drive->valid() || drive->wait != 4) throw std::invalid_argument("invalid command minecart");
                    encode_program(w, *drive->program);
                }
                return;
            }
            if (const auto& o = body.eye) {
                w.stack(o->item);
                w.put(std::bit_cast<std::uint32_t>(o->yaw));
                w.put(std::bit_cast<std::uint32_t>(o->pitch));
                w.put(static_cast<std::int16_t>(body.fire));
                w.put(static_cast<std::uint8_t>(o->silent | o->invulnerable << 1 | o->no_gravity << 2 |
                                                o->glowing << 3 | o->on_ground << 4));
                w.put(static_cast<std::uint16_t>(o->tags.size()));
                for (const auto& label : o->tags) {
                    w.put(static_cast<std::uint16_t>(label.size()));
                    w.raw(std::as_bytes(std::span(label)));
                }
                return;
            }
            if (const auto& o = body.exhibit) {
                const auto bytes = o->object.encode();
                w.put(static_cast<std::uint32_t>(bytes.size()));
                w.raw(bytes);
                w.stack(o->object.item);
                w.put(static_cast<std::int16_t>(body.fire));
                w.put(static_cast<std::uint16_t>(o->tags.size()));
                for (const auto& label : o->tags) {
                    w.put(static_cast<std::uint16_t>(label.size()));
                    w.raw(std::as_bytes(std::span(label)));
                }
                return;
            }
            if (const auto& o = body.hanging) {
                const auto& a = o->object;
                w.pos(a.cell); w.put(std::to_underlying(a.face)); w.stack(a.item);
                w.put(std::bit_cast<std::uint32_t>(a.chance));
                w.put(a.variant); w.put(a.rotation); w.put(a.flags());
                w.put(static_cast<std::int16_t>(body.fire));
                w.put(static_cast<std::uint16_t>(o->tags.size()));
                for (const auto& label : o->tags) {
                    w.put(static_cast<std::uint16_t>(label.size()));
                    w.raw(std::as_bytes(std::span(label)));
                }
                return;
            }
            if (const auto& o = body.fangs) {
                w.put(o->owner.hi); w.put(o->owner.lo); w.put(o->warmup);
                w.put(std::bit_cast<std::uint32_t>(o->yaw));
                w.put(std::bit_cast<std::uint32_t>(o->pitch));
                w.put(static_cast<std::int16_t>(body.fire));
                w.put(static_cast<std::uint8_t>(o->silent | o->invulnerable << 1 | o->no_gravity << 2 |
                                                o->glowing << 3 | o->on_ground << 4));
                w.put(static_cast<std::uint16_t>(o->tags.size()));
                for (const auto& label : o->tags) {
                    w.put(static_cast<std::uint16_t>(label.size()));
                    w.raw(std::as_bytes(std::span(label)));
                }
                return;
            }
            if (const auto& o = body.ominous_item) {
                w.stack(o->item);
                w.put(o->after);
                w.put(std::bit_cast<std::uint32_t>(o->yaw));
                w.put(std::bit_cast<std::uint32_t>(o->pitch));
                w.put(static_cast<std::int16_t>(body.fire));
                w.put(static_cast<std::uint8_t>(o->silent | o->invulnerable << 1 | o->no_gravity << 2 |
                                                o->glowing << 3 | o->on_ground << 4));
                w.put(static_cast<std::uint16_t>(o->tags.size()));
                for (const auto& label : o->tags) {
                    w.put(static_cast<std::uint16_t>(label.size()));
                    w.raw(std::as_bytes(std::span(label)));
                }
                return;
            }
            if (const auto& dragon = body.dragon) {
                w.put(std::bit_cast<std::uint32_t>(dragon->yaw));
                w.put(std::bit_cast<std::uint32_t>(dragon->pitch));
                w.put(std::bit_cast<std::uint32_t>(dragon->health));
                w.put(dragon->phase);
                w.put(static_cast<std::uint8_t>(dragon->invulnerable | dragon->no_ai << 1 | dragon->silent << 2));
                return;
            }
            if (const auto& gem = body.crystal) {
                w.put(std::bit_cast<std::uint32_t>(gem->yaw));
                w.put(std::bit_cast<std::uint32_t>(gem->pitch));
                w.put(static_cast<std::uint8_t>((gem->bottom ? 1U : 0U) | (gem->invulnerable ? 2U : 0U) |
                                                (gem->beam ? 4U : 0U)));
                if (gem->beam) w.pos(*gem->beam);
                return;
            }
            if (const auto& shot = body.projectile) {
                w.put(std::bit_cast<std::uint32_t>(shot->yaw));
                w.put(std::bit_cast<std::uint32_t>(shot->pitch));
                w.put(static_cast<std::uint8_t>((shot->on_ground ? 1U : 0U) | (shot->launched ? 2U : 0U) |
                                                (shot->left_owner ? 4U : 0U)));
                w.stack(shot->item);
                w.put(static_cast<std::uint16_t>(shot->tags.size()));
                for (const auto& label : shot->tags) {
                    w.put(static_cast<std::uint16_t>(label.size()));
                    w.raw(std::as_bytes(std::span(label)));
                }
                if (const auto& f = shot->directional) {
                    w.put(f->owner_high);
                    w.put(f->owner_low);
                    w.put(std::bit_cast<std::uint64_t>(f->acceleration));
                    w.put(f->fire);
                    w.put(static_cast<std::uint8_t>(f->silent | f->invulnerable << 1 |
                                                    f->no_gravity << 2 | f->glowing << 3));
                    if (body.type == "minecraft:fireball" || body.type == "minecraft:wither_skull") w.put(f->power);
                    if (body.type == "minecraft:shulker_bullet") {
                        const auto& g = f->guidance;
                        w.put(g.target.hi);
                        w.put(g.target.lo);
                        w.put(g.direction);
                        w.put(g.steps);
                        for (double value : {g.delta.x, g.delta.y, g.delta.z}) w.put(std::bit_cast<std::uint64_t>(value));
                    }
                }
                if (const auto& f = shot->flight) {
                    w.put(static_cast<std::uint8_t>((f->critical ? 1U : 0U) | (f->in_ground ? 2U : 0U) |
                                                    (f->dealt_damage ? 4U : 0U) | (f->angled ? 8U : 0U)));
                    w.put(f->pickup);
                    w.put(f->shake);
                    w.put(f->fire);
                    w.put(f->life);
                    w.put(f->lifetime);
                    w.put(f->duration);
                    w.put(std::bit_cast<std::uint64_t>(f->damage));
                    w.stack(f->weapon);
                }
            } else {
                w.put(body.fuse);
                w.put(body.fire);
                if (body.value || body.count != 1 || body.age) {
                    w.put(body.value);
                    w.put(body.count);
                    w.put(body.age);
                }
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
            if (body.barred) w.put(std::uint8_t{3});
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
            if (body.barred)
                w.put(static_cast<std::uint8_t>((body.wear_stream ? 1 : 0) | (body.cooling ? 2 : 0) | (body.spared ? 4 : 0)));
            else if (body.restricted())
                w.put(static_cast<std::uint8_t>((body.wear_stream ? 1 : 0) | (body.cooling ? 2 : 0) |
                                                (body.mount_bell_only || body.place_campfire_only ||
                                                 body.scaffold_inside || body.place_sign_only ? 4 : 0)));
            else if (body.cooling) w.put(static_cast<std::uint8_t>(body.wear_stream.has_value()));
            if (body.wear_stream) w.put(*body.wear_stream);
            if (body.place_item) w.put(body.place_item);
            if (body.cart_item != CartItem::standard) w.put(std::to_underlying(body.cart_item));
        } else if constexpr (std::is_same_v<T, PlayerUseItem>) {
            if (body.guard) {
                w.put(guarded_use);
                w.put(static_cast<std::uint8_t>(body.fish_bucket));
                w.put(body.guard->x);
                w.put(body.guard->z);
                w.put(body.guard->radius);
            }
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
            if (body.guarded) {
                w.put(static_cast<std::uint8_t>(body.read.has_value()));
                if (body.read) w.read(*body.read);
            }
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
            if (body.bundle_index != -1) w.put(static_cast<std::uint8_t>(body.bundle_index));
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
            if (body.cart.value) {
                w.put(body.cart.value);
                w.put(body.bundle_index);
            } else if (body.bundle_index != -1) w.put(static_cast<std::uint8_t>(body.bundle_index));
        } else if constexpr (std::is_same_v<T, CloseContainer>) {
            w.player(body.player);
            w.vec(body.drop_position);
            w.vec(body.drop_velocity);
            if (body.container) {
                w.put(static_cast<std::uint8_t>(body.drop));
                w.pos(*body.container);
            } else if (body.cart.value) w.put(body.cart.value);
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
            if (body.journal) {
                w.put(static_cast<std::uint32_t>(body.journal->bytes().size()));
                w.raw(body.journal->bytes());
            }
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
        } else if constexpr (std::is_same_v<T, PlayerUseAnimal> || std::is_same_v<T, PlayerFeedAnimal> ||
                             std::is_same_v<T, PlayerIgniteCreeper> || std::is_same_v<T, PlayerVisit>) {
            w.player(body.player);
            w.put(body.target.value);
            w.put(body.hand);
            if constexpr (std::is_same_v<T, PlayerUseAnimal>) {
                if (body.knot) {
                    w.pos(*body.knot);
                    w.put(static_cast<std::uint8_t>(body.sneaking | (body.punch_knot << 1) | (body.click_fence << 2)));
                } else if (body.hit_height) {
                    w.put(static_cast<std::uint8_t>(body.sneaking));
                    w.put(std::bit_cast<std::uint32_t>(*body.hit_height));
                }
            }
        } else if constexpr (std::is_same_v<T, PlayerSneak> || std::is_same_v<T, PlayerWake> ||
                             std::is_same_v<T, PlayerSpinTick> || std::is_same_v<T, PlayerFrozenTick> ||
                             std::is_same_v<T, PlayerGlide>) {
            w.player(body.player);
        } else if constexpr (std::is_same_v<T, PlayerBoost>) {
            w.player(body.player);
            w.put(body.slot);
            w.put(body.stream);
        } else if constexpr (std::is_same_v<T, PlayerTransport>) {
            w.player(body.player);
            w.put(static_cast<std::uint8_t>(body.mode));
            w.vec(body.position);
            w.put(std::bit_cast<std::uint32_t>(body.yaw));
            w.put(std::bit_cast<std::uint32_t>(body.pitch));
            w.put(static_cast<std::uint8_t>(body.relative | (body.look ? 32 : 0) |
                                            (body.look && body.look->eyes ? 64 : 0)));
            if (body.look) {
                w.vec(body.look->point);
                w.player(body.look->tracked);
            }
        } else if constexpr (std::is_same_v<T, SetWorldSpawn>) {
            w.pos(body.position);
            w.put(std::bit_cast<std::uint32_t>(body.angle));
        } else if constexpr (std::is_same_v<T, WorldBorderChange>) {
            w.put(static_cast<std::uint64_t>(body.milliseconds));
            w.put(static_cast<std::uint8_t>(body.state.has_value()));
            if (body.state) {
                const auto& b = *body.state;
                for (const double v : {b.x, b.z, b.from, b.to, b.damage, b.buffer}) w.put(std::bit_cast<std::uint64_t>(v));
                for (const auto v : {b.duration, b.elapsed}) w.put(static_cast<std::uint64_t>(v));
                for (const auto v : {b.warning_blocks, b.warning_seconds}) w.put(static_cast<std::uint32_t>(v));
            }
        } else if constexpr (std::is_same_v<T, PlayerPick>) {
            w.player(body.player);
            for (const auto slot : {body.hotbar, body.source, body.spare}) w.put(slot);
            w.stack(body.stack);
            w.stack(body.old);
        } else if constexpr (std::is_same_v<T, WaypointChange>) {
            w.player(body.player);
            w.put(body.entity.value);
            w.put(std::to_underlying(body.action));
            if (body.action == WaypointChange::Action::color)
                w.put(std::bit_cast<std::uint32_t>(body.icon.color.value()));
            if (body.action == WaypointChange::Action::style) {
                w.put(static_cast<std::uint16_t>(body.icon.style.size()));
                for (unsigned char c : body.icon.style) w.put(c);
            }
            if (body.action == WaypointChange::Action::transmit || body.action == WaypointChange::Action::receive)
                w.put(std::bit_cast<std::uint64_t>(body.range));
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
            if (body.dragon_part) w.put(body.dragon_part);
        } else if constexpr (std::is_same_v<T, PlayerShield>) {
            w.player(body.player);
            w.put(body.slot);
        } else if constexpr (std::is_same_v<T, PlayerBow> || std::is_same_v<T, PlayerCrossbow> ||
                             std::is_same_v<T, PlayerTrident> ||
                             std::is_same_v<T, PlayerSnowball> || std::is_same_v<T, PlayerFishing> ||
                             std::is_same_v<T, PlayerEgg> || std::is_same_v<T, PlayerBottle> ||
                             std::is_same_v<T, PlayerPearl> || std::is_same_v<T, PlayerSplash> ||
                             std::is_same_v<T, PlayerWindCharge> || std::is_same_v<T, PlayerLingering>) {
            w.player(body.player);
            w.put(body.slot);
            if constexpr (std::is_same_v<T, PlayerBow> || std::is_same_v<T, PlayerCrossbow> ||
                          std::is_same_v<T, PlayerTrident>) w.put(body.ticks);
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

template<class Body>
bool decode_mob(Reader& r, Command& c, Body b) {
    constexpr bool fish = std::is_same_v<Body, SpawnFish>;
    constexpr bool spider = std::is_same_v<Body, SpawnSpider>;
    constexpr bool ground = std::is_same_v<Body, SpawnGroundMob>;
    if constexpr (spider) {
        std::uint8_t cave{};
        if (!r.get(cave) || cave > 1) return false;
        b.cave = cave != 0;
        if (b.cave) b.health = 12.f;
    }
    if constexpr (fish) {
        std::uint8_t species{};
        if (!r.get(species)) return false;
        b.species = static_cast<FishSpecies>(species);
    }
    std::uint16_t flags{};
    if (!r.vec(b.position) || !r.get(flags)) return false;
    b.natural = flags == (1U << 15);
    if (!b.natural) {
        if (flags > (fish || spider || ground ? 2047 : 4095) || (spider && (flags & 128))) return false;
        b.no_ai = flags & 1;
        b.no_gravity = flags & 2;
        b.persistent = flags & 4;
        b.left_handed = flags & 8;
        b.silent = flags & 16;
        b.glowing = flags & 32;
        b.invulnerable = flags & 64;
        if constexpr (fish) b.from_bucket = flags & 128;
        else if constexpr (ground) b.player_created = flags & 128;
        else if constexpr (!spider) {
            b.powered = flags & 128;
            b.ignited = flags & 2048;
        }
        b.name_visible = flags & 256;
        std::uint32_t yaw{}, pitch{}, health{};
        if (!r.vec(b.velocity) || !r.get(yaw) || !r.get(pitch) || !r.get(health)) return false;
        if constexpr (fish) {
            if (!r.get(b.variant) || !r.get(b.fire) || !r.get(b.puff)) return false;
        } else if constexpr (spider || ground) {
            if constexpr (ground) {
                if (b.equipment) {
                    const auto read = [&](auto& x) -> bool {
                        using U = std::remove_cvref_t<decltype(x)>;
                        if constexpr (std::is_same_v<U, ItemStack>) return r.stack(x);
                        else if constexpr (std::is_same_v<U, PlayerKey>) return r.player(x);
                        else if constexpr (std::is_same_v<U, bool>) {
                            std::uint8_t bit{};
                            if (!r.get(bit) || bit > 1) return false;
                            x = bit != 0;
                        } else if constexpr (std::is_floating_point_v<U>) {
                            std::conditional_t<sizeof(U) == 4, std::uint32_t, std::uint64_t> bits{};
                            if (!r.get(bits)) return false;
                            x = std::bit_cast<U>(bits);
                        } else return r.get(x);
                        return true;
                    };
                    if (!equipment_record(*b.equipment, read)) return false;
                }
                if (b.species == GroundSpecies::cat) {
                    auto& cat = b.cat;
                    std::uint8_t variant{}, attributes{};
                    if (!r.get(variant) || !r.get(cat.collar) || !r.get(attributes) || attributes > 7 ||
                        !r.get(cat.age) || !r.get(cat.forced_age) || !r.get(cat.in_love)) return false;
                    cat.variant = static_cast<CatVariant>(variant);
                    cat.sitting = attributes & 1;
                    if ((attributes & 2) && !r.player(cat.owner.emplace())) return false;
                    if ((attributes & 4) && !r.player(cat.love_cause.emplace())) return false;
                }
                if (b.species == GroundSpecies::witch) {
                    std::uint8_t eligible{};
                    if (!r.get(eligible) || eligible > 1) return false;
                    b.can_join_raid = eligible != 0;
                }
                if (b.species == GroundSpecies::ghast && !r.get(b.ghast_power)) return false;
                if (b.species == GroundSpecies::warden && !r.get(b.warden_dig)) return false;
                if (b.species == GroundSpecies::enderman &&
                    (!r.get(b.carried) || !r.get(b.anger_time) || (b.anger_time && !r.player(b.angry_at)))) return false;
            }
            if (!r.get(b.fire)) return false;
        } else if (!r.get(b.fuse) || !r.get(b.fire) || !r.get(b.explosion_radius)) return false;
        b.yaw = std::bit_cast<float>(yaw);
        b.pitch = std::bit_cast<float>(pitch);
        b.health = std::bit_cast<float>(health);
        if ((flags & 512) && (!r.component_patch(b.name) || b.name.empty())) return false;
        if (flags & 1024) {
            std::uint16_t count{};
            if (!r.get(count) || !count || count > max_projectile_tags) return false;
            auto remaining = max_projectile_tag_bytes;
            b.tags.resize(count);
            for (auto& label : b.tags) {
                std::uint16_t bytes{};
                if (!r.get(bytes) || bytes > remaining || !r.bytes(bytes, label)) return false;
                remaining -= bytes;
            }
        }
    }
    c.body = std::move(b);
    return valid_player_extension(c.body, c.dimension);
}

template<class Body>
bool decode_undead(Reader& r, Command& c, std::uint16_t tag, Body body) {
    if constexpr (std::is_same_v<Body, SpawnSkeleton>) {
        if (tag == 144) body.species = SkeletonSpecies::wither_skeleton;
        else {
            std::uint8_t species{};
            if (!r.get(species)) return false;
            body.species = static_cast<SkeletonSpecies>(species);
            if (!skeleton_species_valid(body.species)) return false;
        }
        body.health = skeleton_max_health(body.species);
    } else {
        body.drowned = tag == 107;
        body.zombified_piglin = tag == 114;
        body.husk = tag == 144;
    }
    std::uint8_t flags{};
    if (!r.vec(body.position) || !r.get(flags) || flags > 128) return false;
    body.natural = flags == 128;
    if (!body.natural) {
        if constexpr (std::is_same_v<Body, SpawnSkeleton>) {
            if (flags & 64) return false;
            body.sheared = flags & 1;
        } else {
            body.baby = flags & 1;
            body.can_break_doors = flags & 64;
        }
        body.no_ai = flags & 2;
        body.no_gravity = flags & 4;
        body.persistent = flags & 8;
        body.left_handed = flags & 16;
        body.can_pick_up_loot = flags & 32;
        std::uint32_t yaw{}, pitch{}, health{};
        if (!r.vec(body.velocity) || !r.get(yaw) || !r.get(pitch) || !r.get(health) ||
            !r.get(body.fire) || !r.get(body.slots) || body.slots > 63) return false;
        body.yaw = std::bit_cast<float>(yaw);
        body.pitch = std::bit_cast<float>(pitch);
        body.health = std::bit_cast<float>(health);
        body.equipment.resize(static_cast<std::size_t>(std::popcount(body.slots)));
        for (auto& item : body.equipment) if (!r.stack(item)) return false;
    }
    c.body = std::move(body);
    return valid_extension(c);
}

bool decode_item_use(Reader& r, std::uint16_t tag, Command& c) {
    PlayerUseItem b;
    b.trace_view = tag != 26;
    b.fish_bucket = tag == 116;
    if (tag == 309) {
        std::uint8_t fish{};
        auto& guard = b.guard.emplace();
        if (!r.get(fish) || fish > 1 || !r.get(guard.x) || !r.get(guard.z) || !r.get(guard.radius)) return false;
        b.fish_bucket = fish != 0;
    }
    b.extra = tag == 128;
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

// The common part of every use of a block. Tags before 24 lack the cursor,
// tags before 25 the yaw.
bool read_use(auto& r, PlayerUse& b, std::uint16_t tag) {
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
    if (tag >= 25) {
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
    return true;
}

bool decode_command(Reader& r, Command& c, bool player_commands, bool child) {
    std::uint8_t code{};
    if (!r.get(c.admission) || !r.get(code)) return false;
    std::uint16_t tag = code;
    if (code == 255 && (!r.get(tag) || tag < 255)) return false;
    // Reject before descending, including malformed recursive records.
    if (child && (c.admission || tag == 209 || tag == 210 || tag == 211)) return false;
    c.dimension = DimensionId::overworld;
    if (r.levels()) {
        std::uint8_t level{};
        if (!r.get(level) || !valid_dimension(level)) return false;
        c.dimension = static_cast<DimensionId>(level);
    }
    if (tag >= 49 && !player_commands) return false;
    if (tag >= 59 && !r.current_encoding()) return false;
    switch (tag) {
    case 214:
    case 213:
    case 212: {
        const auto field = [&](std::string& s, std::size_t max) {
            std::uint16_t size{};
            return r.get(size) && size <= max && r.bytes(size, s);
        };
        const auto title = [&](BossTitle& value) {
            return field(value.text, max_boss_text_bytes) && field(value.color, 12) &&
                   r.get(value.present) && r.get(value.enabled);
        };
        if (tag == 213) {
            ScoreMutation::Create create;
            if (!field(create.objective, max_score_name_bytes) || !field(create.display, max_score_display_bytes) ||
                !field(create.criterion, max_score_name_bytes) || !title(create.style) || !create.extended()) return false;
            c.body = ScoreMutation{std::move(create)};
            return valid_extension(c);
        }
        if (tag == 214) {
            ScoreControl control;
            std::uint8_t action{}, format{}, display{};
            if (!r.get(action) || !field(control.objective, max_score_name_bytes) ||
                !field(control.holder, max_score_name_bytes) || !r.get(control.number) || !r.get(format) ||
                !title(control.format.value) || !r.get(display) || display > 1 ||
                (display && !title(control.display.emplace()))) return false;
            control.action = static_cast<ScoreControl::Action>(action);
            control.format.kind = static_cast<ScoreFormat::Kind>(format);
            c.body = ScoreMutation{std::move(control)};
            return valid_extension(c);
        }
        TeamWrite edit{};
        std::uint8_t kind{};
        if (!r.get(kind) || !field(edit.team, max_score_name_bytes) || !field(edit.member, max_score_name_bytes) ||
            !field(edit.text.text, max_boss_text_bytes) || !field(edit.text.color, 12) ||
            !r.get(edit.text.present) || !r.get(edit.text.enabled) || !r.get(edit.option)) return false;
        edit.action = static_cast<TeamWrite::Action>(kind);
        c.body = ScoreMutation{std::move(edit)};
        return valid_extension(c);
    }
    case 71: return decode_score(r, c);
    case 72: return decode_boss(r, c);
    case 95: return r.storage(c) && valid_extension(c);
    case 122: case 124: return decode_placement(r, c, tag == 124);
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
    case 88: case 157: {
        PlayerAttackAnimal hit;
        std::uint8_t sprint{};
        if (!r.player(hit.player) || !r.get(hit.target.value) || !r.get(hit.charge_ticks) ||
            !r.get(sprint) || sprint > 1) return false;
        if (tag == 157 && (!r.get(hit.dragon_part) || !hit.dragon_part || hit.dragon_part > 8)) return false;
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
    case 91: case 92: case 93: case 94: case 97: case 123: case 192: case 200: {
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
        else if (tag == 200) c.body = PlayerLingering{player, slot, horizontal, vertical, stream};
        else if (tag == 192) c.body = PlayerWindCharge{player, slot, horizontal, vertical, stream};
        else if (tag == 97) c.body = PlayerSplash{player, slot, horizontal, vertical, stream};
        else c.body = PlayerFishing{player, slot, horizontal, vertical, stream};
        return valid_extension(c);
    }
    case 118: {
        PlayerGlide glide;
        if (!r.player(glide.player)) return false;
        c.body = glide;
        return valid_extension(c);
    }
    case 119: {
        PlayerBoost boost;
        if (!r.player(boost.player) || !r.get(boost.slot) || !r.get(boost.stream)) return false;
        c.body = boost;
        return valid_extension(c);
    }
    case 117: {
        PlayerFrozenTick tick;
        if (!r.player(tick.player)) return false;
        c.body = tick;
        return valid_extension(c);
    }
    case 109: {
        PlayerSpinTick spin;
        if (!r.player(spin.player)) return false;
        c.body = spin;
        return valid_extension(c);
    }
    case 85: case 104: case 108: {
        PlayerBow bow;
        std::uint32_t yaw{}, pitch{};
        if (!r.player(bow.player) || !r.get(bow.slot) || !r.get(bow.ticks) ||
            !r.get(yaw) || !r.get(pitch) || !r.get(bow.stream)) return false;
        bow.yaw = std::bit_cast<float>(yaw);
        bow.pitch = std::bit_cast<float>(pitch);
        if (tag == 85) c.body = bow;
        else if (tag == 104) c.body = PlayerCrossbow{bow.player, bow.slot, bow.ticks, bow.yaw, bow.pitch, bow.stream};
        else c.body = PlayerTrident{bow.player, bow.slot, bow.ticks, bow.yaw, bow.pitch, bow.stream};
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
    case 183: case 184: return decode_resident(r, c, tag == 184);
    case 236: case 237: {
        if (!decode_resident(r, c, tag == 237)) return false;
        auto& resident = contracts::get<SpawnResident>(c.body);
        return !resident.natural && decode_history(r, resident.history) && valid_extension(c);
    }
    case 186: case 238: {
        auto& request = c.body.emplace<PlayerMerchant>();
        std::uint8_t action{};
        if (!r.player(request.player) || !r.get(request.target.value) || !r.get(action)) return false;
        request.action = static_cast<PlayerMerchant::Action>(action);
        if (request.action == PlayerMerchant::Action::select && !r.get(request.offer)) return false;
        if (request.action == PlayerMerchant::Action::click &&
            (!r.get(request.slot) || !r.get(request.button) || !r.get(request.mode))) return false;
        if (tag == 238) {
            std::uint8_t pose{};
            if (!r.get(request.bundle_index) || !r.get(pose) || pose > 1) return false;
            request.sneaking = pose != 0;
            if (!request.extended()) return false;
        }
        return valid_extension(c);
    }
    case 64: case 65: case 68: case 121: case 185: case 216: case 219: case 253: {
        PlayerKey player;
        EntityId target;
        std::uint8_t hand{};
        if (!r.player(player) || !r.get(target.value) || !r.get(hand)) return false;
        if (tag == 65) c.body = PlayerFeedAnimal{player, target, hand};
        else if (tag == 121) c.body = PlayerIgniteCreeper{player, target, hand};
        else if (tag == 185) c.body = PlayerVisit{player, target, hand};
        else if (tag == 253) {
            BlockPos fence{};
            std::uint8_t action{};
            if (!r.pos(fence) || !r.get(action) || action > 5 || action == 3) return false;
            c.body = PlayerUseAnimal{player, target, hand, true, bool(action & 1), {}, fence, action == 2, bool(action & 4)};
        }
        else if (tag == 219) {
            std::uint8_t secondary{};
            std::uint32_t height{};
            if (!r.get(secondary) || secondary > 1 || !r.get(height)) return false;
            c.body = PlayerUseAnimal{player, target, hand, true, bool(secondary), std::bit_cast<float>(height)};
        } else c.body = PlayerUseAnimal{player, target, hand, tag == 68 || tag == 216, tag == 216};
        return valid_player_extension(c.body, c.dimension);
    }
    case 103: case 107: case 114: return decode_undead(r, c, tag, SpawnZombie{});
    case 115: return decode_mob(r, c, SpawnFish{});
    case 126: return decode_mob(r, c, SpawnSpider{});
    case 215: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::horse, .health = 53.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::horse)});
    case 218: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::armor_stand, .health = 20.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::armor_stand)});
    case 221: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::camel, .health = 32.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::camel)});
    case 224: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::allay, .health = 20.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::allay)});
    case 227: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::hoglin, .health = 40.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::hoglin)});
    case 230: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::piglin, .health = 16.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::piglin)});
    case 233: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::piglin_brute, .health = 50.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::piglin_brute)});
    case 245: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::donkey, .health = 53.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::donkey)});
    case 246: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::mule, .health = 53.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::mule)});
    case 247: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::skeleton_horse, .health = 15.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::skeleton_horse)});
    case 248: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::zombie_horse, .health = 15.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::zombie_horse)});
    case 249: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::llama, .health = 53.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::llama)});
    case 256: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::pillager, .health = 24.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::pillager)});
    case 257: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::vindicator, .health = 24.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::vindicator)});
    case 258: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::evoker, .health = 24.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::evoker)});
    case 259: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::ravager, .health = 100.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::ravager)});
    case 260: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::vex, .health = 14.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::vex)});
    case 261: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::illusioner, .health = 32.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::illusioner)});
    case 263: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::wither, .health = 300.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::wither)});
    case 264: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::snow_golem, .health = 4.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::snow_golem)});
    case 265: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::shulker, .health = 30.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::shulker)});
    case 266: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::guardian, .health = 30.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::guardian)});
    case 267: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::elder_guardian, .health = 80.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::elder_guardian)});
    case 268: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::phantom, .health = 20.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::phantom)});
    case 271: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::bat, .health = 6.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::bat)});
    case 272: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::parrot, .health = 6.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::parrot)});
    case 273: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::wolf, .health = 8.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::wolf)});
    case 274: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::ocelot, .health = 10.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::ocelot)});
    case 275: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::turtle, .health = 30.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::turtle)});
    case 276: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::squid, .health = 10.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::squid)});
    case 277: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::glow_squid, .health = 10.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::glow_squid)});
    case 278: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::dolphin, .health = 10.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::dolphin)});
    case 279: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::axolotl, .health = 14.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::axolotl)});
    case 280: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::frog, .health = 10.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::frog)});
    case 281: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::tadpole, .health = 6.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::tadpole)});
    case 282: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::bee, .health = 10.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::bee)});
    case 283: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::armadillo, .health = 12.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::armadillo)});
    case 284: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::goat, .health = 10.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::goat)});
    case 285: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::panda, .health = 20.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::panda)});
    case 286: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::fox, .health = 10.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::fox)});
    case 287: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::rabbit, .health = 3.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::rabbit)});
    case 288: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::polar_bear, .health = 30.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::polar_bear)});
    case 289: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::mooshroom, .health = 10.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::mooshroom)});
    case 290: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::sniffer, .health = 14.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::sniffer)});
    case 295: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::giant, .health = 100.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::giant)});
    case 296: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::creaking, .health = 1.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::creaking)});
    case 291: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::wandering_trader, .health = 20.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::wandering_trader)});
    case 252: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::happy_ghast, .health = 20.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::happy_ghast)});
    case 250: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::trader_llama, .health = 53.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::trader_llama)});
    case 244: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::strider, .health = 20.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::strider)});
    case 239: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::zoglin, .health = 40.f,
            .equipment = EquipmentProfile::initial(GroundSpecies::zoglin)});
    case 130: return decode_mob(r, c, SpawnGroundMob{});
    case 131: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::iron_golem, .health = 100.f});
    case 189: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::breeze, .health = 30.f});
    case 180: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::cat, .health = 10.f});
    case 179: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::witch, .health = 26.f});
    case 162: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::blaze, .health = 20.f});
    case 163: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::ghast, .health = 10.f});
    case 150: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::warden, .health = 500.f});
    case 148: return decode_mob(r, c, SpawnGroundMob{.species = GroundSpecies::enderman, .health = 40.f});
    case 139: {
        std::uint8_t flags{}, size{};
        if (!r.get(flags) || flags > 7 || !r.get(size) || !size || size > 127) return false;
        SpawnGroundMob body;
        body.species = flags & 1 ? GroundSpecies::magma_cube : GroundSpecies::slime;
        body.slime_size = size;
        body.was_on_ground = flags & 2;
        body.implicit_health = flags & 4;
        body.health = ground_max_health(body.species, size);
        return decode_mob(r, c, body);
    }
    case 120: return decode_mob(r, c, SpawnCreeper{});
    case 144: {
        std::uint8_t species{};
        if (!r.get(species)) return false;
        if (!species) return decode_undead(r, c, tag, SpawnZombie{});
        if (species == static_cast<std::uint8_t>(SkeletonSpecies::wither_skeleton))
            return decode_undead(r, c, tag, SpawnSkeleton{});
        return false;
    }
    case 111: return decode_undead(r, c, tag, SpawnSkeleton{});
    case 98: {
        SpawnAnimal body;
        std::uint8_t species{};
        if (!r.get(species) || !r.vec(body.position)) return false;
        body.species = static_cast<AnimalSpecies>(species);
        body.natural = true;
        c.body = body;
        return valid_extension(c);
    }
    case 59: case 69: case 73: case 74: case 75: case 76: case 77: case 78: case 90: case 96: case 243: {
        SpawnAnimal body;
        body.controlled_cow = tag == 69;
        body.mobile_cow = tag == 73;
        body.controlled_livestock = tag == 74 || tag == 75;
        body.mobile_livestock = tag == 76 || tag == 77;
        std::uint8_t species{}, timer{};
        if (!r.get(species) || !r.vec(body.position) || !within_border(body.position) ||
            !r.get(body.age) || !r.get(body.in_love) || !r.get(timer) || timer > 1) return false;
        body.species = static_cast<AnimalSpecies>(species);
        if ((tag != 96 && (tag == 78 || tag == 243) != (body.species == AnimalSpecies::pig)) ||
            ((tag == 74 || tag == 76 || tag == 90) && body.species != AnimalSpecies::sheep) ||
            ((tag == 75 || tag == 77) && body.species != AnimalSpecies::chicken) ||
            !valid_animal(body.species, timer != 0)) return false;
        if (timer && !r.get(body.egg_lay_time.emplace())) return false;
        if (tag == 78 || tag == 90 || tag == 96 || tag == 243) {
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
        if (tag == 96 || tag == 243) {
            std::uint8_t variant{};
            if (!r.get(variant) || (!variant && tag == 96)) return false;
            body.variant = static_cast<AnimalVariant>(variant);
        }
        if (tag == 243) {
            std::uint8_t flags{};
            std::uint32_t raw{};
            auto& p = body.pig.emplace();
            if (!r.get(flags) || flags > 7 || !r.get(raw) || !r.component_patch(p.components)) return false;
            p.saddled = flags & 1;
            p.silent = flags & 2;
            p.fixed_gravity = flags & 4;
            p.drop = std::bit_cast<float>(raw);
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
    case 208: {
        PlayerTransport body;
        std::uint32_t yaw, pitch;
        std::uint8_t mode, flags;
        if (!r.player(body.player) || !r.get(mode) || !r.vec(body.position) || !r.get(yaw) || !r.get(pitch) ||
            !r.get(flags) || flags >= 128 || (flags & 96) == 64) return false;
        body.mode = static_cast<PlayerTransport::Mode>(mode);
        body.yaw = std::bit_cast<float>(yaw);
        body.pitch = std::bit_cast<float>(pitch);
        body.relative = flags & 31;
        if (flags & 32) {
            auto& target = body.look.emplace();
            if (!r.vec(target.point) || !r.player(target.tracked)) return false;
            target.eyes = flags & 64;
        }
        c.body = body;
        return valid_extension(c);
    }
    case 203: {
        SetWorldSpawn body;
        std::uint32_t angle;
        if (!r.pos(body.position) || !r.get(angle)) return false;
        body.angle = std::bit_cast<float>(angle);
        c.body = body;
        return valid_extension(c);
    }
    case 304: {
        WorldBorderChange body;
        std::uint64_t passed;
        std::uint8_t stated;
        if (!r.get(passed) || !r.get(stated) || stated > 1) return false;
        body.milliseconds = static_cast<std::int64_t>(passed);
        if (stated) {
            auto& b = body.state.emplace();
            for (double* v : {&b.x, &b.z, &b.from, &b.to, &b.damage, &b.buffer}) {
                std::uint64_t bits;
                if (!r.get(bits)) return false;
                *v = std::bit_cast<double>(bits);
            }
            for (auto* v : {&b.duration, &b.elapsed}) {
                std::uint64_t bits;
                if (!r.get(bits)) return false;
                *v = static_cast<std::int64_t>(bits);
            }
            for (auto* v : {&b.warning_blocks, &b.warning_seconds}) {
                std::uint32_t bits;
                if (!r.get(bits)) return false;
                *v = static_cast<std::int32_t>(bits);
            }
        }
        c.body = std::move(body);
        return valid_extension(c);
    }
    case 311: {
        PlayerPick body;
        if (!r.player(body.player) || !r.get(body.hotbar) || !r.get(body.source) || !r.get(body.spare) ||
            !r.stack(body.stack) || !r.stack(body.old)) return false;
        c.body = std::move(body);
        return valid_extension(c);
    }
    case 302: {
        WaypointChange body;
        std::uint8_t action{};
        using Action = WaypointChange::Action;
        if (!r.player(body.player) || !r.get(body.entity.value) || !r.get(action) ||
            action > std::to_underlying(Action::receive)) return false;
        body.action = static_cast<Action>(action);
        if (body.action == Action::color) {
            std::uint32_t color;
            if (!r.get(color)) return false;
            body.icon.color = std::bit_cast<std::int32_t>(color);
        } else if (body.action == Action::style) {
            std::uint16_t length;
            if (!r.get(length) || length > max_storage_id_bytes || !r.bytes(length, body.icon.style)) return false;
        } else if (body.action == Action::transmit || body.action == Action::receive) {
            std::uint64_t range;
            if (!r.get(range)) return false;
            body.range = std::bit_cast<double>(range);
        }
        c.body = std::move(body);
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
    case 178: {
        BindPlayerName binding;
        std::uint8_t size{};
        if (!r.player(binding.player) || !r.get(size) || !size || size > 16 || !r.bytes(size, binding.name)) return false;
        c.body = std::move(binding);
        return valid_extension(c);
    }
    case 168: case 202: {
        std::uint8_t enabled{};
        if (!r.get(enabled) || enabled > 1) return false;
        c.body = SetCommandBlocks{enabled != 0, tag == 202};
        return valid_extension(c);
    }
    case 309: {
        // Server rules, or an item use near the spawn: the first byte tells.
        std::uint8_t hardcore{}, pvp{}, nether{};
        contracts::HostRules rules;
        if (!r.get(hardcore)) return false;
        if (hardcore == guarded_use) return decode_item_use(r, tag, c);
        if (hardcore > 1 || !r.get(pvp) || pvp > 1 || !r.get(nether) || nether > 1 || !r.get(rules.size) || !r.get(rules.chain)) return false;
        rules.hardcore = hardcore != 0;
        rules.pvp = pvp != 0;
        rules.nether = nether != 0;
        c.body = SetHostRules{rules};
        return valid_extension(c);
    }
    case 170: case 194: {
        EditCommandBlock edit;
        std::uint32_t size{};
        std::uint8_t mode{}, mask{};
        if (!r.player(edit.player)) return false;
        if (tag == 194) {
            if (!r.get(edit.cart.value) || !edit.cart.value) return false;
        } else if (!r.pos(edit.pos) || !r.get(mode)) return false;
        if (!r.get(mask) || mask > (tag == 194 ? 1 : 7) ||
            !r.get(size) || size > 3 * CommandMemory::max_command || !r.bytes(size, edit.command)) return false;
        edit.mode = static_cast<CommandBlockMode>(mode);
        edit.track = mask & 1;
        edit.conditional = mask & 2;
        edit.automatic = mask & 4;
        c.body = std::move(edit);
        return valid_extension(c);
    }
    case 171: return decode_placement(r, c, false, true);
    case 197: return decode_placement(r, c, false, false, true);
    case 199: case 325: return decode_placement(r, c, false, false, false, tag);
    case 303: case 317: case 326: {
        if (!decode_placement(r, c, false, false, false, false, false, false, false, true, tag == 317)) return false;
        const auto* place = contracts::get_if<StoredPlacement>(&c.body);
        return place && std::holds_alternative<SetAttribute>(*place->operation) == (tag == 326);
    }
    case 211: return decode_placement(r, c, false, false, false, false, false, true, true);
    case 210: return decode_placement(r, c, false, false, false, false, false, true);
    case 209: return decode_placement(r, c, false, false, false, false, true);
    case 196: // The prior and new comparator output are both signed.
    case 172: {
        ChangeBlockData change;
        if (!r.pos(change.pos)) return false;
        if (tag == 196) {
            auto& value = change.output.emplace();
            if (!r.get(value.before) || !r.get(value.after)) return false;
        } else if (!decode_program(r, change.before) || !decode_program(r, change.after)) return false;
        c.body = std::move(change);
        return valid_extension(c);
    }
    case 0: case 62: case 81: case 125: case 169: case 176: case 177: case 255: case 292: case 297: case 305: case 308: case 324: {
        // Tag 308 is shared: 0 places a block with its fields, 1 is an edit,
        // 2 an edit with a template from a file and 3 a use of a block by a
        // player who may not place blocks reserved for operators.
        if (std::uint8_t form{}; tag == 308) {
            if (!r.get(form) || form > 3) return false;
            if (form == 3) {
                PlayerUse use;
                std::uint8_t flags{};
                if (!read_use(r, use, 25) || !r.get(flags) || flags > 7) return false;
                use.barred = true;
                use.cooling = flags & 2;
                use.spared = flags & 4;
                if ((flags & 1) && !r.get(use.wear_stream.emplace())) return false;
                c.body = use;
                return valid_player_extension(c.body, c.dimension);
            }
            if (form) {
                EditEditor edit;
                std::uint8_t action{}, keep{};
                std::uint32_t levels{}, size{};
                if (!r.player(edit.player) || !r.pos(edit.pos) || !r.get(action)) return false;
                edit.action = static_cast<editor::Action>(action);
                if (edit.action == editor::Action::generate) {
                    if (form != 1 || !r.get(levels) || !r.get(keep) || keep > 1) return false;
                    edit.levels = static_cast<std::int32_t>(levels);
                    edit.keep_jigsaws = keep != 0;
                } else if (!r.read_editor(edit.cell) || !r.get(size) || size > 3 * editor::max_text ||
                           !r.bytes(size, edit.refused_name) || (form == 2 && !r.read_template(edit.offered))) return false;
                c.body = std::move(edit);
                return valid_extension(c);
            }
        }
        SetBlock b;
        b.command_placement = tag != 0;
        std::uint8_t has{};
        if (!r.pos(b.pos) || !r.get(b.state) || !r.get(has) || has > 1) return false;
        if (has) {
            Generation g;
            if (!r.get(g.value)) return false;
            b.expected_generation = g;
        }
        if ((tag == 81 || tag == 125) && !decode_spawner(r, b.spawner.emplace(), tag == 125)) return false;
        if (tag == 255) {
            Excavation e;
            std::uint16_t size{};
            if (!r.stack(e.item) || !r.get(size) || size > max_storage_id_bytes ||
                !r.bytes(size, e.table) || !r.get(e.seed) || !e.valid()) return false;
            b.treasure = Brushable{std::move(e)};
        }
        if (tag == 305) {
            auto next = r;
            std::uint8_t target{};
            if (!next.get(target) || !decode_spawner(r, b.spawner.emplace(), target > std::to_underlying(AnimalSpecies::pig)) ||
                !r.read_plan(b.plan)) return false;
        }
        if (tag == 308 && !r.read_editor(b.editor)) return false;
        // Tag 324 holds a bee with a name or another field that 292 lacks.
        if ((tag == 292 || tag == 324) && (!r.read_hive(b.hive) || b.hive->has_extra() != (tag == 324))) return false;
        if (tag == 297) {
            auto& link = b.heart.edit();
            if (!r.get(link.high) || !r.get(link.low)) return false;
        }
        if (tag == 169 && !decode_program(r, b.program)) return false;
        if ((tag == 176 || tag == 177) && !r.trial_cell(b.trial, tag == 177)) return false;
        c.body = b;
        return tag < 169 || valid_extension(c);
    }
    case 1: { UseBlock b; if (!r.pos(b.pos)) return false; c.body = b; return true; }
    case 242: {
        PlayerMount ride{};
        std::uint8_t action{};
        if (!r.player(ride.player) || !r.get(ride.target.value) || !r.get(action) || !r.get(ride.data)) return false;
        ride.action = static_cast<PlayerMount::Action>(action);
        if (ride.action == PlayerMount::Action::move) {
            std::uint32_t yaw{}, pitch{};
            if (!r.vec(ride.position) || !r.get(yaw) || !r.get(pitch)) return false;
            ride.yaw = std::bit_cast<float>(yaw);
            ride.pitch = std::bit_cast<float>(pitch);
        }
        c.body = ride;
        return valid_extension(c);
    }
    case 204: case 206: case 207: case 301: {
        using A = PlayerBoat::Action;
        PlayerBoat boat{};
        if (!r.player(boat.player)) return false;
        if (tag != 204) {
            std::uint8_t action{};
            if (!r.get(boat.target.value) || !r.get(action) || !action ||
                (tag == 301) != (action == std::to_underlying(A::rail_input)) ||
                (tag == 207) != (action == std::to_underlying(A::paddles) ||
                                 action == std::to_underlying(A::move))) return false;
            boat.action = static_cast<A>(action);
        }
        if (!r.get(boat.data)) return false;
        if (boat.action == A::strike && !r.get(boat.charge_ticks)) return false;
        if (boat.action == A::move && !r.vec(boat.position)) return false;
        if (boat.action == A::place || boat.action == A::move) {
            std::uint32_t yaw{}, pitch{};
            if (!r.get(yaw) || !r.get(pitch)) return false;
            boat.yaw = std::bit_cast<float>(yaw);
            boat.pitch = std::bit_cast<float>(pitch);
        }
        c.body = boat;
        return valid_extension(c);
    }
    case 151: case 166: {
        PlayerCart cart{};
        cart.stoke = tag == 166;
        std::uint8_t action{};
        if (!r.player(cart.player) || !r.get(cart.target.value) || !r.get(action) || action > 2) return false;
        if (action == 2) {
            if (cart.stoke) return false;
            cart.attack = true;
            if (!r.get(cart.charge_ticks)) return false;
        } else cart.hand = action;
        c.body = cart;
        return valid_extension(c);
    }
    case 147: {
        PlayerHorn horn;
        if (!r.player(horn.player) || !r.get(horn.slot)) return false;
        c.body = horn;
        return valid_extension(c);
    }
    case 146: {
        PlayerSignUpdate sign;
        std::uint8_t front{};
        if (!r.player(sign.player) || !r.pos(sign.pos) || !r.get(front) || front > 1) return false;
        sign.front = front != 0;
        for (auto& line : sign.lines) {
            std::uint16_t size{};
            if (!r.get(size) || size > 1152 || !r.bytes(size, line)) return false;
        }
        c.body = std::move(sign);
        return valid_extension(c);
    }
    case 143: {
        LootGrant grant;
        if (!decode_grant(r, grant, false)) return false;
        c.body = std::move(grant);
        return valid_extension(c);
    }
    case 312: {
        PlayerHitBlock hit;
        if (!r.player(hit.player) || !r.pos(hit.pos)) return false;
        c.body = hit;
        return valid_extension(c);
    }
    case 142: {
        PlayerStatistic stat;
        std::uint8_t category{};
        if (!r.player(stat.player) || !r.get(category)) return false;
        stat.action = static_cast<StatisticAction>(category);
        c.body = stat;
        return valid_extension(c);
    }
    case 135: {
        ResolveLoot b;
        if (!r.pos(b.pos) || !r.get(b.expected_seed)) return false;
        c.body = b;
        return valid_extension(c);
    }
    case 2:
    case 89: case 316: {
        InsertItem b;
        if (!r.pos(b.pos) || !r.get(b.slot) || !r.stack(b.stack)) return false;
        b.replace = tag != 2;
        if (tag == 316 && !r.read(b.read.emplace())) return false;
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
    case 7: case 24: case 25: case 47: case 60: case 99: case 105: case 129: case 132: case 133: case 134: case 137: case 138: case 140: case 141: case 145: case 152: case 165: case 195: case 167: case 174: case 175: case 254: {
        PlayerUse b;
        if (!read_use(r, b, tag)) return false;
        b.spared = tag == 47;
        std::uint8_t stream = tag == 60;
        b.cooling = tag == 99;
        if (b.cooling && (!r.get(stream) || stream > 1)) return false;
        b.launch_only = tag == 105;
        b.jukebox_only = tag == 129;
        b.flower_pot_only = tag == 132;
        b.tripwire_only = tag == 133;
        b.brush_only = tag == 254;
        b.decorated_pot_only = tag == 134;
        b.sponge_only = tag == 137;
        b.trial_egg_only = tag == 174;
        b.vault_key_only = tag == 175;
        b.scaffold_only = tag == 141;
        b.cart_only = tag == 152 || tag == 165 || tag == 195;
        const bool placement_bit = tag == 138 || tag == 140 || tag == 145;
        if (b.restricted() || placement_bit || tag == 167) {
            std::uint8_t flags{};
            if (!r.get(flags) || flags > (placement_bit || tag == 141 ? 7 : 3)) return false;
            b.ring_bell_only = tag == 138 && !(flags & 4);
            b.mount_bell_only = tag == 138 && (flags & 4);
            b.cook_only = tag == 140 && !(flags & 4);
            b.place_campfire_only = tag == 140 && (flags & 4);
            b.scaffold_inside = tag == 141 && (flags & 4);
            b.sign_only = tag == 145 && !(flags & 4);
            b.place_sign_only = tag == 145 && (flags & 4);
            stream = flags & 1;
            b.cooling = (flags & 2) != 0;
        }
        if (stream && !r.get(b.wear_stream.emplace())) return false;
        if (tag == 167 && (!r.get(b.place_item) || !b.place_item)) return false;
        if (tag == 165 || tag == 195) {
            std::uint8_t item{};
            if (!r.get(item) || !item || (tag == 195 ? item != std::to_underlying(CartItem::command)
                                                    : item > std::to_underlying(CartItem::tnt))) return false;
            b.cart_item = static_cast<CartItem>(item);
        }
        c.body = b;
        return (!b.cooling && !b.restricted()) || valid_player_extension(c.body, c.dimension);
    }
    case 26: case 67: case 116: case 128: return decode_item_use(r, tag, c);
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
    case 315: {
        SetPlayerSlot b;
        std::uint8_t read{};
        if (!r.player(b.player) || !r.get(b.slot) || !r.stack(b.stack) || !r.get(read) || read > 1 ||
            (read && !r.read(b.read.emplace()))) return false;
        b.guarded = true;
        b.extra = b.slot >= extra_equipment_first;
        b.ender = b.slot >= ender_first && b.slot < ender_first + ender_slots;
        c.body = std::move(b);
        return valid_extension(c);
    }
    case 10: case 127: case 198: {
        SetPlayerSlot b;
        if (!r.player(b.player) || !r.get(b.slot) || !r.stack(b.stack)) return false;
        b.extra = tag == 127;
        b.ender = tag == 198;
        c.body = b;
        return tag == 10 || valid_player_extension(c.body, c.dimension);
    }
    case 11: {
        PickUp b;
        std::uint8_t creative{};
        if (!r.player(b.player) || !r.get(b.entity.value) || !r.get(b.selected) || !r.get(creative) || creative > 1) return false;
        b.creative = creative == 1;
        c.body = b;
        return true;
    }
    case 12: case 102: {
        DropItem b;
        std::uint8_t whole{};
        if (!r.player(b.player) || !r.get(b.slot) || !r.get(whole) || whole > 1 || !r.vec(b.position) || !r.vec(b.velocity)) return false;
        b.whole_stack = whole == 1;
        if (tag == 102) {
            std::uint8_t index{};
            if (!r.get(index)) return false;
            b.bundle_index = index;
        }
        c.body = b;
        return valid_extension(c);
    }
    case 13: case 101: case 153: {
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
        if (tag == 153) {
            if (has || !r.get(b.cart.value) || !b.cart.value || !r.get(b.bundle_index)) return false;
        } else if (tag == 101) {
            std::uint8_t index{};
            if (!r.get(index)) return false;
            b.bundle_index = index;
        }
        c.body = b;
        return valid_extension(c);
    }
    case 14:
    case 28:
    case 35:
    case 155: {
        CloseContainer b;
        if (!r.player(b.player) || !r.vec(b.drop_position) || !r.vec(b.drop_velocity)) return false;
        if (tag == 155) {
            if (!r.get(b.cart.value) || !b.cart.value) return false;
            c.body = b;
            return valid_extension(c);
        }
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
    case 136:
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
        if (tag == 136) {
            std::string bytes;
            if (!r.get(n) || n > Knowledge::max_bytes || !r.bytes(n, bytes)) return false;
            b.journal = Knowledge::read(std::as_bytes(std::span(bytes)));
            if (!b.journal) return false;
        }
        c.body = std::move(b);
        return tag == 38 || valid_player_extension(c.body, c.dimension);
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
    case 23: case 31: case 205: case 110: case 201: case 112: case 149: case 154: case 156: case 159: case 160: case 161: case 190: case 191: case 251: case 269: case 270: case 164: case 187: case 193: case 262: case 293: case 294: case 298: case 299: case 300: {
        SummonEntity b;
        std::uint8_t length{};
        if (!r.get(length) || length == 0 || length > max_entity_type || !r.bytes(length, b.type) || !r.vec(b.position)
            || !r.vec(b.velocity)) return false;
        const auto sealed = [&](VehicleLoot& loot) {
            std::uint16_t size{};
            return r.get(size) && size && size <= max_storage_id_bytes && r.bytes(size, loot.table) &&
                   r.get(loot.seed);
        };
        if (tag == 205 || tag == 300) {
            auto& h = b.boat.emplace();
            std::uint32_t yaw{}, pitch{};
            std::uint8_t flags{};
            if (!r.get(yaw) || !r.get(pitch) || !r.get(flags) || flags > 63 || !r.component_patch(h.name)) return false;
            h.yaw = std::bit_cast<float>(yaw);
            h.pitch = std::bit_cast<float>(pitch);
            h.invulnerable = flags & 1;
            h.silent = flags & 2;
            h.glowing = flags & 4;
            h.no_gravity = flags & 8;
            h.name_visible = flags & 16;
            h.on_ground = flags & 32;
            if (std::ranges::find(chest_boat_types, b.type) != chest_boat_types.end()) {
                h.slots.resize(27);
                if (tag == 300) {
                    if (!sealed(h.loot.emplace())) return false;
                } else for (auto& slot : h.slots) if (!r.stack(slot)) return false;
            } else if (tag == 300) return false;
            c.body = std::move(b);
            return valid_extension(c);
        }
        if (tag == 298) {
            auto& o = b.eye.emplace();
            std::uint32_t yaw{}, pitch{};
            std::int16_t fire{};
            std::uint16_t count{};
            std::uint8_t flags{};
            if (!r.stack(o.item) || !r.get(yaw) || !r.get(pitch) || !r.get(fire) ||
                !r.get(flags) || flags > 31 || !r.get(count) || count > max_projectile_tags) return false;
            o.yaw = std::bit_cast<float>(yaw);
            o.pitch = std::bit_cast<float>(pitch);
            b.fire = fire;
            o.silent = flags & 1;
            o.invulnerable = flags & 2;
            o.no_gravity = flags & 4;
            o.glowing = flags & 8;
            o.on_ground = flags & 16;
            auto remaining = max_projectile_tag_bytes;
            o.tags.resize(count);
            for (auto& label : o.tags) {
                std::uint16_t bytes{};
                if (!r.get(bytes) || bytes > remaining || !r.bytes(bytes, label)) return false;
                remaining -= bytes;
            }
            c.body = std::move(b);
            return valid_extension(c);
        }
        if (tag == 294) {
            auto& o = b.exhibit.emplace();
            std::int16_t fire{};
            std::uint32_t size{};
            std::uint16_t count{};
            std::string bytes;
            if (!r.get(size) || size > Exhibit::limit || !r.bytes(size,bytes)) return false;
            auto data = Exhibit::decode(std::as_bytes(std::span(bytes)));
            if (!data || !r.stack(data->item) || !r.get(fire) || !r.get(count) || count > max_projectile_tags) return false;
            o.object = std::move(*data);
            b.fire = fire;
            auto remaining = max_projectile_tag_bytes;
            o.tags.resize(count);
            for (auto& label : o.tags) {
                std::uint16_t bytes{};
                if (!r.get(bytes) || bytes > remaining || !r.bytes(bytes, label)) return false;
                remaining -= bytes;
            }
            c.body = std::move(b);
            return valid_extension(c);
        }
        if (tag == 293) {
            auto& o = b.hanging.emplace();
            auto& a = o.object;
            std::int16_t fire{};
            std::uint32_t chance{};
            std::uint16_t count{};
            std::uint8_t face{}, flags{};
            if (!r.pos(a.cell) || !r.get(face) || face > 5 || !r.stack(a.item) || !r.get(chance) ||
                !r.get(a.variant) || !r.get(a.rotation) || !r.get(flags) || !a.flags(flags) || !r.get(fire) ||
                !r.get(count) || count > max_projectile_tags) return false;
            a.face = static_cast<Direction>(face);
            a.chance = std::bit_cast<float>(chance);
            b.fire = fire;
            auto remaining = max_projectile_tag_bytes;
            o.tags.resize(count);
            for (auto& label : o.tags) {
                std::uint16_t bytes{};
                if (!r.get(bytes) || bytes > remaining || !r.bytes(bytes, label)) return false;
                remaining -= bytes;
            }
            c.body = std::move(b);
            return valid_extension(c);
        }
        if (tag == 262) {
            auto& o = b.fangs.emplace();
            std::uint32_t yaw{}, pitch{};
            std::int16_t fire{};
            std::uint16_t count{};
            std::uint8_t flags{};
            if (!r.get(o.owner.hi) || !r.get(o.owner.lo) || !r.get(o.warmup) || !r.get(yaw) || !r.get(pitch) || !r.get(fire) ||
                !r.get(flags) || flags > 31 || !r.get(count) || count > max_projectile_tags) return false;
            o.yaw = std::bit_cast<float>(yaw);
            o.pitch = std::bit_cast<float>(pitch);
            b.fire = fire;
            o.silent = flags & 1;
            o.invulnerable = flags & 2;
            o.no_gravity = flags & 4;
            o.glowing = flags & 8;
            o.on_ground = flags & 16;
            auto remaining = max_projectile_tag_bytes;
            o.tags.resize(count);
            for (auto& label : o.tags) {
                std::uint16_t bytes{};
                if (!r.get(bytes) || bytes > remaining || !r.bytes(bytes, label)) return false;
                remaining -= bytes;
            }
            c.body = std::move(b);
            return valid_extension(c);
        }
        if (tag == 187) {
            auto& o = b.ominous_item.emplace();
            std::uint32_t yaw{}, pitch{};
            std::int16_t fire{};
            std::uint16_t count{};
            std::uint8_t flags{};
            if (!r.stack(o.item) || !r.get(o.after) || !r.get(yaw) || !r.get(pitch) || !r.get(fire) ||
                !r.get(flags) || flags > 31 || !r.get(count) || count > max_projectile_tags) return false;
            o.yaw = std::bit_cast<float>(yaw);
            o.pitch = std::bit_cast<float>(pitch);
            b.fire = fire;
            o.silent = flags & 1;
            o.invulnerable = flags & 2;
            o.no_gravity = flags & 4;
            o.glowing = flags & 8;
            o.on_ground = flags & 16;
            auto remaining = max_projectile_tag_bytes;
            o.tags.resize(count);
            for (auto& label : o.tags) {
                std::uint16_t bytes{};
                if (!r.get(bytes) || bytes > remaining || !r.bytes(bytes, label)) return false;
                remaining -= bytes;
            }
            c.body = std::move(b);
            return valid_extension(c);
        }
        if (tag == 154 || tag == 164 || tag == 193 || tag == 299) {
            auto& cart = b.cart.emplace();
            std::uint8_t flags{};
            if (!r.get(flags) || flags > 2 || !r.component_patch(cart.name)) return false;
            cart.disabled = flags & 1U;
            if (tag == 193) {
                if (flags || b.type != "minecraft:command_block_minecart") return false;
                auto& drive = cart.device.emplace<CommandCart>();
                if (!decode_program(r, drive.program) || !drive.valid()) return false;
            } else if (tag == 164) {
                if (flags) return false;
                if (b.type == "minecraft:furnace_minecart") {
                    auto& drive = cart.device.emplace<FurnaceCart>();
                    std::uint64_t x{}, z{};
                    if (!r.get(drive.fuel) || !r.get(x) || !r.get(z)) return false;
                    drive.push_x = std::bit_cast<double>(x);
                    drive.push_z = std::bit_cast<double>(z);
                } else if (b.type == "minecraft:tnt_minecart") {
                    auto& bomb = cart.device.emplace<ExplosiveCart>();
                    std::uint32_t power{}, speed{};
                    if (!r.get(bomb.fuse) || !r.get(power) || !r.get(speed)) return false;
                    bomb.power = std::bit_cast<float>(power);
                    bomb.speed_factor = std::bit_cast<float>(speed);
                } else return false;
            } else if (b.type == "minecraft:spawner_minecart") {
                if (tag == 299 || !decode_spawner(r, cart.cage.emplace(), flags & 2U, true)) return false;
            } else {
                if ((flags & 2U) || (b.type != "minecraft:hopper_minecart" &&
                                    b.type != "minecraft:chest_minecart")) return false;
                cart.slots.resize(b.type == "minecraft:hopper_minecart" ? 5 : 27);
                if (tag == 299) {
                    if (!sealed(cart.loot.emplace())) return false;
                } else for (auto& item : cart.slots) if (!r.stack(item)) return false;
            }
            c.body = std::move(b);
            return valid_extension(c);
        }
        if (tag == 156) {
            auto& dragon = b.dragon.emplace();
            std::uint32_t yaw{}, pitch{}, health{};
            std::uint8_t bits{};
            if (!r.get(yaw) || !r.get(pitch) || !r.get(health) || !r.get(dragon.phase) || !r.get(bits) || bits > 7)
                return false;
            dragon.yaw = std::bit_cast<float>(yaw);
            dragon.pitch = std::bit_cast<float>(pitch);
            dragon.health = std::bit_cast<float>(health);
            dragon.invulnerable = bits & 1U;
            dragon.no_ai = bits & 2U;
            dragon.silent = bits & 4U;
            c.body = std::move(b);
            return valid_extension(c);
        }
        if (tag == 149) {
            auto& gem = b.crystal.emplace();
            std::uint32_t yaw{}, pitch{};
            std::uint8_t bits{};
            if (!r.get(yaw) || !r.get(pitch) || !r.get(bits) || bits > 7 ||
                ((bits & 4U) && !r.pos(gem.beam.emplace()))) return false;
            gem.yaw = std::bit_cast<float>(yaw);
            gem.pitch = std::bit_cast<float>(pitch);
            gem.bottom = bits & 1U;
            gem.invulnerable = bits & 2U;
            c.body = std::move(b);
            return valid_extension(c);
        }
        if (tag == 110 || tag == 201 || tag == 112 || (tag >= 159 && tag <= 161) || tag == 190 || tag == 191 || tag == 251 || tag == 269 || tag == 270) {
            auto& shot = b.projectile.emplace();
            shot.lingering = tag == 201;
            std::uint32_t yaw{}, pitch{};
            std::uint8_t flags{};
            std::uint16_t count{};
            if (!r.get(yaw) || !r.get(pitch) || !r.get(flags) || flags > 7 || !r.stack(shot.item) ||
                !r.get(count) || count > max_projectile_tags) return false;
            shot.yaw = std::bit_cast<float>(yaw);
            shot.pitch = std::bit_cast<float>(pitch);
            shot.on_ground = flags & 1U;
            shot.launched = flags & 2U;
            shot.left_owner = flags & 4U;
            auto remaining = max_projectile_tag_bytes;
            shot.tags.resize(count);
            for (auto& label : shot.tags) {
                std::uint16_t bytes{};
                if (!r.get(bytes) || bytes > remaining || !r.bytes(bytes, label)) return false;
                remaining -= bytes;
            }
            if ((tag >= 159 && tag <= 161) || tag == 190 || tag == 191 || tag == 251 || tag == 269 || tag == 270) {
                const std::string_view type = tag == 270 ? "minecraft:shulker_bullet" :
                                              tag == 269 ? "minecraft:wither_skull" :
                                              tag == 251 ? "minecraft:llama_spit" :
                                              tag == 190 ? "minecraft:wind_charge" :
                                              tag == 191 ? "minecraft:breeze_wind_charge" :
                                              tag == 159 ? "minecraft:dragon_fireball" :
                                              tag == 160 ? "minecraft:small_fireball" : "minecraft:fireball";
                auto& f = shot.directional.emplace();
                std::uint64_t acceleration{};
                std::uint8_t bits{};
                if (b.type != type || !r.get(f.owner_high) || !r.get(f.owner_low) || !r.get(acceleration) ||
                    !r.get(f.fire) || !r.get(bits) || bits > 15 || ((tag == 161 || tag == 269) && !r.get(f.power))) return false;
                if (tag == 270) {
                    auto& g = f.guidance;
                    if (!r.get(g.target.hi) || !r.get(g.target.lo) || !r.get(g.direction) || !r.get(g.steps)) return false;
                    for (auto* value : {&g.delta.x, &g.delta.y, &g.delta.z}) {
                        std::uint64_t word{};
                        if (!r.get(word)) return false;
                        *value = std::bit_cast<double>(word);
                    }
                    if (!g.valid()) return false;
                }
                f.acceleration = std::bit_cast<double>(acceleration);
                f.silent = bits & 1;
                f.invulnerable = bits & 2;
                f.no_gravity = bits & 4;
                f.glowing = bits & 8;
            }
            if (tag == 112) {
                auto& f = shot.flight.emplace();
                std::uint8_t bits{};
                std::uint64_t damage{};
                if (!r.get(bits) || bits > 15 || !r.get(f.pickup) || !r.get(f.shake) || !r.get(f.fire) ||
                    !r.get(f.life) || !r.get(f.lifetime) || !r.get(f.duration) || !r.get(damage) ||
                    !r.stack(f.weapon)) return false;
                f.critical = bits & 1U;
                f.in_ground = bits & 2U;
                f.dealt_damage = bits & 4U;
                f.angled = bits & 8U;
                f.damage = std::bit_cast<double>(damage);
            }
            c.body = std::move(b);
            return valid_extension(c);
        }
        if (!r.get(b.fuse) || !r.get(b.fire)) return false;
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
            if (const auto* p = contracts::get_if<PlayerPresence>(&c.body); p && !has_player_rules(log.rules_id) &&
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

std::size_t encoded_size(const CommandBody& body, DimensionId dimension) {
    Writer counter;
    counter.remaining = SIZE_MAX;
    encode_command(counter, {0, body, dimension});
    return SIZE_MAX - *counter.remaining;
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
