// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "bulb_event.hpp"
#include <circuit/gameplay/plain_placement.hpp>
#include "sign_prefix.hpp"
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/contracts/trial_event.hpp>
#include <circuit/gameplay/bell.hpp>
#include <circuit/gameplay/vibration.hpp>
#include "avatar.hpp"
#include "../server/server_data.hpp"
#include <circuit/contracts/animal_strike.hpp>
#include <circuit/contracts/bundle_use.hpp>
#include <circuit/contracts/creeper_event.hpp>
#include <circuit/contracts/tripwire.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rules.hpp>
#include <bit>
#include <iterator>
#include <cmath>
#include <stdexcept>
#include <type_traits>

namespace circuit::view {
using namespace contracts;
namespace {
void include_grants(std::vector<std::uint32_t>& known, const std::vector<std::uint32_t>& grants) {
    if (std::ranges::includes(known, grants)) return;
    std::vector<std::uint32_t> merged;
    merged.reserve(known.size() + grants.size());
    std::ranges::set_union(known, grants, std::back_inserter(merged));
    known.swap(merged);
}

PlayerKey actor(const CommandBody& body, bool& used) {
    if (const auto* grant = contracts::get_if<KnowRecipes>(&body)) {
        used = true;
        return grant->player;
    }
    if (const auto* input = contracts::get_if<PlayerUseAnimal>(&body); input && input->inspect_hand) {
        used = true;
        return input->player;
    }
    if (const auto* ride = contracts::get_if<PlayerMount>(&body)) {
        used = true;
        return ride->player;
    }
    if (const auto* boat = contracts::get_if<PlayerBoat>(&body)) {
        used = true;
        return boat->player;
    }
    if (const auto* visit = contracts::get_if<PlayerVisit>(&body)) {
        used = true;
        return visit->player;
    }
    if (const auto* trade = contracts::get_if<PlayerMerchant>(&body)) {
        used = true;
        return trade->player;
    }
    if (const auto* cart = contracts::get_if<PlayerCart>(&body)) {
        used = true;
        return cart->player;
    }
    if (const auto* click = contracts::get_if<ContainerClick>(&body); click && click->cart.value) {
        used = true;
        return click->player;
    }
    if (const auto* close = contracts::get_if<CloseContainer>(&body); close && close->cart.value) {
        used = true;
        return close->player;
    }
    if (const auto* ignite = contracts::get_if<PlayerIgniteCreeper>(&body)) {
        used = true;
        return ignite->player;
    }
    if (const auto* bucket = contracts::get_if<PlayerUseItem>(&body); bucket && bucket->fish_bucket) {
        used = true;
        return bucket->player;
    }
    if (const auto* drop = contracts::get_if<DropItem>(&body); drop && drop->bundle_index >= 0) {
        used = true;
        return drop->player;
    }
    if (const auto* hand = contracts::get_if<PlayerUse>(&body); hand && hand->restricted()) {
        used = true;
        return hand->player;
    }
    if (const auto* glide = contracts::get_if<PlayerGlide>(&body)) {
        used = true;
        return glide->player;
    }
    if (const auto* boost = contracts::get_if<PlayerBoost>(&body)) {
        used = true;
        return boost->player;
    }
    if (const auto* rod = contracts::get_if<PlayerFishing>(&body)) {
        used = true;
        return rod->player;
    }
    if (const auto* bow = contracts::get_if<PlayerCrossbow>(&body)) {
        used = true;
        return bow->player;
    }
    if (const auto* spear = contracts::get_if<PlayerTrident>(&body)) {
        used = true;
        return spear->player;
    }
    if (const auto* horn = contracts::get_if<PlayerHorn>(&body)) {
        used = true;
        return horn->player;
    }
    if (const auto* action = contracts::get_if<PlayerStatistic>(&body)) {
        used = true;
        return action->player;
    }
    if (const auto* hit = contracts::get_if<PlayerHitBlock>(&body)) {
        used = true;
        return hit->player;
    }
    if (const auto* binding = contracts::get_if<BindPlayerName>(&body)) {
        used = true;
        return binding->player;
    }
    if (const auto* program = contracts::get_if<EditCommandBlock>(&body)) {
        used = true;
        return program->player;
    }
    if (const auto* edit = contracts::get_if<EditEditor>(&body)) {
        used = true;
        return edit->player;
    }
    if (const auto* edit = contracts::get_if<PlayerSignUpdate>(&body)) {
        used = true;
        return edit->player;
    }
    if (const auto* turn = contracts::get_if<PlayerFrozenTick>(&body)) {
        used = true;
        return turn->player;
    }
    if (const auto* step = contracts::get_if<PlayerSpinTick>(&body)) {
        used = true;
        return step->player;
    }
    if (const auto* input = contracts::get_if<PlayerMove>(&body)) return input->player;
    if (const auto* input = contracts::get_if<PlayerSneak>(&body)) return input->player;
    if (const auto* input = contracts::get_if<PlayerResume>(&body)) return input->player;
    throw std::logic_error("unsupported frozen command");
}
// Validate the complete spawn triple before publishing any packet or
// unlocking the next use. The trace alone cannot supply the stack patch.
void check_drop(const DropItem& input, std::span<const TraceRecord> group, const gameplay::Entity& entity) {
    using enum TraceKind;
    if (group.size() != 6 || group.front().kind != command_applied ||
        bundle_use_data(group[1]) != BundleUse::drop || PlayerKey{group[1].a, group[1].b} != input.player ||
        group[2].kind != entity_spawned || group[2].a != entity.id.value || !group[2].a ||
        group[2].c != std::to_underlying(gameplay::EntityKind::item) || entity.kind != gameplay::EntityKind::item ||
        group[2].b != gameplay::entity_payload(entity) || group[2].pos != block_of(input.position) ||
        group[3].kind != entity_spawn_position || group[4].kind != entity_spawn_velocity ||
        group[5].kind != player_slot_changed || group[5].c >> 48 != input.slot ||
        entity.position != input.position || entity.velocity != input.velocity ||
        entity.item().age || entity.item().pickup_delay != 40 || entity.item().stack.empty())
        throw std::logic_error("inconsistent frozen bundle drop");
    const auto matches = [&](const TraceRecord& e, Vec3 v) {
        return e.pos == group[2].pos && e.a == double_bits(v.x) && e.b == double_bits(v.y) && e.c == double_bits(v.z);
    };
    if (!matches(group[3], input.position) || !matches(group[4], input.velocity))
        throw std::logic_error("inconsistent frozen bundle vectors");
    auto key = group.front().key;
    for (const auto& event : group.subspan(1)) {
        ++key.seq;
        if (event.key != key) throw std::logic_error("unlinked frozen bundle drop");
    }
}

// All armor writes can precede player_attack, including a shield cost
// before a blocked strike. Authorize the second player only after reading
// the complete contact. A counterattack may point back to the spinner.
void check_spin(std::span<const TraceRecord> group, auto& notice, std::optional<PlayerKey> other,
                std::set<PlayerKey>& victims, std::map<EntityView::Target, EntityView::FrozenContact>& contacts,
                auto&& add_drop) {
    using enum TraceKind;
    const auto fail = [] { throw std::logic_error("inconsistent frozen Riptide contact"); };
    const auto triplet = [&](const TraceRecord& event) {
        const Vec3 v{bits_double(event.a), bits_double(event.b), bits_double(event.c)};
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) fail();
        return v;
    };
    if (group.front().kind == command_rejected) {
        if (group.size() != 1) fail();
        return;
    }
    if (group.front().kind != command_applied) fail();
    bool primary = false;
    std::optional<PlayerKey> target;
    for (std::size_t i = 1; i < group.size(); ++i) {
        const auto& event = group[i];
        auto key = event.key;
        const auto follows = [&](const TraceRecord& next) {
            ++key.seq;
            if (next.key != key) fail();
        };
        if (event.kind == entity_spawned) {
            if (i + 2 >= group.size()) fail();
            const auto& at = group[i + 1];
            const auto& motion = group[i + 2];
            follows(at);
            follows(motion);
            if (at.kind != entity_spawn_position || motion.kind != entity_spawn_velocity ||
                at.pos != event.pos || motion.pos != event.pos) fail();
            add_drop(event, triplet(at), triplet(motion));
            i += 2;
            continue;
        }
        if (event.kind == player_strike || event.kind == animal_strike || event.kind == endermite_hurt ||
            event.kind == slime_hurt || event.kind == silverfish_hurt || event.kind == iron_golem_hurt ||
            event.kind == blaze_hurt || event.kind == ghast_hurt || event.kind == breeze_hurt || event.kind == witch_hurt || event.kind == cat_hurt ||
                event.kind == villager_hurt || event.kind == zombie_villager_hurt ||
                contracts::equipped_species(contracts::strike::ground_species(event.kind)) ||
            event.kind == enderman_hurt || event.kind == warden_hurt ||
            event.kind == undead_variant_hurt ||
            event.kind == hostile_hurt || event.kind == spider_hurt || event.kind == fish_hurt ||
            event.kind == animal_strike_motion || event.kind == animal_strike_sound)
            fail();
        if (event.kind != player_attack) continue;
        if (event.c != notice.admission || i + 1 >= group.size()) fail();
        const PlayerKey from{event.a, event.b};
        const auto& victim = group[++i];
        follows(victim);
        if (victim.kind == player_strike) {
            const PlayerKey to{victim.a, victim.b};
            if (victim.c & strike::thorns) {
                if (!target || from != *target || to != notice.actor) fail();
            } else {
                if (primary || from != notice.actor || to == from || to == PlayerKey{} ||
                    !(victim.c & strike::strong) || (victim.c & (strike::secondary | strike::sweep))) fail();
                target = to;
            }
            victims.insert(to);
            const bool impulse = i + 1 < group.size() && group[i + 1].kind == player_impulse;
            if (impulse != bool(victim.c & strike::impulse)) fail();
            if (impulse) {
                follows(group[++i]);
                triplet(group[i]);
            }
        } else {
            if (primary || from != notice.actor || i + 1 >= group.size()) fail();
            const auto& sound = group[++i];
            follows(sound);
            const auto hit = victim.kind == fish_hurt ? fish_strike_data(victim, sound) :
                victim.kind == slime_hurt ? slime_strike_data(victim, sound) :
                strike::ground_species(victim.kind) != GroundSpecies{} ? ground_strike_data(victim, sound) :
                victim.kind == spider_hurt ? spider_strike_data(victim, sound) :
                victim.kind == undead_variant_hurt ? undead_variant_strike_data(victim, sound) :
                victim.kind == hostile_hurt ? hostile_strike_data(victim, sound) :
                victim.kind == endermite_hurt ? endermite_strike_data(victim, sound) : animal_strike_data(victim, sound);
            if (!hit || !(hit->flags & strike::strong) || (hit->flags & (strike::sweep | strike::secondary))) fail();
            if (hit->flags & strike::hit) {
                if (i + 1 >= group.size() || group[i + 1].kind != animal_strike_motion) fail();
                const auto& motion = group[++i];
                follows(motion);
                if (motion.pos != victim.pos) fail();
                contacts[{event.dimension, hit->target}] = {hit->after, triplet(motion)};
            }
        }
        primary = true;
    }
    if (other && other != target) fail();
    if (primary) notice.impacts.assign(group.begin(), group.end());
}

void check_trident(const PlayerTrident& input, std::span<const TraceRecord> group,
                    const VersionBundle& bundle, auto& notice, auto&& next_projectile) {
    using enum TraceKind;
    const auto fail = [] { throw std::logic_error("inconsistent frozen trident action"); };
    if (group.front().kind == command_rejected) {
        if (group.size() != 1) fail();
        return;
    }
    if (group.front().kind != command_applied || input.ticks < 10) fail();
    auto key = group.front().key;
    for (const auto& event : group.subspan(1)) {
        ++key.seq;
        if (event.key != key) fail();
    }
    const auto update = [&](const TraceRecord& e) {
        return e.kind == player_slot_changed && PlayerKey{e.a, e.b} == input.player && e.c >> 48 == input.slot;
    };
    if (group.size() == 3 || group.size() == 4) {
        const auto& sound = group[group.size() - 2];
        const auto& impulse = group.back();
        if ((group.size() == 4 && !update(group[1])) || sound.kind != trident_spin_sound ||
            PlayerKey{sound.a, sound.b} != input.player || !sound.c || sound.c > UINT8_MAX ||
            impulse.kind != player_impulse || sound.pos != impulse.pos || !std::isfinite(bits_double(impulse.a)) ||
            !std::isfinite(bits_double(impulse.b)) || !std::isfinite(bits_double(impulse.c))) fail();
        notice.cue = sound;
        notice.impulse = impulse;
        return;
    }
    if ((group.size() != 5 && group.size() != 6) || (group.size() == 6 && !update(group.back()))) fail();
    const auto& entity = next_projectile();
    const auto& born = group[1];
    const auto& cue = group[4];
    const auto matches = [&](const TraceRecord& e, Vec3 v) {
        return e.pos == born.pos && e.a == double_bits(v.x) && e.b == double_bits(v.y) && e.c == double_bits(v.z);
    };
    if (entity.kind != gameplay::EntityKind::trident || !entity.supports_trident(bundle) ||
        born.kind != entity_spawned || !born.a || born.a != entity.id.value || born.b != gameplay::entity_payload(entity) ||
        born.c != std::to_underlying(entity.kind) || born.pos != block_of(entity.position) ||
        group[2].kind != entity_spawn_position || !matches(group[2], entity.position) ||
        group[3].kind != entity_spawn_velocity || !matches(group[3], entity.velocity) ||
        cue.kind != trident_throw_sound || cue.a != born.a ||
        static_cast<std::uint32_t>(cue.c) != std::bit_cast<std::uint32_t>(1.f)) fail();
    const auto& trident = entity.trident();
    if (trident.owner != input.player || trident.projectile.empty() ||
        trident.projectile.item != gameplay::items::trident || trident.pickup != (group.size() == 6 ? 1 : 2) ||
        trident.in_ground || trident.returning || trident.dealt_damage || trident.life || trident.shake) fail();
    notice.cue = cue;
}

template <typename Launch>
void check_rocket(const Launch& input, std::span<const TraceRecord> group,
                  const gameplay::Entity& entity, const VersionBundle& bundle) {
    using enum TraceKind;
    const auto fail = [] { throw std::logic_error("inconsistent frozen firework launch"); };
    if ((group.size() != 4 && group.size() != 5) || group.front().kind != command_applied ||
        entity.kind != gameplay::EntityKind::firework_rocket || !entity.supports_rocket(bundle)) fail();
    auto key = group.front().key;
    for (const auto& event : group.subspan(1)) {
        ++key.seq;
        if (event.key != key) fail();
    }
    constexpr bool boost = std::is_same_v<Launch, PlayerBoost>;
    // Boost positions come from the avatar at the command boundary.
    // It can move again before the next player clock receipt.
    auto at = entity.position;
    if constexpr (!boost) {
        if (input.cooling || !(input.reach & 1)) fail();
        const auto face = offset(input.face);
        at = {input.pos.x + static_cast<double>(input.cursor_x) + .15 * face.dx,
              input.pos.y + static_cast<double>(input.cursor_y) + .15 * face.dy,
              input.pos.z + static_cast<double>(input.cursor_z) + .15 * face.dz};
    }
    const auto& born = group[1];
    const auto& rocket = entity.rocket();
    const auto matches = [&](const TraceRecord& e, Vec3 v) {
        return e.pos == born.pos && e.a == double_bits(v.x) && e.b == double_bits(v.y) && e.c == double_bits(v.z);
    };
    if (born.kind != entity_spawned || !born.a || born.a != entity.id.value || born.b != gameplay::entity_payload(entity) ||
        born.c != std::to_underlying(entity.kind) || entity.position != at || entity.velocity.y != .05 ||
        born.pos != block_of(at) || group[2].kind != entity_spawn_position || !matches(group[2], at) ||
        group[3].kind != entity_spawn_velocity || !matches(group[3], entity.velocity) || rocket.angled || rocket.life ||
        rocket.attached != boost || rocket.owner != input.player ||
        rocket.projectile.item != gameplay::items::firework_rocket ||
        rocket.projectile.empty()) fail();
    // The authoritative game mode decides whether the command spends an
    // item. The projectile retains the hand's original count and patch.
    if (group.size() == 5) {
        const auto& debit = group[4];
        auto rest = rocket.projectile;
        if (!--rest.count) rest = {};
        if (debit.kind != player_slot_changed || PlayerKey{debit.a, debit.b} != input.player ||
            debit.c != ((static_cast<std::uint64_t>(input.slot) << 48) | pack_stack(rest))) fail();
    }
}

// A successful command is either a debit (optional in creative), a
// weapon update and a latch, or one or more launches followed by a weapon
// update and possible break. Only the sounds and break need replay here.
void check_crossbow(const PlayerCrossbow& input, std::span<const TraceRecord> group,
                    std::vector<TraceRecord>& effects, auto&& next_projectile) {
    using enum TraceKind;
    const auto fail = [] { throw std::logic_error("inconsistent frozen crossbow action"); };
    if (group.front().kind == command_rejected) {
        if (group.size() != 1) fail();
        return;
    }
    if (group.front().kind != command_applied) fail();
    auto key = group.front().key;
    for (const auto& event : group.subspan(1)) {
        ++key.seq;
        if (event.key != key) fail();
    }
    const auto own = [&](const TraceRecord& e) { return PlayerKey{e.a, e.b} == input.player; };
    const auto update = [&](const TraceRecord& e) {
        return e.kind == player_slot_changed && own(e) && e.c >> 48 == input.slot;
    };
    const auto pitch = [](std::uint64_t bits) {
        const float value = std::bit_cast<float>(static_cast<std::uint32_t>(bits));
        return std::isfinite(value) && value > 0;
    };
    group = group.subspan(1);
    if (input.ticks) {
        if (group.size() == 3) {
            const auto& ammo = group.front();
            const auto slot = ammo.c >> 48;
            if (ammo.kind != player_slot_changed || !own(ammo) || slot < 9 || slot > offhand_slot ||
                slot == input.slot) fail();
            group = group.subspan(1);
        }
        if (group.size() != 2 || !update(group.front()) || group.back().kind != crossbow_loaded ||
            !own(group.back()) || std::uint32_t(group.back().c) != input.slot || !pitch(group.back().c >> 32)) fail();
        effects.push_back(group.back());
        return;
    }
    while (group.size() >= 4 && group.front().kind == crossbow_shot_sound) {
        const auto& cue = group[0];
        const auto& born = group[1];
        const auto& entity = next_projectile();
        const auto same = [&](const TraceRecord& e, Vec3 v) {
            return e.pos == born.pos && e.a == double_bits(v.x) && e.b == double_bits(v.y) && e.c == double_bits(v.z);
        };
        if (entity.kind == gameplay::EntityKind::firework_rocket) {
            const auto& rocket = entity.rocket();
            if (!rocket.angled || rocket.owner != input.player || rocket.life ||
                rocket.projectile.item != gameplay::items::firework_rocket || rocket.projectile.empty()) fail();
        } else if (entity.kind != gameplay::EntityKind::arrow || !entity.arrow().shot ||
                   entity.arrow().shot->player_owner() != input.player ||
                   entity.arrow().shot->weapon.item != gameplay::items::crossbow) fail();
        if (!cue.a || !pitch(cue.c) || born.kind != entity_spawned || born.a != cue.a ||
            born.b != gameplay::entity_payload(entity) || born.c != std::to_underlying(entity.kind) ||
            entity.id.value != cue.a ||
            born.pos != block_of(entity.position) || group[2].kind != entity_spawn_position ||
            group[3].kind != entity_spawn_velocity || !same(group[2], entity.position) || !same(group[3], entity.velocity))
            fail();
        effects.push_back(cue);
        group = group.subspan(4);
    }
    if (effects.empty() || group.empty() || group.size() > 2 || !update(group.front())) fail();
    const bool empty = !(group.front().c & ((std::uint64_t{1} << 48) - 1));
    if ((group.size() == 2) != empty) fail();
    if (empty) {
        if (group.back().kind != player_bow_broken || !own(group.back()) || group.back().c != input.slot) fail();
        effects.push_back(group.back());
    }
}
} // namespace

