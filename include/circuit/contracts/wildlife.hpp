// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/mob_types.hpp>
#include <circuit/contracts/villager.hpp>
#include <variant>
#include <vector>
#include <type_traits>

namespace circuit::contracts::wildlife {

struct Flight {
    BlockPos goal{};
    std::uint8_t remaining{};
    bool operator==(const Flight&) const = default;
    [[nodiscard]] bool valid() const {
        return remaining ? remaining <= 100 && within_border(goal) : goal == BlockPos{};
    }
};
struct Bat {
    bool hanging{};
    Flight flight{};
    bool operator==(const Bat&) const = default;
};
struct Parrot {
    PlayerKey owner{};
    bool sitting{};
    std::uint8_t variant{};
    bool following{};
    std::uint8_t perch_delay{100};
    Flight flight{};
    bool operator==(const Parrot&) const = default;
};
struct Wolf {
    PlayerKey owner{};
    PlayerKey angry_at{};
    std::int32_t anger{};
    std::uint8_t variant{3};
    std::uint8_t voice{2};
    std::uint8_t collar{14};
    bool sitting{};
    bool tamed_health{};
    bool following{}, wet{}, shell_broken{};
    std::uint8_t shake{};
    bool operator==(const Wolf&) const = default;
};
struct Ocelot {
    bool trusting{};
    bool operator==(const Ocelot&) const = default;
};
struct Turtle {
    BlockPos home{};
    BlockPos travel{};
    bool egg{};
    std::int32_t digging{};
    bool operator==(const Turtle&) const = default;
};
struct Squid {
    bool operator==(const Squid&) const = default;
};
struct GlowSquid {
    std::int32_t dark_ticks{};
    bool operator==(const GlowSquid&) const = default;
};
struct Dolphin {
    BlockPos treasure{};
    std::int32_t moisture{2400};
    bool fed{};
    bool operator==(const Dolphin&) const = default;
};
struct Axolotl {
    std::uint8_t variant{};
    bool from_bucket{};
    std::int32_t hunting{-1}, playing{};
    bool operator==(const Axolotl&) const = default;
};
struct Frog {
    std::uint8_t variant{1};
    bool pregnant{}, in_water{};
    std::int32_t jump_delay{};
    std::uint8_t tongue{};
    bool operator==(const Frog&) const = default;
};
struct Tadpole {
    bool from_bucket{true};
    bool operator==(const Tadpole&) const = default;
};
struct Bee {
    PlayerKey angry_at{};
    std::int32_t anger{};
    std::int32_t pollination{};
    std::int32_t stay_out{};
    std::int32_t crops{};
    std::uint16_t gathering{}, stung_for{};
    std::uint8_t search{}, submerged{};
    bool rolling{};
    bool nectar{};
    bool stung{};
    bool has_hive{};
    BlockPos hive{};
    bool has_flower{};
    BlockPos flower{};
    Flight flight{};
    bool operator==(const Bee&) const = default;
};
struct Armadillo {
    std::uint8_t state{};
    std::int32_t scute_time{6000};
    std::int32_t danger{-1}, gaze{-1};
    std::uint8_t elapsed{}, scan{}, peek{};
    bool startled{};
    bool operator==(const Armadillo&) const = default;
};
struct Goat {
    bool screaming{};
    bool left{true};
    bool right{true};
    enum : std::uint8_t { idle, lining_up, lowered, charging, crouch, airborne };
    std::int32_t ram{-1}, jump{-1};
    PlayerKey foe{};
    BlockPos start{}, target{};
    std::uint16_t turns{};
    std::uint8_t mode{}, retry{};
    bool human{};
    [[nodiscard]] bool active() const { return mode != idle; }
    [[nodiscard]] bool valid() const {
        if (ram < -1 || jump < -1 || mode > airborne || turns > 200) return false;
        if (!active()) return !turns && foe == PlayerKey{} && !human && start == BlockPos{} && target == BlockPos{};
        if (!within_border(start) || !within_border(target)) return false;
        if (mode >= crouch) return !human && foe == PlayerKey{};
        return foe != PlayerKey{} && start.y == target.y && ((start.x == target.x) != (start.z == target.z));
    }
    bool operator==(const Goat&) const = default;
};
struct Panda {
    std::uint8_t main{};
    std::uint8_t hidden{};
    bool weak_health{};
    std::uint16_t eating{}, pause{}, court_delay{}, temper{};
    std::uint8_t unhappy{}, sneeze{}, roll{};
    bool sitting{}, lazy{};
    [[nodiscard]] std::uint8_t personality() const noexcept {
        return (main == 4 || main == 5) && hidden != main ? 0 : main;
    }
    bool operator==(const Panda&) const = default;
};
struct Fox {
    PlayerKey trusted{};
    PlayerKey second{};
    bool snow{};
    bool sleeping{};
    bool sitting{};
    bool crouching{};
    std::uint16_t chewing{}, rest{}, defend{};
    std::uint8_t pounce{}, crouch{}, berries{}, search{}, digging{};
    bool interested{};
    BlockPos bush{};
    bool foraging{};
    bool operator==(const Fox&) const = default;
};
struct Rabbit {
    std::uint8_t variant{};
    std::int32_t carrot_ticks{};
    std::uint8_t hop{}, search{};
    BlockPos plot{};
    bool raiding{};
    bool operator==(const Rabbit&) const = default;
};
struct PolarBear {
    PlayerKey angry_at{};
    std::int32_t anger{};
    bool standing{};
    std::uint8_t warning{};
    bool operator==(const PolarBear&) const = default;
};
struct Mooshroom {
    PlayerKey last_lightning{};
    bool brown{};
    std::uint8_t effect{};
    std::int32_t duration{};
    bool operator==(const Mooshroom&) const = default;
};
struct Sniffer {
    enum : std::uint8_t { idle, happy, scenting, sniffing, searching, digging, rising };
    static constexpr unsigned limit = 20;
    std::vector<VillageSite> explored{};
    BlockPos goal{};
    std::int32_t cooldown{-1};
    std::int32_t drop_at{};
    std::uint16_t remaining{}, release{};
    std::uint8_t state{};
    [[nodiscard]] bool valid() const noexcept {
        if (state > rising || cooldown < -1 || explored.size() > limit ||
            (state != idle && !remaining) || (release && (state != digging || release >= remaining))) return false;
        for (const auto& site : explored) if (!site.valid()) return false;
        return state >= searching ? within_border(goal) && goal.y >= -4096 && goal.y <= 4095 : goal == BlockPos{};
    }
    bool operator==(const Sniffer&) const = default;
};
struct WanderingTrader {
    std::int32_t despawn{};
    bool has_target{};
    BlockPos target{};
    bool operator==(const WanderingTrader&) const = default;
};

// Species is carried by the surrounding record. Only that species'
// fields occur on disk, so unrelated actors retain their exact layout.
using Data = std::variant<Bat, Parrot, Wolf, Ocelot, Turtle, Squid, GlowSquid, Dolphin, Axolotl, Frog, Tadpole, Bee, Armadillo, Goat, Panda, Fox, Rabbit, PolarBear, Mooshroom, Sniffer, WanderingTrader>;

template<class Species, class Profile>
decltype(auto) as(Profile& profile) {
    return std::get<Species>(std::get<Data>(profile.data));
}

[[nodiscard]] inline Data initial(GroundSpecies type) {
    switch (type) {
    case GroundSpecies::bat: return Bat{};
    case GroundSpecies::parrot: return Parrot{};
    case GroundSpecies::wolf: return Wolf{};
    case GroundSpecies::ocelot: return Ocelot{};
    case GroundSpecies::turtle: return Turtle{};
    case GroundSpecies::squid: return Squid{};
    case GroundSpecies::glow_squid: return GlowSquid{};
    case GroundSpecies::dolphin: return Dolphin{};
    case GroundSpecies::axolotl: return Axolotl{};
    case GroundSpecies::frog: return Frog{};
    case GroundSpecies::tadpole: return Tadpole{};
    case GroundSpecies::bee: return Bee{};
    case GroundSpecies::armadillo: return Armadillo{};
    case GroundSpecies::goat: return Goat{};
    case GroundSpecies::panda: return Panda{};
    case GroundSpecies::fox: return Fox{};
    case GroundSpecies::rabbit: return Rabbit{};
    case GroundSpecies::polar_bear: return PolarBear{};
    case GroundSpecies::mooshroom: return Mooshroom{};
    case GroundSpecies::sniffer: return Sniffer{};
    case GroundSpecies::wandering_trader: return WanderingTrader{};
    default: return {};
    }
}

[[nodiscard]] inline bool valid(GroundSpecies type, const Data& data) {
    if (const auto* s = std::get_if<Bat>(&data)) return type == GroundSpecies::bat && s->flight.valid();
    if (const auto* s = std::get_if<Parrot>(&data))
        return type == GroundSpecies::parrot && (s->flight.valid() && s->variant <= 4 && s->perch_delay <= 100);
    if (const auto* s = std::get_if<Wolf>(&data))
        return type == GroundSpecies::wolf && (s->variant < 9 && s->voice < 7 && s->collar <= 15 && s->anger >= 0 && s->shake <= 40 && (!s->shake || s->wet));
    if (std::holds_alternative<Ocelot>(data)) return type == GroundSpecies::ocelot;
    if (const auto* s = std::get_if<Turtle>(&data))
        return type == GroundSpecies::turtle && (within_border(s->home) && within_border(s->travel) && s->digging >= 0 && s->digging <= 201 && (s->egg || !s->digging));
    if (std::holds_alternative<Squid>(data)) return type == GroundSpecies::squid;
    if (const auto* s = std::get_if<GlowSquid>(&data))
        return type == GroundSpecies::glow_squid && (s->dark_ticks >= 0);
    if (const auto* s = std::get_if<Dolphin>(&data))
        return type == GroundSpecies::dolphin && within_border(s->treasure);
    if (const auto* s = std::get_if<Axolotl>(&data))
        return type == GroundSpecies::axolotl && (s->variant <= 4 && s->hunting >= -1 && s->playing >= 0);
    if (const auto* s = std::get_if<Frog>(&data))
        return type == GroundSpecies::frog && (s->variant < 3 && s->jump_delay >= 0 && s->tongue <= 10);
    if (std::holds_alternative<Tadpole>(data)) return type == GroundSpecies::tadpole;
    if (const auto* s = std::get_if<Bee>(&data))
        return type == GroundSpecies::bee && (s->flight.valid() && s->anger >= 0 && s->pollination >= 0 && s->stay_out >= 0 && s->crops >= 0 &&
               s->gathering <= 400 && s->stung_for <= 1200 && (!s->stung_for || s->stung) &&
               (!s->gathering || (s->has_flower && !s->nectar)) && (s->has_hive ? within_border(s->hive) : s->hive == BlockPos{}) && (s->has_flower ? within_border(s->flower) : s->flower == BlockPos{}));
    if (const auto* s = std::get_if<Armadillo>(&data))
        return type == GroundSpecies::armadillo && (s->state <= 3 && s->scute_time >= 0 &&
               s->danger >= -1 && s->gaze >= -1 && s->elapsed <= 11 && s->scan <= 20 &&
               (s->state == 1 || !s->elapsed) && (s->state == 2 || !s->peek));
    if (const auto* s = std::get_if<Goat>(&data)) return type == GroundSpecies::goat && s->valid();
    if (const auto* s = std::get_if<Panda>(&data))
        return type == GroundSpecies::panda && (s->main < 7 && s->hidden < 7 &&
               s->sneeze <= 20 && s->unhappy <= 32 && s->roll <= 32 &&
               s->eating <= 600 && (!s->eating || s->sitting));
    if (const auto* s = std::get_if<Fox>(&data))
        return type == GroundSpecies::fox && (s->second == PlayerKey{} || s->trusted != PlayerKey{}) &&
               (s->foraging ? within_border(s->bush) : s->bush == BlockPos{}) && s->chewing <= 600;
    if (const auto* s = std::get_if<Rabbit>(&data))
        return type == GroundSpecies::rabbit && ((s->variant <= 5 || s->variant == 99) && s->carrot_ticks >= 0) &&
               (s->raiding ? within_border(s->plot) : s->plot == BlockPos{});
    if (const auto* s = std::get_if<PolarBear>(&data))
        return type == GroundSpecies::polar_bear && (s->anger >= 0);
    if (const auto* s = std::get_if<Mooshroom>(&data))
        return type == GroundSpecies::mooshroom && (s->effect ? s->effect <= 39 && s->duration >= -1 : s->duration == 0);
    if (const auto* s = std::get_if<Sniffer>(&data)) return type == GroundSpecies::sniffer && s->valid();
    if (const auto* s = std::get_if<WanderingTrader>(&data))
        return type == GroundSpecies::wandering_trader && (s->has_target ? within_border(s->target) : s->target == BlockPos{});
    return false;
}

template<class State, class Field>
bool record(State& data, Field field) {
    const auto group = [&](auto&... args) { return (field(args) && ...); };
    if (auto* s = std::get_if<Bat>(&data))
        return group(s->hanging, s->flight.goal.x, s->flight.goal.y, s->flight.goal.z, s->flight.remaining);
    if (auto* s = std::get_if<Parrot>(&data))
        return group(s->owner, s->sitting, s->variant, s->following, s->perch_delay, s->flight.goal.x, s->flight.goal.y, s->flight.goal.z, s->flight.remaining);
    if (auto* s = std::get_if<Wolf>(&data))
        return group(s->owner, s->angry_at, s->anger, s->variant, s->voice, s->collar, s->sitting, s->tamed_health, s->following, s->wet, s->shake, s->shell_broken);
    if (auto* s = std::get_if<Ocelot>(&data))
        return group(s->trusting);
    if (auto* s = std::get_if<Turtle>(&data))
        return group(s->home.x, s->home.y, s->home.z, s->travel.x, s->travel.y, s->travel.z, s->egg, s->digging);
    if (std::holds_alternative<Squid>(data)) return true;
    if (auto* s = std::get_if<GlowSquid>(&data))
        return group(s->dark_ticks);
    if (auto* s = std::get_if<Dolphin>(&data))
        return group(s->treasure.x, s->treasure.y, s->treasure.z, s->moisture, s->fed);
    if (auto* s = std::get_if<Axolotl>(&data))
        return group(s->variant, s->from_bucket, s->hunting, s->playing);
    if (auto* s = std::get_if<Frog>(&data))
        return group(s->variant, s->pregnant, s->in_water, s->jump_delay, s->tongue);
    if (auto* s = std::get_if<Tadpole>(&data))
        return group(s->from_bucket);
    if (auto* s = std::get_if<Bee>(&data))
        return group(s->angry_at, s->anger, s->pollination, s->stay_out, s->crops, s->gathering, s->stung_for, s->search, s->submerged, s->rolling, s->nectar, s->stung, s->has_hive, s->hive.x, s->hive.y, s->hive.z, s->has_flower, s->flower.x, s->flower.y, s->flower.z, s->flight.goal.x, s->flight.goal.y, s->flight.goal.z, s->flight.remaining);
    if (auto* s = std::get_if<Armadillo>(&data))
        return group(s->state, s->scute_time, s->danger, s->gaze, s->elapsed, s->scan, s->peek, s->startled);
    if (auto* s = std::get_if<Goat>(&data))
        return group(s->screaming, s->left, s->right, s->ram, s->jump, s->foe,
                     s->start.x, s->start.y, s->start.z, s->target.x, s->target.y, s->target.z,
                     s->turns, s->mode, s->retry, s->human);
    if (auto* s = std::get_if<Panda>(&data))
        return group(s->main, s->hidden, s->weak_health,
                     s->eating, s->pause, s->court_delay, s->temper, s->unhappy, s->sneeze, s->roll, s->sitting, s->lazy);
    if (auto* s = std::get_if<Fox>(&data))
        return group(s->trusted, s->second, s->snow, s->sleeping, s->sitting, s->crouching,
                     s->chewing, s->rest, s->defend, s->pounce, s->crouch, s->berries, s->search, s->digging, s->interested, s->bush.x, s->bush.y, s->bush.z, s->foraging);
    if (auto* s = std::get_if<Rabbit>(&data))
        return group(s->variant, s->carrot_ticks,
                     s->hop, s->search, s->plot.x, s->plot.y, s->plot.z, s->raiding);
    if (auto* s = std::get_if<PolarBear>(&data))
        return group(s->angry_at, s->anger,
                     s->standing, s->warning);
    if (auto* s = std::get_if<Mooshroom>(&data))
        return group(s->last_lightning, s->brown, s->effect, s->duration);
    if (auto* s = std::get_if<Sniffer>(&data)) {
        if (s->explored.size() > Sniffer::limit) return false;
        auto count = static_cast<std::uint8_t>(s->explored.size());
        if (!group(s->goal.x, s->goal.y, s->goal.z, s->cooldown, s->drop_at, s->remaining,
                   s->release, s->state, count) || count > Sniffer::limit) return false;
        if constexpr (!std::is_const_v<State>) s->explored.resize(count);
        for (auto& site : s->explored) {
            auto dim = static_cast<std::uint8_t>(site.dimension);
            if (!group(dim, site.position.x, site.position.y, site.position.z) || dim >= dimension_count) return false;
            if constexpr (!std::is_const_v<State>) site.dimension = static_cast<DimensionId>(dim);
        }
        return true;
    }
    if (auto* s = std::get_if<WanderingTrader>(&data))
        return group(s->despawn, s->has_target, s->target.x, s->target.y, s->target.z);
    return false;
}

} // namespace circuit::contracts::wildlife