namespace {
struct TradeImages {
    using Target = std::pair<DimensionId, EntityId>;
    std::set<PlayerKey> buyers;
    std::set<Target> sellers;
    std::span<const gameplay::Entity> births;
    std::map<PlayerKey, EntityId> expected{};

    [[noreturn]] static void invalid() { throw std::logic_error("inconsistent frozen merchant events"); }

    void inspect(const Command& command, std::span<const TraceRecord> group, PlayerKey owner,
                 const VersionBundle& bundle, const auto* previous, auto& spawned) {
        using enum TraceKind;
        const auto* visit = contracts::get_if<PlayerVisit>(&command.body);
        const auto* trade = contracts::get_if<PlayerMerchant>(&command.body);
        const auto* move = contracts::get_if<PlayerMove>(&command.body);
        if (group.empty() || (!trade && !visit && !move)) invalid();
        if (group.front().kind == command_rejected) {
            if (group.size() != 1) invalid();
            return;
        }
        const auto level = command.dimension;
        const auto id = visit ? visit->target : trade ? trade->target : EntityId{};
        if (move) {
            if (group.back().kind != command_applied) invalid();
            group = group.first(group.size()-1);
        } else {
            if (group.front().kind != command_applied) invalid();
            group = group.subspan(1);
            if (!trade || trade->action != PlayerMerchant::Action::close) sellers.emplace(level, id);
        }
        buyers.insert(owner);
        expected[owner] = move || (trade && trade->action == PlayerMerchant::Action::close) ? EntityId{} : id;
        bool closed{}, opened{}, child{}, cured{};
        unsigned sales{}, slots{};
        for (std::size_t n = 0; n < group.size(); ++n) {
            const auto& e = group[n];
            switch (e.kind) {
            case player_slot_changed:
                if (PlayerKey{e.a, e.b} != owner || (e.c >> 48) > player_slots) invalid();
                break;
            case merchant_open: case merchant_closed: case merchant_trade: case merchant_slots:
                if (!e.c || PlayerKey{e.a, e.b} != owner || (id.value && e.c != id.value)) invalid();
                if (e.kind == merchant_open) {
                    if (!visit || opened) invalid();
                    opened = true;
                } else if (e.kind == merchant_closed) {
                    if (closed || (!move && (!trade || trade->action != PlayerMerchant::Action::close))) invalid();
                    closed = true;
                } else if (e.kind == merchant_trade) {
                    if (!trade || trade->action != PlayerMerchant::Action::click || trade->slot != 2) invalid();
                    ++sales;
                } else if (!trade || ++slots != 1) invalid();
                break;
            case villager_talk: {
                const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c));
                if (e.a != id.value || !std::isfinite(pitch) || !pitch || std::abs(pitch) > 4.f) invalid();
                break;
            }
            case resident_status:
                if (!visit || cured || e.a != id.value || e.b != 16 || e.c) invalid();
                cured = true;
                break;
            case bundle_use:
                if (!trade || PlayerKey{e.a,e.b} != owner || !bundle_use_data(e)) invalid();
                break;
            case entity_spawned: {
                if (births.empty() || n+2 >= group.size()) invalid();
                const auto& born = births.front();
                const Target target{level, born.id};
                const auto same = [&](std::size_t k, TraceKind type, Vec3 v) {
                    const auto& record = group[n+k];
                    return record.kind == type && record.pos == e.pos && record.a == double_bits(v.x) &&
                           record.b == double_bits(v.y) && record.c == double_bits(v.z);
                };
                if (!e.a || e.a == UINT64_MAX || born.id.value != e.a || !born.matches_kind() ||
                    !born.has_active_kind(portal_rules) || gameplay::entity_payload_fault(born) ||
                    !born.supports_village(bundle) || born.returns || born.tick_count || !within_border(born.position) ||
                    !gameplay::entity_level(bundle, bundle.shape(level), born.position.y) || e.pos != block_of(born.position) ||
                    !finite(born.velocity) || e.b != gameplay::entity_payload(born) || e.c != std::to_underlying(born.kind) ||
                    !same(1,entity_spawn_position,born.position) || !same(2,entity_spawn_velocity,born.velocity) ||
                    (previous && (previous->spawned.contains(target) || previous->captured.contains(target))) ||
                    !spawned.emplace(target, born).second) invalid();
                births = births.subspan(1);
                n += 2;
                if (born.village_family()) {
                    if (!visit || child || ++n == group.size() || group[n].kind != spawn_egg_child ||
                        group[n].a != visit->hand || PlayerKey{group[n].b,group[n].c} != owner ||
                        (born.kind == gameplay::EntityKind::villager ? born.resident().age >= 0 : !born.zombie().baby))
                        invalid();
                    child = true;
                } else if (born.kind == gameplay::EntityKind::experience_orb) {
                    if (!sales) invalid();
                } else if (born.kind != gameplay::EntityKind::item || visit) invalid();
                break;
            }
            default: invalid();
            }
        }
        if (visit && !opened) expected[owner] = {};
        if ((move || (trade && trade->action == PlayerMerchant::Action::close)) != closed ||
            (trade && !closed && ((slots != 0) == (sales != 0))) ||
            (int(opened) + int(cured) + int(child) > 1)) invalid();
    }

    void verify(const runtime::CommandPrefix& receipt, const VersionBundle& bundle) const {
        if (!births.empty() || buyers.size() != receipt.trades.size() || sellers.size() != receipt.sellers.size()) invalid();
        for (const auto& [buyer, session] : receipt.trades) {
            const auto known = expected.find(buyer);
            if (!buyers.contains(buyer) || known == expected.end() || session.target != known->second) invalid();
            gameplay::PlayerInventory test;
            test.player = buyer;
            test.avatar.emplace();
            test.merchant.edit() = session;
            if (!test.valid_merchant(bundle)) invalid();
        }
        for (const auto& [target, actor] : receipt.sellers) {
            if (!sellers.contains(target) || (!actor.village_family() && !actor.merchant_actor()) || !actor.matches_kind() ||
                !actor.supports_equipped(bundle) ||
                target.second != actor.id || actor.returns || !actor.supports_village(bundle) ||
                !actor.supports_zombie(bundle) || gameplay::entity_payload_fault(actor) ||
                !within_border(actor.position) || !gameplay::entity_level(bundle, bundle.shape(target.first), actor.position.y))
                invalid();
        }
    }
};
} // namespace
void Sessions::commit_prefix(std::span<const Command> admitted, const runtime::CommandPrefix& receipt) {
    if (!avatars() || config_.chunk_projection != ChunkProjection::current ||
        !ticking_.frozen || ticking_.steps || !published_ || *published_ == UINT64_MAX || admitted.empty())
        throw std::logic_error("unexpected frozen command group");
    std::optional<PrefixImages> images;
    try {
        if (receipt.target != *published_ + 1 || receipt.events.empty() ||
            receipt.first_root != (prefix_ ? prefix_->roots : 0) || admitted.size() > UINT64_MAX - receipt.first_root ||
            (prefix_ && (prefix_->pending || receipt.events.size() > SIZE_MAX - prefix_->records)))
            throw std::logic_error("unlinked frozen command group");
        images = check_prefix(admitted, receipt);
    } catch (const std::exception& e) {
        const auto refused = std::ranges::find(receipt.events, TraceKind::command_rejected, &TraceRecord::kind);
        if (!recover(e, "a frozen command group", receipt.events,
                     refused == receipt.events.end() ? 0 : static_cast<std::size_t>(refused - receipt.events.begin()))) throw;
        for (const auto& [id, _] : clients_) stale(id);
        if (receipt.events.empty()) return;
        images = bare_prefix(receipt);
        for (const auto& event : receipt.events)
            if (event.kind == TraceKind::command_applied || event.kind == TraceKind::command_rejected) settle(event);
    }
    store_prefix(admitted, receipt, std::move(*images));
}

Sessions::PrefixImages Sessions::check_prefix(std::span<const Command> admitted, const runtime::CommandPrefix& receipt) const {
    // Validate the complete receipt before changing a subscription. One
    // command may write the same slot repeatedly or produce no slot at all.
    std::map<SlotKey, std::uint64_t> touched;
    std::vector<FrozenNotice> notices;
    std::map<EntityView::Target, gameplay::Entity> spawned;
    std::size_t count{};
    CoatChanges dyes;
    FishChanges fish;
    std::size_t placement_index{};
    std::map<CommittedPrefix::Cell, runtime::ChangeFeed::Block> blocks;
    std::map<CommittedPrefix::Cell, PassiveSpawner> cages;
    struct CampfireChange {
        std::array<std::uint64_t, 4> food{};
        std::array<bool, 4> carried{};
        bool empty_start{};
    };
    SignEdits signs;
    std::map<CommittedPrefix::Cell, CampfireChange> campfires;
    std::map<CommittedPrefix::Cell, bool> conduits;
    std::map<CommittedPrefix::Cell, gameplay::BlockState> trials, excavations, editors;
    std::span<const gameplay::Entity> bucket_spawns{receipt.fish_bucket_spawns};
    std::span<const gameplay::Entity> fishing{receipt.fishing_entities};
    std::span<const gameplay::Entity> cart_births{receipt.cart_births};
    TradeImages trading{{}, {}, receipt.trade_births};
    CartUpdates carts;
    std::set<std::uint64_t> fishing_roots, block_use_roots;
    std::span<const gameplay::Entity> block_drops{receipt.block_use_drops};
    auto last = prefix_ ? prefix_->admission : 0;
    auto root = receipt.first_root;
    std::size_t index{}, score_index{}, bar_index{}, storage_index{}, shots{}, rockets{}, spears{};
    std::set<PlayerKey> spin_actors, spin_victims;
    std::map<EntityView::Target, EntityView::FrozenContact> contacts;
    std::set<std::uint64_t> spin_roots;
    std::size_t spin_drops{};
    std::set<PlayerKey> turns;
    std::set<std::uint64_t> avatar_roots;
    std::size_t frozen_drops{}, rescues{}, updated{};
    runtime::RecipeGrants grants;
    std::map<PlayerKey, Knowledge> journals;
    bool used = false;
    for (const auto& command : admitted) {
        const auto* grant = contracts::get_if<KnowRecipes>(&command.body);
        if (grant && (bundle_.rules->id != portal_rules || !config_.data ||
                      !runtime::frozen_recipe_grant(*grant, config_.data->game.get())))
            throw std::logic_error("unsupported frozen recipe grant");
        const auto* glide = contracts::get_if<PlayerGlide>(&command.body);
        const auto* boost = contracts::get_if<PlayerBoost>(&command.body);
        if ((glide || boost) && (bundle_.rules->id != portal_rules ||
                                 !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen gliding action");
        const auto* ignite = contracts::get_if<PlayerIgniteCreeper>(&command.body);
        if (ignite && (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen creeper interaction");
        const auto* place = contracts::get_if<StoredPlacement>(&command.body);
        const auto* rod = contracts::get_if<PlayerFishing>(&command.body);
        if (rod && (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen rod");
        const auto* hand = contracts::get_if<PlayerUse>(&command.body);
        const bool horn = contracts::holds_alternative<PlayerHorn>(command.body);
        if (horn && (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen horn");
        if (contracts::holds_alternative<BindPlayerName>(command.body) &&
            (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen login name");
        const auto* programmer = contracts::get_if<EditCommandBlock>(&command.body);
        const auto* desk = contracts::get_if<EditEditor>(&command.body);
        const bool data_write = contracts::holds_alternative<ChangeBlockData>(command.body);
        const bool programming = programmer || desk || data_write || contracts::holds_alternative<BindPlayerName>(command.body);
        if (desk && (desk->action == editor::Action::load || desk->action == editor::Action::generate))
            throw std::logic_error("a structure placed in a frozen command");
        if ((programmer || desk || data_write) &&
            (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen command block edit");
        const auto* edit = contracts::get_if<PlayerSignUpdate>(&command.body);
        if (edit && (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen sign submission");
        const bool interaction = hand && hand->block_only();
        const bool reveal = contracts::holds_alternative<ResolveLoot>(command.body);
        if (reveal && (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen loot inspection");
        const auto* stat = contracts::get_if<PlayerStatistic>(&command.body);
        if (stat && (bundle_.rules->id != portal_rules || stat->action != StatisticAction::death_screen ||
                     !valid_player_extension(command.body, command.dimension) || !turns.insert(stat->player).second))
            throw std::logic_error("invalid frozen statistics input");
        const auto* hit = contracts::get_if<PlayerHitBlock>(&command.body);
        if (hit && (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen blow against a block");
        const auto* boat = contracts::get_if<PlayerBoat>(&command.body);
        const auto* cart = contracts::get_if<PlayerCart>(&command.body);
        const auto* click = contracts::get_if<ContainerClick>(&command.body);
        const auto* close = contracts::get_if<CloseContainer>(&command.body);
        const auto* mount = contracts::get_if<PlayerMount>(&command.body);
        const auto* touch = contracts::get_if<PlayerUseAnimal>(&command.body);
        const bool mobile = mount || boat || cart || (hand && hand->cart_only) || (click && click->cart.value) ||
                            (close && close->cart.value);
        if (mobile && (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen minecart action");
        const bool counter = contracts::holds_alternative<PlayerMerchant>(command.body) ||
                             contracts::holds_alternative<PlayerVisit>(command.body);
        if (counter && (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen merchant request");
        const bool local = programming || mobile || (touch && touch->inspect_hand) || counter || horn || edit || stat || hit || place || reveal || grant || glide || boost || ignite || rod || interaction ||
                           contracts::holds_alternative<PlayerMove>(command.body) ||
                           contracts::holds_alternative<PlayerSneak>(command.body) ||
                           contracts::holds_alternative<PlayerResume>(command.body) ||
                           contracts::holds_alternative<PlayerFrozenTick>(command.body);
        if (command.admission <= last || !valid_dimension(static_cast<std::uint8_t>(command.dimension)) ||
            (command.dimension != DimensionId::overworld && (bundle_.rules->id != portal_rules || !local)))
            throw std::logic_error("invalid frozen command admission");
        const auto* drop = contracts::get_if<DropItem>(&command.body);
        if (drop && (bundle_.rules->id != portal_rules || drop->bundle_index < 0 ||
                     !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen drop");
        const auto* bucket = contracts::get_if<PlayerUseItem>(&command.body);
        if (bucket && (!bucket->fish_bucket || bundle_.rules->id != portal_rules ||
                       !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen bucket use");
        bool fish_event = false;
        if (hand && ((!hand->launch_only && !interaction && !hand->cart_only) || bundle_.rules->id != portal_rules ||
                     !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen block use");
        const auto* spear = contracts::get_if<PlayerTrident>(&command.body);
        const auto* step = contracts::get_if<PlayerSpinTick>(&command.body);
        const auto* turn = contracts::get_if<PlayerFrozenTick>(&command.body);
        if (turn && (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension) ||
                     !turns.insert(turn->player).second))
            throw std::logic_error("invalid frozen player turn");
        std::optional<PlayerKey> other;
        if ((spear || step) && (bundle_.rules->id != portal_rules ||
                                !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen trident action");
        const auto* bow = contracts::get_if<PlayerCrossbow>(&command.body);
        if (bow && (bundle_.rules->id != portal_rules || !valid_player_extension(command.body, command.dimension)))
            throw std::logic_error("unsupported frozen crossbow action");
        const auto start = index;
        const auto* write = contracts::get_if<ScoreMutation>(&command.body);
        const auto* change = contracts::get_if<BossMutation>(&command.body);
        const auto* storage = contracts::get_if<CommandStorage>(&command.body);
        const auto* wall = contracts::get_if<WorldBorderChange>(&command.body);
        if (wall && (bundle_.rules->id != portal_rules || !wall->valid())) throw std::logic_error("invalid frozen border");
        const auto owner = (write || change || storage || wall || place || reveal || data_write) ? PlayerKey{} : actor(command.body, used);
        if (reveal || data_write || wall) used = true;
        const runtime::PlacementUpdate* placement{};
        if (place) {
            if (!scores_ || bundle_.rules->id != portal_rules || !place->valid(command.dimension) ||
                placement_index == receipt.placements.size())
                throw std::logic_error("missing frozen placement outcome");
            placement = &receipt.placements[placement_index++];
            if (placement->admission != command.admission || placement->command != *place ||
                !placement->result.matches(*place))
                throw std::logic_error("foreign frozen placement outcome");
            used = true;
        }
        const runtime::StorageUpdate* stored{};
        if (storage) {
            if (!scores_ || !storage->valid() || storage_index == receipt.command_storage.size())
                throw std::logic_error("missing frozen storage outcome");
            stored = &receipt.command_storage[storage_index++];
            if (stored->admission != command.admission || stored->command != *storage)
                throw std::logic_error("foreign frozen storage outcome");
            used = true;
        }
        const runtime::BossUpdate* bar{};
        if (change) {
            if (!scores_ || !change->valid() || bar_index == receipt.bossbars.size())
                throw std::logic_error("missing frozen boss bar outcome");
            bar = &receipt.bossbars[bar_index++];
            if (bar->admission != command.admission || bar->command != *change)
                throw std::logic_error("foreign frozen boss bar outcome");
            used = true;
        }
        const runtime::ScoreUpdate* score{};
        if (write) {
            if (!scores_ || !write->valid() || score_index == receipt.scores.size())
                throw std::logic_error("missing frozen scoreboard outcome");
            score = &receipt.scores[score_index++];
            if (score->admission != command.admission || score->command != *write ||
                (!std::holds_alternative<ScoreMutation::Operate>(write->write) && score->source))
                throw std::logic_error("foreign frozen scoreboard outcome");
            used = true;
        }
        last = command.admission;
        bool verdict = false;
        bool may_feed = false, unfastened = false;
        std::optional<std::size_t> leash_start;
        bool ended = false;
        bool loot_result = false;
        const auto* distribution = place && place->loot ? &*place->loot : nullptr;
        // A sponge can react twice during one placement. Keep the wet and
        // dry transitions of this root separate from earlier command roots.
        struct Transition { bool dry{}, wet{}; unsigned placement{}; };
        std::map<BlockPos, Transition> sponges;
        bool placed_sponge = false, mounted_bell = false, placed_plain = false;
        std::optional<BlockPos> pending_bloom;
        std::optional<BlockPos> pending_shriek;
        bool shriek_sent = false;
        bool release_trade = false;
        for (; index < receipt.events.size() && receipt.events[index].key.root == root; ++index) {
            const auto& event = receipt.events[index];
            if (event.key.tick != receipt.target || event.key.phase != Phase::commands || event.key.level != 0 ||
                event.dimension != command.dimension || (index && event.key <= receipt.events[index - 1].key))
                throw std::logic_error("unordered frozen command receipt");
            if (ended) throw std::logic_error("event after frozen placement result");
            if (event.kind == TraceKind::command_applied || event.kind == TraceKind::command_rejected) {
                if (verdict || event.a != last) throw std::logic_error("unexpected frozen command verdict");
                verdict = true;
                may_feed = event.kind == TraceKind::command_applied;
                if (score && score->result.has_value() != may_feed)
                    throw std::logic_error("contradictory frozen scoreboard outcome");
                if (bar && bar->result.has_value() != may_feed)
                    throw std::logic_error("contradictory frozen boss bar outcome");
                if (stored && stored->result.has_value() != may_feed)
                    throw std::logic_error("contradictory frozen storage outcome");
            } else if (score || bar || stored || wall || reveal || stat || horn) throw std::logic_error("foreign event for a private command root");
            if (event.kind == TraceKind::lead_change) {
                if (!verdict || (!touch && !boat && !boost) || !event.a || event.b || event.c ||
                    bundle_.rules->id != portal_rules || receipt.events[start].kind != TraceKind::command_applied)
                    throw std::logic_error("foreign frozen leash");
                if (!leash_start) leash_start = index;
            }
            if (event.kind >= TraceKind::lead_tie && event.kind <= TraceKind::knot_break && !leash_start)
                throw std::logic_error("foreign frozen leash sound");
            if (event.kind == TraceKind::loot_granted) {
                const auto* slots = distribution && distribution->slots ? &*distribution->slots : nullptr;
                const auto target = distribution && (slots || distribution->mode == LootGrant::Mode::give) ? place->from :
                    distribution ? block_of(distribution->destination) : BlockPos{};
                if (!distribution || loot_result || !may_feed || event.pos != target || !placement->result.value(true) ||
                    event.a != placement->result.changed || event.b > 4096 ||
                    (slots ? event.b != 1 || event.a != slots->targets.size() * slots->count.value_or(1) :
                             event.a > event.b * std::max<std::size_t>(1, distribution->recipients.size())) ||
                    (!event.a && event.c) || (event.a == 1 && event.c != placement->result.single.count) ||
                    event.c < (slots ? slots->targets.size() : event.a) ||
                    event.c > (slots ? slots->targets.size() : event.a) * max_stack_size)
                    throw std::logic_error("inconsistent frozen loot distribution");
                loot_result = true;
            }
            if (event.kind == TraceKind::placement_result) {
                if (!placement || !verdict || event.pos != place->from || event.a != last ||
                    event.b != placement->result.changed || event.c != std::to_underlying(placement->result.status) ||
                    (!may_feed && (event.b || placement->result.assigned())))
                    throw std::logic_error("inconsistent frozen placement result");
                ended = true;
            } else if (placement && index != start && !may_feed)
                throw std::logic_error("unexpected frozen placement side effect");
            if (event.kind == TraceKind::level_event && event.a == 2009) {
                if (event.b || event.c || index + 1 == receipt.events.size())
                    throw std::logic_error("invalid drying effect");
                const auto& sound = receipt.events[index + 1];
                if (sound.kind != TraceKind::sponge_sound || sound.key.root != root ||
                    sound.pos != event.pos || sound.a != 1)
                    throw std::logic_error("unpaired drying effect");
            }
            // A survival placement debits the hand before it makes any
            // sound. That debit only ends eligibility for animal feeding.
            const bool applied = verdict && receipt.events[start].kind == TraceKind::command_applied;
            if (event.kind == TraceKind::trial_omen || event.kind == TraceKind::trial_event)
                throw std::logic_error("trial clock inside a frozen command");
            if (event.kind == TraceKind::trial_sound && (!applied || !hand || !hand->vault_key_only ||
                event.pos != hand->pos || !contracts::trial_event::sound(event)))
                throw std::logic_error("foreign frozen vault sound");
            if (event.kind == TraceKind::brush_shatter ||
                ((event.kind == TraceKind::brush_stroke || event.kind == TraceKind::brush_complete) &&
                 (!applied || !hand || !hand->brush_only || event.pos != hand->pos)))
                throw std::logic_error("foreign frozen brush action");
            if (event.kind == TraceKind::brush_update) {
                const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.a));
                if (!applied || bundle_.rules->id != portal_rules || !state || !gameplay::brushable(*state) ||
                    event.a > UINT32_MAX || event.b || event.c || !gameplay::in_world(bundle_.shape(command.dimension), event.pos) ||
                    (!placement && (!hand || !hand->brush_only || event.pos != hand->pos)))
                    throw std::logic_error("foreign frozen excavation update");
                const CommittedPrefix::Cell key{command.dimension, event.pos};
                if (const auto prior = blocks.find(key); prior != blocks.end() && prior->second.state != *state)
                    throw std::logic_error("frozen excavation changed without a block write");
                excavations.insert_or_assign(key, *state);
                blocks.insert_or_assign(key, runtime::ChangeFeed::Block{command.dimension, event.pos, *state});
            }
            if (event.kind == TraceKind::editor_answer) {
                if (!applied || !desk || event.pos != desk->pos || PlayerKey{event.b, event.c} != desk->player ||
                    !event.a || event.a > std::to_underlying(editor::Answer::scan_failure))
                    throw std::logic_error("foreign answer of a frozen structure block");
                notices.emplace_back(std::in_place_type<BlockUseNotice>, last, true, event);
            }
            if (event.kind == TraceKind::editor_update) {
                const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.a));
                if (!applied || (!desk && !placement && !data_write) || !state || event.a > UINT32_MAX ||
                    gameplay::editor_cell::kind(*state) == gameplay::editor_cell::Kind::none ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos))
                    throw std::logic_error("foreign frozen edit of a structure block");
                const CommittedPrefix::Cell key{command.dimension, event.pos};
                if (const auto prior = blocks.find(key); prior != blocks.end() && prior->second.state != *state)
                    throw std::logic_error("frozen structure block changed without a block write");
                editors.insert_or_assign(key, *state);
                blocks.insert_or_assign(key, runtime::ChangeFeed::Block{command.dimension, event.pos, *state});
            }
            if (event.kind == TraceKind::trial_update) {
                const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.a));
                if (!applied || bundle_.rules->id != portal_rules || !state || !gameplay::trial_cell::block(*state) ||
                    event.a > UINT32_MAX || event.b || event.c || !gameplay::in_world(bundle_.shape(command.dimension), event.pos) ||
                    (!data_write && !placement && (!hand || !hand->trial_egg_only || event.pos != hand->pos)))
                    throw std::logic_error("foreign frozen trial update");
                const CommittedPrefix::Cell key{command.dimension, event.pos};
                if (const auto prior = blocks.find(key); prior != blocks.end() && prior->second.state != *state)
                    throw std::logic_error("frozen trial state changed without a block write");
                trials.insert_or_assign(key, *state);
                blocks.insert_or_assign(key, runtime::ChangeFeed::Block{command.dimension, event.pos, *state});
            }
            if (event.kind == TraceKind::sign_action || event.kind == TraceKind::sign_open ||
                event.kind == TraceKind::sign_text) {
                const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.a));
                if (!applied || (!edit && (!hand || (!hand->sign_only && !hand->place_sign_only))) ||
                    !state || !gameplay::is_sign(*state) || !gameplay::in_world(bundle_.shape(command.dimension), event.pos))
                    throw std::logic_error("foreign frozen sign event");
                const CommittedPrefix::Cell cell{command.dimension, event.pos};
                const auto found = blocks.find(cell);
                if (found != blocks.end() && found->second.state != *state)
                    throw std::logic_error("changed frozen sign block");
                if (event.kind == TraceKind::sign_text) {
                    blocks.try_emplace(cell, runtime::ChangeFeed::Block{command.dimension, event.pos, *state});
                } else {
                    if (event.kind == TraceKind::sign_action) static_cast<void>(wire_.sign_action(event, 0));
                    notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
                }
            }
            if (event.kind == TraceKind::scaffold_place) {
                if (!applied || !hand || !hand->scaffold_only || PlayerKey{event.b, event.c} != hand->player ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos) ||
                    (index + 1 < receipt.events.size() && receipt.events[index + 1].key.root == root))
                    throw std::logic_error("foreign frozen scaffolding placement");
                static_cast<void>(wire_.scaffold_sound(event, 0));
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
            }
            if (event.kind == TraceKind::campfire_sound) {
                if (!applied || !gameplay::in_world(bundle_.shape(command.dimension), event.pos))
                    throw std::logic_error("invalid frozen campfire sound");
                static_cast<void>(wire_.campfire_sound(event, 0));
                if (event.a) {
                    if (!hand || !hand->place_campfire_only || event.pos != hand->pos.relative(hand->face) ||
                        PlayerKey{event.b, event.c} != hand->player || !campfires.contains({event.dimension, event.pos}) ||
                        (index + 1 < receipt.events.size() && receipt.events[index + 1].key.root == root))
                        throw std::logic_error("foreign frozen campfire placement");
                } else {
                    if (!bucket || index + 1 == receipt.events.size()) throw std::logic_error("missing dousing change");
                    const auto& edit = receipt.events[index + 1];
                    const auto prev = gameplay::BlockState::decode(static_cast<std::uint32_t>(edit.a));
                    const auto next = gameplay::BlockState::decode(static_cast<std::uint32_t>(edit.b));
                    if (edit.key.root != root || edit.kind != TraceKind::block_changed || edit.pos != event.pos ||
                        !prev || !next || !gameplay::is_campfire(*prev) || !gameplay::same_block(*prev, *next))
                        throw std::logic_error("invalid dousing change");
                }
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
            }
            if (event.kind == TraceKind::campfire_slot) {
                const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.c));
                const bool placed = hand && hand->place_campfire_only;
                if (!applied || !hand || (!placed && !hand->cook_only) || event.a >= 4 || !event.b ||
                    event.pos != (placed ? hand->pos.relative(hand->face) : hand->pos) ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos) ||
                    event.c > UINT32_MAX || !state || !gameplay::is_campfire(*state))
                    throw std::logic_error("invalid frozen campfire slot");
                const CommittedPrefix::Cell key{event.dimension, event.pos};
                if (auto prior = blocks.find(key); prior != blocks.end() && prior->second.state != *state)
                    throw std::logic_error("stale frozen campfire");
                blocks.insert_or_assign(key, runtime::ChangeFeed::Block{event.dimension, event.pos, *state});
                auto& change = campfires[key];
                auto& food = change.food[event.a];
                // An item's container can have gaps. A later hand insertion
                // still has to take the first available position.
                if (food || (placed && !change.empty_start) || (!placed && change.empty_start && event.a && !change.food[event.a - 1]))
                    throw std::logic_error("duplicate or skipped frozen campfire slot");
                change.carried[event.a] = placed;
                food = event.b;
            }
            if (event.kind == TraceKind::bell_swing)
                throw std::logic_error("premature frozen bell action");
            if (event.kind == TraceKind::ghast_hydration) {
                if (!applied || !hand || bundle_.protocol != 772 || hand->place_item != gameplay::items::dried_ghast ||
                    placed_plain || (event.a != 4 && event.a != 5) ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos) ||
                    event.pos != hand->pos.relative(hand->face) || PlayerKey{event.b, event.c} != hand->player)
                    throw std::logic_error("foreign frozen dried ghast placement");
                placed_plain = true;
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
            }
            if (event.kind == TraceKind::conduit_place) {
                if (!applied || !hand || hand->place_item != gameplay::items::conduit || placed_plain ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos) ||
                    event.pos != hand->pos.relative(hand->face) || PlayerKey{event.b, event.c} != hand->player)
                    throw std::logic_error("foreign frozen conduit placement");
                static_cast<void>(wire_.conduit_sound(event, 0));
                placed_plain = true;
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
            }
            if (event.kind == TraceKind::copper_bulb_sound) {
                if (!applied || (!interaction && !bucket && !placement) ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos))
                    throw std::logic_error("unexpected frozen copper bulb sound");
                static_cast<void>(wire_.bulb_sound(event, 0));
                if (event.a == 2) {
                    if (placed_plain || !hand || !hand->place_item || hand->place_item == gameplay::items::conduit ||
                        event.pos != hand->pos.relative(hand->face) ||
                        PlayerKey{event.b, event.c} != hand->player)
                        throw std::logic_error("foreign frozen copper bulb placement");
                    placed_plain = true;
                } else if (index + 1 == receipt.events.size() || !bulb_edge(event, receipt.events[index + 1]))
                    throw std::logic_error("invalid frozen copper bulb transition");
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
            }
            if (event.kind == TraceKind::bell_sound) {
                if (!applied || (!interaction && !bucket && !placement) ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos))
                    throw std::logic_error("unexpected frozen bell sound");
                static_cast<void>(wire_.bell_sound(event, 0));
                if (event.a) {
                    if (mounted_bell || !hand || !hand->mount_bell_only || event.pos != hand->pos.relative(hand->face) ||
                        PlayerKey{event.b, event.c} != hand->player)
                        throw std::logic_error("foreign frozen bell placement");
                    mounted_bell = true;
                } else if (!hand || !hand->ring_bell_only) {
                    // Power rings before writing the rising edge. One
                    // command can change the same block repeatedly.
                    if (index + 1 == receipt.events.size()) throw std::logic_error("missing bell edge");
                    const auto& edge = receipt.events[index + 1];
                    const auto from = gameplay::BlockState::decode(static_cast<std::uint32_t>(edge.a));
                    const auto to = gameplay::BlockState::decode(static_cast<std::uint32_t>(edge.b));
                    if (edge.key.root != root || edge.kind != TraceKind::block_changed || edge.pos != event.pos ||
                        !from || !to || !gameplay::bell::rising(*from, *to))
                        throw std::logic_error("invalid bell edge");
                }
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
            }
            if (event.kind == TraceKind::sponge_sound) {
                const auto seen = sponges.find(event.pos);
                if (!applied || seen == sponges.end() || placed_sponge ||
                    (event.a == 0 && !seen->second.wet) ||
                    (event.a == 1 && (!seen->second.dry || index == start ||
                                      receipt.events[index - 1].kind != TraceKind::level_event ||
                                      receipt.events[index - 1].a != 2009)))
                    throw std::logic_error("unmatched sponge cue");
                if (event.a >= 2) {
                    if (!hand || !hand->sponge_only || event.pos != hand->pos.relative(hand->face) ||
                        PlayerKey{event.b, event.c} != hand->player || event.a != seen->second.placement)
                        throw std::logic_error("foreign sponge placement");
                    placed_sponge = true;
                }
                // Validate the pitch and reserved fields before accepting any notice.
                static_cast<void>(wire_.sponge_sound(event, 0));
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
            }
            if (event.kind == TraceKind::tripwire_sound) {
                if (!verdict || receipt.events[start].kind != TraceKind::command_applied ||
                    (!placement && !bucket && !interaction) || !tripwire::valid(event) ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos))
                    throw std::logic_error("invalid frozen hook sound");
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
            }
            if (event.kind == TraceKind::decorated_pot_wobble ||
                (event.kind == TraceKind::decorated_pot_use && (!hand || !hand->decorated_pot_only)))
                throw std::logic_error("unexpected frozen decorated pot event");
            if (event.kind == TraceKind::jukebox_note)
                throw std::logic_error("frozen jukebox advanced its clock");
            if ((!hand || !hand->jukebox_only) && event.kind == TraceKind::jukebox_playback) {
                // Replacing a playing jukebox through the older operator
                // path stops it, with no entity for the cleared record.
                if (!placement || !may_feed || bundle_.protocol != 769 || event.a != 1011 || event.b || event.c ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos))
                    throw std::logic_error("foreign frozen jukebox event");
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
            }
            if (event.kind == TraceKind::sculk_spread || event.kind == TraceKind::sculk_charge)
                throw std::logic_error("frozen catalyst advanced");
            if (event.kind == TraceKind::catalyst_bloom) {
                // Several victims can charge the same catalyst while it
                // stays lit. Only the first bloom changes the block.
                if ((!turn && !step) || (pending_bloom && pending_bloom != event.pos) ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos))
                    throw std::logic_error("invalid frozen catalyst");
                static_cast<void>(wire_.catalyst_effect(event, 0));
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
                pending_bloom.reset();
            }
            if ((turn || step) && event.kind == TraceKind::block_changed && event.a <= UINT32_MAX && event.b <= UINT32_MAX) {
                const auto prev = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.a));
                const auto next = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.b));
                if (prev && next && gameplay::catalyst::block(*prev) && gameplay::catalyst::block(*next)) {
                    auto props = gameplay::registry::properties(prev->registry_state());
                    bool changed = false;
                    for (auto& [key, value] : props) if (key == "bloom" && value == "false") {
                        value = "true";
                        changed = true;
                    }
                    const auto id = gameplay::registry::block_of(prev->registry_state()).value();
                    if (pending_bloom || !changed || event.c || !gameplay::in_world(bundle_.shape(command.dimension), event.pos) ||
                        gameplay::registry::state_of(id, props) != next->registry_state())
                        throw std::logic_error("invalid frozen catalyst state");
                    const CommittedPrefix::Cell key{command.dimension, event.pos};
                    blocks.insert_or_assign(key, runtime::ChangeFeed::Block{command.dimension, event.pos, *next});
                    pending_bloom = event.pos;
                }
                if (turn && prev && next && gameplay::vibration::shrieker(*prev) && gameplay::vibration::shrieker(*next)) {
                    auto props = gameplay::registry::properties(prev->registry_state());
                    bool changed = false;
                    for (auto& [key, value] : props) if (key == "shrieking" && value == "false") {
                        value = "true";
                        changed = true;
                    }
                    const auto id = gameplay::registry::block_of(prev->registry_state()).value();
                    if (pending_shriek || shriek_sent || !changed || event.c ||
                        !gameplay::in_world(bundle_.shape(command.dimension), event.pos) ||
                        gameplay::registry::state_of(id, props) != next->registry_state())
                        throw std::logic_error("invalid frozen shrieker state");
                    const CommittedPrefix::Cell key{command.dimension, event.pos};
                    blocks.insert_or_assign(key, runtime::ChangeFeed::Block{command.dimension, event.pos, *next});
                    pending_shriek = event.pos;
                }
            }
            if (event.kind == TraceKind::level_event && event.a == 3007) {
                if (!turn || event.b || event.c || pending_shriek != event.pos)
                    throw std::logic_error("unpaired frozen shriek");
                notices.emplace_back(std::in_place_type<BlockUseNotice>, 0, true, event);
                pending_shriek.reset();
                shriek_sent = true;
            }
            if ((placement || bucket || interaction || programmer || desk) && event.kind == TraceKind::block_changed) {
                if ((programmer || desk) && !applied) throw std::logic_error("rejected frozen command block update");
                if ((placement && !may_feed) || event.b > UINT32_MAX || event.a > UINT32_MAX ||
                    !gameplay::in_world(bundle_.shape(command.dimension), event.pos))
                    throw std::logic_error("invalid frozen block change");
                const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.b));
                if (!state || *state == gameplay::BlockState::unloaded_sentinel())
                    throw std::logic_error("invalid frozen block state");
                const auto type = state->is(gameplay::BlockType::other)
                    ? gameplay::registry::block_of(state->registry_state()) : std::nullopt;
                const auto name = type ? gameplay::registry::game_name(*type) : std::string_view{};
                if (name == "sponge" || name == "wet_sponge") {
                    auto& track = sponges[event.pos];
                    if (name == "sponge") track.dry = true;
                    else track.wet = true;
                    track.placement = name == "sponge" ? 2 : 3;
                } else if (auto it = sponges.find(event.pos); it != sponges.end()) it->second.placement = 0;
                const CommittedPrefix::Cell key{command.dimension, event.pos};
                blocks.insert_or_assign(key, runtime::ChangeFeed::Block{command.dimension, event.pos, *state});
                if (bundle_.rules->id == portal_rules && gameplay::trial_cell::block(*state))
                    trials.insert_or_assign(key, *state);
                else trials.erase(key);
                if (bundle_.rules->id == portal_rules && gameplay::brushable(*state))
                    excavations.insert_or_assign(key, *state);
                else excavations.erase(key);
                if (bundle_.rules->id == portal_rules && gameplay::editor_cell::kind(*state) != gameplay::editor_cell::Kind::none)
                    editors.insert_or_assign(key, *state);
                else editors.erase(key);
                if (bundle_.rules->id == portal_rules && name == "conduit") {
                    const auto previous = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.a));
                    if (!previous || event.a > UINT32_MAX || event.b > UINT32_MAX)
                        throw std::logic_error("invalid frozen conduit write");
                    conduits[key] |= !gameplay::conduit::block(*previous);
                } else if (!conduits.empty()) conduits.erase(key);
                cages.erase(key);
                signs.block(key, gameplay::BlockState::decode(static_cast<std::uint32_t>(event.a))
                                     .value_or(gameplay::blocks::air()), *state);
                if (gameplay::is_campfire(*state)) {
                    const auto prev = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.a));
                    if (!prev || !gameplay::same_block(*prev, *state))
                        campfires[key] = {.empty_start = true};
                    else if (receipt.campfires.contains(key)) campfires.try_emplace(key);
                } else campfires.erase(key);
            }
            if (!bow && (event.kind == TraceKind::crossbow_loaded || event.kind == TraceKind::crossbow_shot_sound ||
                         (event.kind == TraceKind::player_bow_broken && (!mount || mount->action != PlayerMount::Action::boost))))
                throw std::logic_error("foreign frozen crossbow effect");
            if (!spear && (event.kind == TraceKind::trident_throw_sound || event.kind == TraceKind::trident_spin_sound ||
                           (event.kind == TraceKind::entity_spawned &&
                            event.c == std::to_underlying(gameplay::EntityKind::trident))))
                throw std::logic_error("foreign frozen trident effect");
            if (!rod && (event.kind == TraceKind::fishing_cast || event.kind == TraceKind::fishing_reel ||
                        event.kind == TraceKind::fishing_pull || event.kind == TraceKind::fishing_pull_entity ||
                        event.kind == TraceKind::fishing_impulse || event.kind == TraceKind::fishing_bite ||
                        event.kind == TraceKind::fishing_splash || event.kind == TraceKind::fishing_particles ||
                        (event.kind == TraceKind::entity_spawned &&
                         event.c == std::to_underlying(gameplay::EntityKind::fishing_bobber))))
                throw std::logic_error("foreign frozen fishing action");
            if (!mobile && ((event.kind >= TraceKind::mount_board && event.kind <= TraceKind::pig_boost) ||
                            (event.kind >= TraceKind::donkey_chest && event.kind <= TraceKind::pack_chest) ||
                            event.kind == TraceKind::armor_shear ||
                            event.kind == TraceKind::strider_saddle || event.kind == TraceKind::strider_eat ||
                            (event.kind >= TraceKind::ghast_harness && event.kind <= TraceKind::goggles_up) ||
                            (event.kind >= TraceKind::wild_eat && event.kind <= TraceKind::wolf_repair) ||
                            event.kind == TraceKind::ghastling_feed || event.kind == TraceKind::strider_boost)) {
                if (bundle_.rules->id != portal_rules || !applied || !event.a ||
                    event.kind == TraceKind::pig_boost || event.kind == TraceKind::strider_boost ||
                    (event.kind != TraceKind::mount_leave && event.kind != TraceKind::goggles_up &&
                     (!touch || touch->target.value != event.a)))
                    throw std::logic_error("foreign frozen mount action");
                if (event.kind <= TraceKind::mount_equipment || event.kind == TraceKind::pack_chest) {
                    auto& check = carts[{command.dimension, {event.a}}];
                    check.mount = true;
                    if (event.kind == TraceKind::pack_chest) {
                        if (!event.b || event.b > 5 || event.c || check.pack_width)
                            throw std::logic_error("invalid frozen pack attachment");
                        check.pack_width = static_cast<unsigned>(event.b);
                    } else if (event.kind == TraceKind::mount_equipment) {
                        if (event.b > 1 || event.c >> 48) throw std::logic_error("invalid frozen mount slot");
                        check.slots[event.b] = event.c;
                    } else {
                        const PlayerKey rider{event.b, event.c};
                        if (rider == PlayerKey{} || (rider != owner && (event.kind != TraceKind::mount_leave || !step)))
                            throw std::logic_error("invalid frozen rider");
                        if (event.kind != TraceKind::mount_open)
                            check.aboard[rider] = event.kind == TraceKind::mount_board;
                    }
                    if (check.pos && *check.pos != event.pos) throw std::logic_error("inconsistent frozen mount location");
                    check.pos = event.pos;
                }
                if (event.kind == TraceKind::mount_equipment && event.b <= 1 && !event.c) unfastened = true;
                if (!unfastened) notices.emplace_back(MenuNotice{0, owner, {}, false, {event}});
            }
            if (!mobile && (event.kind == TraceKind::boat_leave || event.kind == TraceKind::boat_release)) {
                if (!event.a || (event.kind == TraceKind::boat_leave && PlayerKey{event.b, event.c} != owner))
                    throw std::logic_error("foreign frozen passenger release");
                auto& update = carts[{command.dimension, {event.a}}];
                if (update.vehicle && *update.vehicle != gameplay::EntityKind::boat &&
                    *update.vehicle != gameplay::EntityKind::minecart)
                    throw std::logic_error("invalid frozen passenger carrier");
                if (event.kind == TraceKind::boat_leave) update.aboard[owner] = false;
            }
            if ((!mobile && (event.kind == TraceKind::boat_slot_changed || event.kind == TraceKind::cart_slot_changed ||
                             event.kind == TraceKind::cart_struck ||
                             event.kind == TraceKind::cart_primed ||
                             (event.kind == TraceKind::entity_spawned &&
                              (event.c == std::to_underlying(gameplay::EntityKind::minecart) ||
                               event.c == std::to_underlying(gameplay::EntityKind::boat))))) ||
                (!boat && (event.kind == TraceKind::boat_board || event.kind == TraceKind::boat_struck)) ||
                event.kind == TraceKind::boat_damaged || event.kind == TraceKind::boat_pickup ||
                event.kind == TraceKind::boat_paddle_land || event.kind == TraceKind::boat_paddle_water ||
                event.kind == TraceKind::cart_spawner_reset || event.kind == TraceKind::cart_damaged ||
                event.kind == TraceKind::cart_blast_source || event.kind == TraceKind::player_cart_blast_source)
                throw std::logic_error("foreign frozen minecart event");
            if (!ignite && (event.kind == TraceKind::creeper_igniter || event.kind == TraceKind::creeper_fuse))
                throw std::logic_error("foreign frozen creeper interaction");
            if (!glide && event.kind == TraceKind::player_glide)
                throw std::logic_error("foreign frozen gliding action");
            if ((!hand || interaction) && !boost && !bow && event.kind == TraceKind::entity_spawned &&
                event.c == std::to_underlying(gameplay::EntityKind::firework_rocket))
                throw std::logic_error("foreign frozen firework");
            if (!drop && !counter && !mobile && event.kind == TraceKind::bundle_use)
                throw std::logic_error("foreign frozen bundle action");
            if (event.kind == TraceKind::axolotl_captured || event.kind == TraceKind::tadpole_captured ||
                event.kind == TraceKind::fish_captured || event.kind == TraceKind::fish_released ||
                (event.kind == TraceKind::entity_spawned && event.c <= UINT8_MAX &&
                 gameplay::fish_species(static_cast<gameplay::EntityKind>(event.c)) != FishSpecies::none))
                fish_event = true;
            if (event.kind == TraceKind::animal_love_started) {
                const auto* use = contracts::get_if<PlayerUseAnimal>(&command.body);
                if (!may_feed || !use || !event.a || use->target.value != event.a || event.b || event.c)
                    throw std::logic_error("invalid frozen animal feedback");
                notices.emplace_back(std::in_place_type<AnimalNotice>, use->target);
                may_feed = false;
            }
            if (event.kind == TraceKind::sheep_dyed) {
                const auto* use = contracts::get_if<PlayerUseAnimal>(&command.body);
                if (!may_feed || !use || use->target.value != event.a || owner != PlayerKey{event.b, event.c} ||
                    bundle_.rules->id != portal_rules)
                    throw std::logic_error("invalid frozen dye action");
                read_dye(std::span{receipt.events}.subspan(index), dyes, prefix_ ? &prefix_->snapshot.colors : nullptr);
                notices.emplace_back(std::in_place_type<AnimalNotice>, use->target, owner);
                may_feed = false;
            }
            if (event.kind == TraceKind::sheep_wool_changed &&
                (!index || receipt.events[index - 1].kind != TraceKind::sheep_dyed))
                throw std::logic_error("orphan frozen sheep color");
            if (event.kind == TraceKind::merchant_closed) {
                if (release_trade || !event.c || owner != PlayerKey{event.a, event.b} ||
                    (!counter && !turn && !contracts::holds_alternative<PlayerMove>(command.body)))
                    throw std::logic_error("unexpected frozen trade refund");
                release_trade = true;
            }
            if (event.kind == TraceKind::player_slot_changed && event.c >> 48 <= player_slots) {
                const PlayerKey holder{event.a, event.b};
                if (distribution) {
                    if (!may_feed || loot_result || distribution->mode != LootGrant::Mode::give ||
                        std::ranges::find(distribution->recipients, holder) == distribution->recipients.end() ||
                        event.c >> 48 < 9 || event.c >> 48 > offhand_slot)
                        throw std::logic_error("foreign frozen loot recipient");
                } else may_feed = false;
                if (!distribution && owner != holder) {
                    if (!step || (other && *other != holder)) throw std::logic_error("foreign frozen slot");
                    other = holder;
                }
                const auto slot = static_cast<std::uint8_t>(event.c >> 48);
                touched[{holder, slot}] = event.c & ((std::uint64_t{1} << 48) - 1);
            }
        }
        if (pending_shriek || pending_bloom || !verdict) throw std::logic_error("incomplete frozen command");
        if (placement) {
            if (!ended || index - start < 2 || (receipt.events[start].kind != TraceKind::command_applied &&
                                              receipt.events[start].kind != TraceKind::command_rejected))
                throw std::logic_error("incomplete frozen placement verdict");
            if (distribution && loot_result != bool(placement->result.value(true)))
                throw std::logic_error("missing frozen loot result");
            if (place->spawner && placement->result.changed) {
                const auto state = gameplay::BlockState::decode(place->state);
                if (!state || !gameplay::is_passive_spawner(*state))
                    throw std::logic_error("unexpected frozen spawner");
                const CommittedPrefix::Cell key{command.dimension, place->from};
                blocks.insert_or_assign(key, runtime::ChangeFeed::Block{command.dimension, place->from, *state});
                cages.insert_or_assign(key, *place->spawner);
            }
        }
        if (ignite) {
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            if (group.front().kind == TraceKind::command_rejected) {
                if (group.size() != 1) throw std::logic_error("invalid frozen ignition rejection");
            } else {
                if ((group.size() != 3 && group.size() != 4) || group.front().kind != TraceKind::command_applied ||
                    !creeper_event::ignition(group[1], group[2]) || group[1].a != ignite->target.value ||
                    PlayerKey{group[1].b, group[1].c} != owner ||
                    bool(group[2].b & creeper_event::offhand) != bool(ignite->hand))
                    throw std::logic_error("invalid frozen ignition");
                if (group.size() == 4) {
                    const auto& debit = group.back();
                    const auto slot = debit.c >> 48;
                    if (debit.kind != TraceKind::player_slot_changed || PlayerKey{debit.a, debit.b} != owner ||
                        (ignite->hand ? slot != offhand_slot : slot < hotbar_first || slot >= offhand_slot))
                        throw std::logic_error("invalid frozen ignition slot");
                } else if (group[2].b & creeper_event::broken) {
                    throw std::logic_error("missing frozen ignition break");
                }
                notices.emplace_back(std::in_place_type<IgniteNotice>, owner, group[2]);
            }
        }
        if (grant) {
            if (index != start + 1 || receipt.events[start].kind != TraceKind::command_applied)
                throw std::logic_error("invalid frozen recipe verdict");
            if (grant->journal) journals.insert_or_assign(owner, *grant->journal);
            if (!grant->recipes.empty()) {
                auto& indices = grants[owner];
                indices.insert(indices.end(), grant->recipes.begin(), grant->recipes.end());
            }
        }
        if (stat) {
            // The death screen advances only statistics. There is no second
            // health/death notification or living turn for this snapshot.
            const auto image = receipt.frozen_players.find(owner);
            if (index - start != 1 || may_feed != (image != receipt.frozen_players.end()))
                throw std::logic_error("inconsistent frozen death screen");
            if (may_feed) {
                const auto& inv = image->second;
                if (inv.player != owner || !inv.avatar || inv.avatar->dimension != command.dimension ||
                    !inv.avatar->living.dead) throw std::logic_error("foreign frozen death screen");
                ++updated;
            }
        }
        if (turn) {
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            const auto* image = [&]() -> const gameplay::PlayerInventory* {
                const auto it = receipt.frozen_players.find(owner);
                return it == receipt.frozen_players.end() ? nullptr : &it->second;
            }();
            const auto fail = [] { throw std::logic_error("invalid frozen player receipt"); };
            const auto& verdict_event = group.back();
            if (verdict_event.kind == TraceKind::command_rejected) {
                if (group.size() != 1 || image) fail();
            } else {
                if (verdict_event.kind != TraceKind::command_applied || !image || image->player != owner ||
                    !image->avatar || image->avatar->dimension != command.dimension || fish_event) fail();
                const auto& state = *image->avatar;
                if (!std::isfinite(state.living.health) || state.living.health < 0 ||
                    !std::isfinite(state.living.absorption) || state.living.absorption < 0 ||
                    state.food < 0 || state.food > 20 || !std::isfinite(state.saturation) || state.saturation < 0)
                    fail();
                ++updated;
                avatar_roots.insert(root);
                auto& notice = std::get<FrozenAvatarNotice>(notices.emplace_back(
                    std::in_place_type<FrozenAvatarNotice>, owner, *image, std::vector<TraceRecord>{group.begin(), group.end()},
                    std::vector<gameplay::Entity>{}, std::vector<gameplay::food::Protection>{}));
                for (const auto& e : group) {
                    if (e.kind == TraceKind::death_protection) {
                        const auto protection = receipt.frozen_protections.find(e.key);
                        if (protection == receipt.frozen_protections.end()) fail();
                        notice.protections.push_back(protection->second);
                        ++rescues;
                    } else if (e.kind == TraceKind::entity_spawned) {
                        if (frozen_drops == receipt.frozen_drops.size()) fail();
                        const auto& item = receipt.frozen_drops[frozen_drops++];
                        const EntityView::Target target{command.dimension, item.id};
                        if (!e.a || e.a != item.id.value || e.b != gameplay::entity_payload(item) ||
                            e.c != std::to_underlying(item.kind) || block_of(item.position) != e.pos ||
                            (item.kind != gameplay::EntityKind::item && item.kind != gameplay::EntityKind::experience_orb &&
                             item.kind != gameplay::EntityKind::parrot) || // From a shoulder.
                            (prefix_ && prefix_->snapshot.spawned.contains(target)) || !spawned.emplace(target, item).second)
                            fail();
                        notice.drops.push_back(item);
                    }
                }
            }
        }
        if (bucket || fish_event)
            check_fish(command, std::span{receipt.events}.subspan(start, index - start),
                       bucket_spawns, fish, spawned, notices);
        if (drop) {
            const auto events = std::span{receipt.events}.subspan(start, index - start);
            if (events.front().kind == TraceKind::command_rejected) {
                if (events.size() != 1) throw std::logic_error("malformed frozen bundle rejection");
            } else {
                if (count >= receipt.bundle_drops.size()) throw std::logic_error("missing frozen bundle appearance");
                const auto& entity = receipt.bundle_drops[count++];
                check_drop(*drop, events, entity);
                const EntityView::Target target{command.dimension, entity.id};
                if ((prefix_ && prefix_->snapshot.spawned.contains(target)) || !spawned.emplace(target, entity).second)
                    throw std::logic_error("duplicate frozen bundle entity");
                notices.emplace_back(std::in_place_type<BundleNotice>, events[1], target);
            }
        }
        if (glide) {
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            const auto& cue = group.front();
            if (cue.kind == TraceKind::command_rejected) {
                if (group.size() != 1) throw std::logic_error("malformed frozen glide rejection");
            } else {
                if (group.size() != 2 || cue.kind != TraceKind::player_glide || cue.c > 1 ||
                    PlayerKey{cue.a, cue.b} != owner || group.back().kind != TraceKind::command_applied ||
                    cue.key.seq + 1 != group.back().key.seq)
                    throw std::logic_error("invalid frozen glide receipt");
                notices.emplace_back(std::in_place_type<GlideNotice>, owner, command.dimension, cue.c != 0);
            }
        }
        if (programmer) {
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            const bool accepted = group.front().kind == TraceKind::command_applied;
            if (!accepted && group.size() != 1) throw std::logic_error("rejected frozen command edit had effects");
            if (accepted && programmer->cart.value) {
                const EntityView::Target target{command.dimension, programmer->cart};
                auto& update = carts[target];
                if (group.size() != 1 || fish.captured.contains(target) ||
                    (prefix_ && prefix_->snapshot.captured.contains(target)) ||
                    (update.kind && *update.kind != gameplay::CartType::command))
                    throw std::logic_error("different command cart in frozen edit");
                update.kind = gameplay::CartType::command;
                update.edit.emplace(programmer->command, programmer->track);
            }
            for (const auto& event : group.subspan(1)) {
                if (event.kind != TraceKind::block_changed || event.pos != programmer->pos) continue;
                const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.b));
                if (!state || gameplay::command_cell::mode(*state) != programmer->mode)
                    throw std::logic_error("different command block mode in frozen edit");
            }
            notices.emplace_back(std::in_place_type<BlockUseNotice>, last, accepted);
            block_use_roots.insert(root);
        }
        if (desk) {
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            const bool accepted = group.front().kind == TraceKind::command_applied;
            if (!accepted && group.size() != 1) throw std::logic_error("rejected frozen structure block edit had effects");
            // The answer already carries the admission.
            if (!accepted || std::ranges::none_of(group, [](const auto& e) { return e.kind == TraceKind::editor_answer; }))
                notices.emplace_back(std::in_place_type<BlockUseNotice>, last, accepted);
            block_use_roots.insert(root);
        }
        if (edit || interaction) {
            auto& notice = std::get<BlockUseNotice>(
                notices.emplace_back(std::in_place_type<BlockUseNotice>, last));
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            if (edit || hand->sign_only) {
                signs.inspect(command, group);
                notice.accepted = group.front().kind == TraceKind::command_applied;
                notice.inserted = notice.accepted && !edit && group.size() >= 3;
            } else if (hand->place_sign_only) {
                check_surface_use(command, group, block_drops, spawned, notice);
                signs.inspect(command, group);
            } else if (hand->trial_egg_only || hand->vault_key_only) check_trial_use(command, group, notice);
            else if (hand->brush_only) check_brush(command, group, block_drops, spawned, notice);
            else if (hand->decorated_pot_only) check_pot_use(command, group, notice);
            else if (hand->tripwire_only || hand->sponge_only || hand->ring_bell_only || hand->mount_bell_only ||
                     hand->cook_only || hand->place_campfire_only || hand->scaffold_only || hand->place_item)
                check_surface_use(command, group, block_drops, spawned, notice);
            else if (hand->flower_pot_only) check_flower_pot(command, group, block_drops, spawned, notice);
            else check_jukebox(command, group, block_drops, spawned, notice);
            block_use_roots.insert(root);
        }
        if (counter || (release_trade && !turn)) {
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            trading.inspect(command, group, owner, bundle_, prefix_ ? &prefix_->snapshot : nullptr, spawned);
            notices.emplace_back(MenuNotice{last, owner, {}, false, {group.begin(),group.end()}});
            block_use_roots.insert(root);
        } else if (release_trade) {
            trading.buyers.insert(owner);
            trading.expected[owner] = {};
            for (std::size_t k = start; k < index; ++k)
                if (receipt.events[k].kind == TraceKind::merchant_closed)
                    notices.emplace_back(MenuNotice{0, owner, {}, false, {receipt.events[k]}});
        }
        if (leash_start) {
            // Boost validation still sees the unmodified launch and debit.
            // Its release writes a separate suffix of lead drops.
            const auto first = boost ? *leash_start : start;
            const auto group = std::span{receipt.events}.subspan(first, index - first);
            for (const auto& event : group) {
                if (event.kind != TraceKind::entity_spawned) continue;
                const EntityView::Target key{event.dimension, {event.a}};
                const auto it = receipt.lead_drops.find(key);
                if (it == receipt.lead_drops.end() || it->second.id.value != event.a ||
                    it->second.kind != gameplay::EntityKind::item || it->second.item().pickup_delay != 10 ||
                    it->second.item().stack != ItemStack{gameplay::items::lead, 1} ||
                    event.c != std::to_underlying(gameplay::EntityKind::item) ||
                    event.b != gameplay::entity_payload(it->second) ||
                    (prefix_ && prefix_->snapshot.spawned.contains(key)) || !spawned.emplace(key, it->second).second)
                    throw std::logic_error("inconsistent frozen lead drop");
            }
            if (!boost) block_use_roots.insert(root);
            notices.emplace_back(MenuNotice{boost ? 0 : last, owner, {}, false, {group.begin(), group.end()}});
        } else if (mobile || unfastened) {
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            const auto open = boat && boat->action == PlayerBoat::Action::open ? boat->target :
                              cart && !cart->attack && !cart->stoke ? cart->target : EntityId{};
            const bool strike = (boat && boat->action == PlayerBoat::Action::strike) || (cart && cart->attack);
            MenuNotice notice{last, owner, open, strike, {group.begin(), group.end()}};
            check_cart(command, notice, cart_births, carts, fish.captured, spawned);
            notices.emplace_back(std::move(notice));
            block_use_roots.insert(root);
        }
        if ((hand && !interaction && !hand->cart_only) || boost) {
            const auto events = std::span{receipt.events}.subspan(start, leash_start.value_or(index) - start);
            std::optional<EntityView::Target> target;
            if (events.front().kind == TraceKind::command_rejected) {
                if (events.size() != 1) throw std::logic_error("malformed frozen firework rejection");
            } else {
                if (rockets == receipt.hand_fireworks.size()) throw std::logic_error("missing frozen firework");
                const auto& entity = receipt.hand_fireworks[rockets++];
                if (boost) check_rocket(*boost, events, entity, bundle_);
                else check_rocket(*hand, events, entity, bundle_);
                target.emplace(command.dimension, entity.id);
                if ((prefix_ && prefix_->snapshot.spawned.contains(*target)) || !spawned.emplace(*target, entity).second)
                    throw std::logic_error("duplicate frozen firework");
            }
            const auto debit = boost && events.size() == 5 ? std::optional{boost->slot} : std::nullopt;
            notices.emplace_back(std::in_place_type<RocketNotice>, last, target, debit);
        }
        if (rod) {
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            check_rod(*rod, group, fishing, fish.captured, spawned);
            fishing_roots.insert(root);
            notices.emplace_back(std::in_place_type<RodNotice>, last, std::vector<TraceRecord>{group.begin(), group.end()});
        }
        if (bow) {
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            const bool ok = group.front().kind == TraceKind::command_applied;
            auto& notice = notices.emplace_back(std::in_place_type<CrossbowNotice>, last, ok);
            auto& effects = std::get<CrossbowNotice>(notice).effects;
            check_crossbow(*bow, group, effects, [&]() -> const gameplay::Entity& {
                if (shots == receipt.crossbow_projectiles.size()) throw std::logic_error("missing frozen projectile");
                const auto& entity = receipt.crossbow_projectiles[shots++];
                const EntityView::Target target{command.dimension, entity.id};
                if ((prefix_ && prefix_->snapshot.spawned.contains(target)) || !spawned.emplace(target, entity).second)
                    throw std::logic_error("duplicate frozen projectile");
                return entity;
            });
        }
        if (spear || step) {
            spin_actors.insert(owner);
            const auto spin = receipt.active_spins.find(owner);
            const auto turns = spin == receipt.active_spins.end() ? std::uint8_t{} : spin->second;
            auto& notice = std::get<TridentNotice>(
                notices.emplace_back(std::in_place_type<TridentNotice>, last, owner, turns, step != nullptr));
            const auto group = std::span{receipt.events}.subspan(start, index - start);
            if (spear) {
                check_trident(*spear, group, bundle_, notice, [&]() -> const gameplay::Entity& {
                    if (spears == receipt.thrown_tridents.size()) throw std::logic_error("missing frozen trident");
                    const auto& entity = receipt.thrown_tridents[spears++];
                    const EntityView::Target target{command.dimension, entity.id};
                    if ((prefix_ && prefix_->snapshot.spawned.contains(target)) || !spawned.emplace(target, entity).second)
                        throw std::logic_error("duplicate frozen trident");
                    return entity;
                });
            } else {
                check_spin(group, notice, other, spin_victims, contacts, [&](const TraceRecord& birth, Vec3 pos, Vec3 v) {
                    if (spin_drops == receipt.spin_drops.size()) throw std::logic_error("missing Riptide drop");
                    auto image = receipt.spin_drops[spin_drops++];
                    const EntityView::Target target{command.dimension, image.id};
                    if (!birth.a || birth.a != image.id.value || birth.b != gameplay::entity_payload(image) ||
                        birth.c != std::to_underlying(image.kind) ||
                        (image.kind != gameplay::EntityKind::item && image.kind != gameplay::EntityKind::experience_orb) ||
                        image.position != pos || block_of(pos) != birth.pos)
                        throw std::logic_error("invalid Riptide drop");
                    image.velocity = v;
                    if ((prefix_ && prefix_->snapshot.spawned.contains(target)) ||
                        !spawned.emplace(target, std::move(image)).second)
                        throw std::logic_error("duplicate Riptide drop");
                });
                if (!notice.impacts.empty()) spin_roots.insert(root);
            }
        }
        ++root;
    }
    for (auto& [owner, indices] : grants) {
        std::ranges::sort(indices);
        indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
        if (const auto it = receipt.frozen_players.find(owner); it != receipt.frozen_players.end() &&
            !std::ranges::includes(it->second.known_crafting, indices))
            throw std::logic_error("frozen player lacks granted recipes");
    }
    if (journals != receipt.journals) throw std::logic_error("inconsistent frozen journals");
    for (const auto& [owner, journal] : journals) {
        const auto it = receipt.frozen_players.find(owner);
        if (it != receipt.frozen_players.end() && it->second.knowledge != journal)
            throw std::logic_error("frozen player lacks journal");
    }
    if (grants != receipt.recipe_grants) throw std::logic_error("inconsistent frozen recipe grants");
    if (!fishing.empty()) throw std::logic_error("unused frozen fishing appearance");
    if (!bucket_spawns.empty()) throw std::logic_error("unused frozen bucket spawn");
    if (frozen_drops != receipt.frozen_drops.size() || rescues != receipt.frozen_protections.size() ||
        updated != receipt.frozen_players.size())
        throw std::logic_error("unused frozen player snapshot");
    if (spin_drops != receipt.spin_drops.size() || spin_victims.size() != receipt.spin_vitals.size())
        throw std::logic_error("incomplete Riptide receipt");
    for (const auto& [key, status] : receipt.spin_vitals)
        if (!spin_victims.contains(key) || !std::isfinite(status.health) || status.health < 0 ||
            !std::isfinite(status.absorption) || status.absorption < 0 || status.food < 0 || status.food > 20 ||
            !std::isfinite(status.saturation) || status.saturation < 0)
            throw std::logic_error("invalid Riptide vitals");
    for (const auto& [key, turns] : receipt.active_spins)
        if (!spin_actors.contains(key) || !turns || turns > 20)
            throw std::logic_error("foreign frozen spin state");
    if (spears != receipt.thrown_tridents.size() || !used || index != receipt.events.size() || count != receipt.bundle_drops.size() ||
        !block_drops.empty() || shots != receipt.crossbow_projectiles.size() || rockets != receipt.hand_fireworks.size() ||
        touched.size() != receipt.slots.size() ||
        score_index != receipt.scores.size() || bar_index != receipt.bossbars.size() ||
        storage_index != receipt.command_storage.size() || placement_index != receipt.placements.size())
        throw std::logic_error("incomplete frozen command receipt");
    const auto prior = prefix_ ? prefix_->scores.size() + prefix_->bossbars.size() +
                                 prefix_->storage.size() + prefix_->placements.size() : 0;
    if (!scores_ && !receipt.score_releases.empty()) throw std::logic_error("inactive holder removal");
    check_releases(receipt.score_releases, prior, score_index + bar_index + storage_index + placement_index);
    auto it = touched.begin();
    for (const auto& slot : receipt.slots) {
        if (it->first != SlotKey{slot.player, slot.slot} || it->second != pack_stack(slot.value))
            throw std::logic_error("inconsistent frozen inventory slot");
        ++it;
    }

    if (!cart_births.empty()) throw std::logic_error("unused frozen minecart birth");
    check_carts(receipt, carts);
    trading.verify(receipt, bundle_);
    signs.verify(receipt);
    if (excavations.size() != receipt.excavations.size()) throw std::logic_error("missing frozen excavation");
    for (const auto& [cell, state] : excavations) {
        const auto image = receipt.excavations.find(cell);
        if (image == receipt.excavations.end() || !gameplay::brushable(state) || !image->second ||
            !image->second->valid(bundle_.protocol)) throw std::logic_error("inconsistent frozen excavation");
    }
    if (editors.size() != receipt.editors.size()) throw std::logic_error("missing frozen structure block");
    for (const auto& [cell, state] : editors) {
        const auto image = receipt.editors.find(cell);
        if (image == receipt.editors.end() || !gameplay::editor_cell::matches(state, image->second) || !image->second.valid())
            throw std::logic_error("inconsistent frozen structure block");
    }
    if (trials.size() != receipt.trials.size()) throw std::logic_error("missing frozen trial device");
    for (const auto& [cell, state] : trials) {
        const auto image = receipt.trials.find(cell);
        if (image == receipt.trials.end() || !gameplay::trial_cell::matches(state, image->second) ||
            !image->second.valid(bundle_.protocol))
            throw std::logic_error("inconsistent frozen trial device");
    }
    // No animation, correction or inventory update may escape until
    // every inserted item agrees with the final four-slot projection.
    if (receipt.conduits.size() != conduits.size())
        throw std::logic_error("missing frozen conduit");
    for (const auto& [cell, created] : conduits) {
        const auto image = receipt.conduits.find(cell);
        if (image == receipt.conduits.end() || (created && image->second))
            throw std::logic_error("inconsistent frozen conduit");
        if (!created && prefix_) {
            const auto sent = prefix_->conduits.find(cell);
            if (sent != prefix_->conduits.end() && sent->second != image->second)
                throw std::logic_error("unexpected frozen conduit target change");
        }
    }
    for (const auto& [cell, group] : campfires) {
        if (!receipt.campfires.contains(cell)) throw std::logic_error("missing frozen campfire inventory");
        const auto& slots = receipt.campfires.at(cell);
        if (slots.size() != 4) throw std::logic_error("invalid campfire slot count");
        bool gap = false;
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const auto& slot = slots[i];
            if (gap && group.food[i] && !group.carried[i]) throw std::logic_error("skipped empty campfire slot");
            gap |= slot.empty();
            if ((group.food[i] && pack_stack(slot) != group.food[i]) ||
                (group.empty_start && !group.food[i] && !slot.empty()) ||
                (!slot.components.empty() && slot.components.protocol() != bundle_.protocol) ||
                (slot.empty() ? slot != ItemStack{} : !gameplay::items::valid(slot.item) ||
                    slot.count > gameplay::items::max_stack(slot) || !gameplay::items::valid_damage(slot)))
                throw std::logic_error("inconsistent frozen campfire inventory");
        }
    }
    for (const auto& [cell, slots] : receipt.campfires) {
        const auto found = blocks.find(cell);
        if (found == blocks.end() || !gameplay::is_campfire(found->second.state) || slots.size() != 4)
            throw std::logic_error("foreign frozen campfire inventory");
    }
    for (const auto& [target, image] : receipt.leashes)
        if (!image.leash_body() || image.id != target.second) throw std::logic_error("invalid frozen leash image");
    return {std::move(notices), std::move(spawned), std::move(fish.captured), std::move(spin_roots), std::move(fish.roots),
            std::move(fishing_roots), std::move(block_use_roots), std::move(avatar_roots), std::move(blocks), std::move(cages),
            std::move(contacts), std::move(dyes)};
}

// The state after a group whose records could not be checked, without any
// of its effects. The roots count as delivered, so the thaw is silent too.
Sessions::PrefixImages Sessions::bare_prefix(const runtime::CommandPrefix& receipt) const {
    PrefixImages images;
    images.whole = false;
    std::map<EntityId, const gameplay::Entity*> bodies;
    for (const auto* group : {&receipt.bundle_drops, &receipt.crossbow_projectiles, &receipt.hand_fireworks,
                              &receipt.block_use_drops, &receipt.thrown_tridents, &receipt.spin_drops,
                              &receipt.fish_bucket_spawns, &receipt.frozen_drops, &receipt.fishing_entities,
                              &receipt.trade_births, &receipt.cart_births})
        for (const auto& body : *group) bodies.emplace(body.id, &body);
    for (const auto& [target, body] : receipt.lead_drops) bodies.emplace(target.second, &body);
    for (const auto& e : receipt.events) {
        images.avatar_roots.insert(e.key.root);
        const EntityView::Target target{e.dimension, {e.a}};
        if (e.kind == TraceKind::entity_spawned) {
            if (const auto body = bodies.find(target.second); body != bodies.end()) images.spawned.emplace(target, *body->second);
        } else if (e.kind == TraceKind::entity_removed) {
            images.spawned.erase(target);
            images.captured.insert(target);
        } else if (e.kind == TraceKind::block_changed && e.b <= UINT32_MAX) {
            const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.b));
            if (state && *state != gameplay::BlockState::unloaded_sentinel())
                images.blocks.insert_or_assign({e.dimension, e.pos}, runtime::ChangeFeed::Block{e.dimension, e.pos, *state});
        } else if (e.kind == TraceKind::sign_text || e.kind == TraceKind::brush_update ||
                   e.kind == TraceKind::trial_update || e.kind == TraceKind::campfire_slot) {
            // The block stays and its client data changes. The upper half of
            // the record of a sign names the side.
            const auto raw = e.kind == TraceKind::campfire_slot ? e.c : e.a;
            const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(raw));
            if (state && *state != gameplay::BlockState::unloaded_sentinel())
                images.blocks.try_emplace({e.dimension, e.pos}, runtime::ChangeFeed::Block{e.dimension, e.pos, *state});
        }
    }
    return images;
}

// What a frozen world still does for its players by itself. Anything that such
// a turn does to a block or to another entity has an image of its own.
static bool own_turn(const Command& command) {
    if (const auto* word = contracts::get_if<StoredPlacement>(&command.body))
        return word->operation && std::holds_alternative<ClientLoading>(*word->operation);
    return contracts::holds_alternative<PlayerFrozenTick>(command.body) || contracts::holds_alternative<PlayerMove>(command.body) ||
           contracts::holds_alternative<PlayerSneak>(command.body) || contracts::holds_alternative<PlayerResume>(command.body) ||
           contracts::holds_alternative<PlayerStatistic>(command.body) ||
           contracts::holds_alternative<WorldBorderChange>(command.body);
}

void Sessions::store_prefix(std::span<const Command> admitted, const runtime::CommandPrefix& receipt, PrefixImages images) {
    if (!prefix_) prefix_.emplace();
    prefix_->target = receipt.target;
    prefix_->admission = admitted.back().admission;
    prefix_->roots = receipt.first_root + admitted.size();
    prefix_->records += receipt.events.size();
    prefix_->last = receipt.events.back();
    prefix_->pending = true;
    prefix_->notices = std::move(images.notices);
    for (const auto& event : receipt.events)
        if (event.kind == TraceKind::command_applied || event.kind == TraceKind::command_rejected) prefix_->verdicts.push_back(event);
    prefix_->snapshot.spawned.merge(images.spawned);
    prefix_->spin_roots.merge(images.spin_roots);
    prefix_->fish_roots.merge(images.fish_roots);
    prefix_->fishing_roots.merge(images.fishing_roots);
    prefix_->block_use_roots.merge(images.block_use_roots);
    prefix_->avatar_roots.merge(images.avatar_roots);
    for (const auto& [key, indices] : receipt.recipe_grants) include_grants(prefix_->recipe_grants[key], indices);
    for (const auto& [key, journal] : receipt.journals) prefix_->journals.insert_or_assign(key, journal);
    for (const auto& [key, inventory] : receipt.frozen_players) prefix_->turned.insert_or_assign(key, inventory);
    for (const auto& [key, pose] : receipt.riders) prefix_->riders.insert_or_assign(key, pose);
    for (const auto& [key, player] : receipt.frozen_players) {
        if (prefix_->riders.contains(key) && player.avatar) prefix_->riders.at(key) = *player.avatar;
    }
    for (const auto& [key, session] : receipt.trades) prefix_->trades.insert_or_assign(key, session);
    for (const auto& [target, image] : receipt.sellers) {
        prefix_->snapshot.carts.insert_or_assign(target, image);
        prefix_->snapshot.changed.push_back(target);
    }
    for (const auto& [target, image] : receipt.leashes) {
        prefix_->snapshot.carts.insert_or_assign(target, image);
        prefix_->snapshot.changed.push_back(target);
    }
    for (const auto& [target, image] : receipt.passengers) {
        prefix_->snapshot.carts.insert_or_assign(target, image);
        prefix_->snapshot.changed.push_back(target);
    }
    for (const auto& target : images.captured) prefix_->snapshot.carts.erase(target);
    prefix_->snapshot.captured.merge(images.captured);
    for (const auto& [target, image] : receipt.carts) {
        prefix_->snapshot.carts.insert_or_assign(target, image);
        prefix_->snapshot.changed.push_back(target);
    }
    for (const auto& [cell, state] : images.blocks) {
        prefix_->blocks.insert_or_assign(cell, state);
        prefix_->updates.insert(cell);
        prefix_->cages.erase(cell);
        prefix_->campfires.erase(cell);
        prefix_->conduits.erase(cell);
        prefix_->trials.erase(cell);
        prefix_->editors.erase(cell);
        prefix_->excavations.erase(cell);
        prefix_->signs.erase(cell);
        prefix_->banners.erase(cell);
    }
    prefix_->cages.merge(images.cages);
    prefix_->conduits.insert(receipt.conduits.begin(), receipt.conduits.end());
    prefix_->trials.insert(receipt.trials.begin(), receipt.trials.end());
    prefix_->editors.insert(receipt.editors.begin(), receipt.editors.end());
    prefix_->excavations.insert(receipt.excavations.begin(), receipt.excavations.end());
    prefix_->signs.insert(receipt.signs.begin(), receipt.signs.end());
    prefix_->banners.insert(receipt.banners.begin(), receipt.banners.end());
    prefix_->campfires.insert(receipt.campfires.begin(), receipt.campfires.end());
    prefix_->spin_vitals = receipt.spin_vitals;
    for (const auto& [target, contact] : images.contacts) {
        prefix_->snapshot.contacts[target] = contact;
        prefix_->snapshot.changed.push_back(target);
    }
    prefix_->own_turns = prefix_->own_turns && images.whole && std::ranges::all_of(admitted, own_turn) &&
                         prefix_->blocks.empty() && prefix_->snapshot.spawned.empty() && prefix_->snapshot.captured.empty() &&
                         prefix_->snapshot.carts.empty() && prefix_->snapshot.changed.empty();
    for (const auto& command : admitted) {
        const auto* drop = contracts::get_if<DropItem>(&command.body);
        if (!drop) continue;
        const auto owner = online_.find({drop->player.hi, drop->player.lo});
        if (owner == online_.end()) continue;
        auto& a = clients_.at(owner->second).avatar;
        if (a && a->use && a->use->bag && a->use->admission == command.admission) a->use->admission.reset();
    }
    for (const auto& [target, color] : images.dyes) {
        prefix_->snapshot.colors[target] = color;
        prefix_->snapshot.changed.push_back(target);
    }
    prefix_->releases.insert(prefix_->releases.end(), receipt.score_releases.begin(), receipt.score_releases.end());
    prefix_->scores.insert(prefix_->scores.end(), receipt.scores.begin(), receipt.scores.end());
    prefix_->bossbars.insert(prefix_->bossbars.end(), receipt.bossbars.begin(), receipt.bossbars.end());
    for (const auto& update : receipt.placements) {
        prefix_->placements.push_back(update);
        for (const auto& write : update.result.storage)
            if (write) prefix_->storage_bytes += write->saved.bytes().size() + (write->live ? write->live->bytes().size() : 0);
    }
    for (const auto& update : receipt.command_storage) {
        prefix_->storage.push_back(update);
        prefix_->storage_bytes += update.command.value.bytes().size();
    }
    for (const auto& slot : receipt.slots) {
        prefix_->slots[{slot.player, slot.slot}] = slot.value;
        const auto owner = online_.find({slot.player.hi, slot.player.lo});
        if (owner != online_.end()) clients_.at(owner->second).dirty.insert(slot.slot);
    }
}

std::optional<gameplay::PlayerInventory> Sessions::inventory_at(const runtime::Engine& engine, PlayerKey key) const {
    auto inventory = engine.player(key);
    if (!prefix_ || engine.time() == prefix_->target) return inventory;
    if (const auto it = prefix_->turned.find(key); it != prefix_->turned.end()) inventory = it->second;
    if (const auto it = prefix_->trades.find(key); it != prefix_->trades.end() && inventory)
        inventory->merchant.edit() = it->second;
    if (const auto it = prefix_->riders.find(key); it != prefix_->riders.end() && inventory)
        inventory->avatar = it->second;
    // The recipe book already sent the unlock when it admitted the command.
    // Preserve the new crafting knowledge for reads until the world catches up.
    if (inventory) {
        if (const auto found = prefix_->recipe_grants.find(key); found != prefix_->recipe_grants.end())
            include_grants(inventory->known_crafting, found->second);
        if (const auto it = prefix_->journals.find(key); it != prefix_->journals.end())
            inventory->knowledge = it->second;
    }
    for (auto it = prefix_->slots.lower_bound({key, 0}); it != prefix_->slots.end() && it->first.first == key; ++it) {
        if (!inventory) inventory.emplace().player = key;
        const auto slot = it->first.second;
        (slot == player_slots ? inventory->cursor : inventory->slots[slot]) = it->second;
    }
    return inventory;
}

bool Sessions::published_slot(const Client& client, std::size_t index, const TraceRecord& event) const {
    // Only the exact leading records were eligible. Later writes to the
    // same slot, even a write back to its previous value, must still run.
    if (index >= prefix_->records || event.key.phase != Phase::commands || event.key.root >= prefix_->roots)
        return false;
    const auto slot = static_cast<std::uint8_t>(event.c >> 48);
    const auto it = prefix_->slots.find({{event.a, event.b}, slot});
    const auto& visible = slot == player_slots ? client.cursor : client.items[slot];
    return it != prefix_->slots.end() && it->second == visible;
}

} // namespace circuit::view
