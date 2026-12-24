// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_equipped.hpp"
#include "anvil_village.hpp"
#include "sensor_data.hpp"
#include "enderman_data.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/effects.hpp>
#include <cmath>

namespace circuit::server::anvil::equipped {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using protocol::nbt::TagType;

namespace {
Tag uuid(PlayerKey p) {
    return Tag::int_array({static_cast<std::int32_t>(p.hi >> 32), static_cast<std::int32_t>(p.hi),
                           static_cast<std::int32_t>(p.lo >> 32), static_cast<std::int32_t>(p.lo)});
}

bool player(const Tag* tag, PlayerKey& key) {
    if (!tag) return true;
    const auto p = enderman_data::angry_at(*tag);
    if (!p) return false;
    key = *p;
    return true;
}

// Both the command reader and the lossless region reader use this
// schema. The latter also compares the reconstructed compound with
// the input, including field types and the absence of optional keys.
template<class Node, class State>
bool wildlife_fields(Node& node, State& data, int protocol) {
    using namespace contracts::wildlife;
    constexpr bool read = std::is_const_v<Node>;
    const bool legacy = protocol == 769;
    const auto number = [&](std::string key, auto& value, bool byte = false) {
        using T = std::remove_const_t<std::remove_reference_t<decltype(value)>>;
        if constexpr (read) {
            const auto* n = node.find(key);
            if (!n) return true;
            if (n->type() < TagType::byte_ || n->type() > TagType::long_) return false;
            if constexpr (std::same_as<T, bool>) {
                if (n->integer() != 0 && n->integer() != 1) return false;
            } else if (!std::in_range<T>(n->integer())) return false;
            value = static_cast<T>(n->integer());
        } else if constexpr (std::same_as<T, bool>) node.set(key, Tag::boolean(value));
        else node.set(key, byte ? Tag::byte(static_cast<std::int8_t>(value)) : Tag::int_(value));
        return true;
    };
    const auto id = [&](const char* key, auto& value) {
        if constexpr (read) return player(node.find(key), value);
        else if (value != PlayerKey{}) node.set(key, uuid(value));
        return true;
    };
    const auto point = [&](const char* key, auto& point) {
        if constexpr (read) {
            const auto* a = node.find(key);
            if (!a) return true;
            if (a->type() != TagType::int_array || a->array().size() != 3) return false;
            const auto part = [&](unsigned n) { return static_cast<std::int32_t>(a->array()[n]); };
            point = {part(0), part(1), part(2)};
        } else node.set(key, Tag::int_array({point.x, point.y, point.z}));
        return true;
    };
    const auto xyz = [&](std::string key, auto& pos) {
        return number(key + "X", pos.x) && number(key + "Y", pos.y) && number(key + "Z", pos.z);
    };
    const auto named = [&](const char* key, auto& value, const auto& names, bool registry = false) {
        if constexpr (read) {
            const auto* n = node.find(key);
            if (!n) return true;
            if (n->type() != TagType::string) return false;
            std::string_view name = n->text();
            if (registry && name.starts_with("minecraft:")) name.remove_prefix(10);
            const auto match = std::ranges::find(names, name);
            if (match == names.end()) return false;
            value = static_cast<std::uint8_t>(match - names.begin());
        } else {
            if (static_cast<unsigned>(value) >= names.size()) return false;
            node.set(key, Tag::string(std::string(registry ? "minecraft:" : "") + names[static_cast<unsigned>(value)]));
        }
        return true;
    };
    const auto anger = [&](auto& a) { return number("AngerTime", a.anger) && id("AngryAt", a.angry_at); };
    if (auto* a = std::get_if<Bat>(&data)) return number("BatFlags", a->hanging);
    if (auto* a = std::get_if<Parrot>(&data))
        return id("Owner", a->owner) && number("Sitting", a->sitting) && number("Variant", a->variant);
    if (auto* a = std::get_if<Wolf>(&data)) {
        constexpr std::array coats{"ashen", "black", "chestnut", "pale", "rusty", "snowy", "spotted", "striped", "woods"};
        constexpr std::array voices{"angry", "big", "classic", "cute", "grumpy", "puglin", "sad"};
        return id("Owner", a->owner) && number("Sitting", a->sitting) && number("CollarColor", a->collar, true) &&
               anger(*a) && named("variant", a->variant, coats, true) &&
               (legacy ? a->voice == 2 : named("sound_variant", a->voice, voices, true));
    }
    if (auto* a = std::get_if<Ocelot>(&data)) return number("Trusting", a->trusting);
    if (auto* a = std::get_if<Turtle>(&data)) {
        if (legacy) return xyz("HomePos", a->home) && xyz("TravelPos", a->travel) && number("HasEgg", a->egg);
        return point("home_pos", a->home) && number("has_egg", a->egg) && a->travel == BlockPos{};
    }
    if (std::holds_alternative<Squid>(data)) return true;
    if (auto* a = std::get_if<GlowSquid>(&data)) return number("DarkTicksRemaining", a->dark_ticks);
    if (auto* a = std::get_if<Dolphin>(&data))
        return number("GotFish", a->fed) && number("Moistness", a->moisture) &&
               (!legacy || xyz("TreasurePos", a->treasure));
    if (auto* a = std::get_if<Axolotl>(&data))
        return number("Variant", a->variant) && number("FromBucket", a->from_bucket);
    if (auto* a = std::get_if<Frog>(&data))
        return named("variant", a->variant, std::array{"cold", "temperate", "warm"}, true);
    if (auto* a = std::get_if<Tadpole>(&data)) return number("FromBucket", a->from_bucket);
    if (auto* a = std::get_if<Bee>(&data)) {
        if constexpr (read) {
            a->has_hive = node.find("hive_pos") != nullptr;
            a->has_flower = node.find("flower_pos") != nullptr;
        }
        return anger(*a) && number("HasNectar", a->nectar) && number("HasStung", a->stung) &&
               number("CannotEnterHiveTicks", a->stay_out) && number("TicksSincePollination", a->pollination) &&
               number("CropsGrownSincePollination", a->crops) && (!a->has_hive || point("hive_pos", a->hive)) &&
               (!a->has_flower || point("flower_pos", a->flower));
    }
    if (auto* a = std::get_if<Armadillo>(&data))
        return number("scute_time", a->scute_time) &&
               named("state", a->state, std::array{"idle", "rolling", "scared", "unrolling"});
    if (auto* a = std::get_if<Goat>(&data)) {
        if constexpr (read) {
            if (!node.find("HasLeftHorn")) a->left = protocol == 772;
            if (!node.find("HasRightHorn")) a->right = protocol == 772;
        }
        return number("IsScreamingGoat", a->screaming) && number("HasLeftHorn", a->left) && number("HasRightHorn", a->right);
    }
    if (auto* a = std::get_if<Panda>(&data)) {
        constexpr std::array genes{"normal", "lazy", "worried", "playful", "brown", "weak", "aggressive"};
        return named("MainGene", a->main, genes) && named("HiddenGene", a->hidden, genes);
    }
    if (auto* a = std::get_if<Fox>(&data)) {
        if constexpr (read) {
            if (const auto* list = node.find("Trusted")) {
                if (list->type() != TagType::list || list->items().size() > 2) return false;
                const auto& ids = list->items();
                if (!ids.empty() && !player(&ids[0], a->trusted)) return false;
                if (ids.size() == 2 && !player(&ids[1], a->second)) return false;
            }
        } else {
            auto& group = node.set("Trusted", Tag::list(TagType::end));
            for (auto key : {a->trusted, a->second}) if (key != PlayerKey{}) group.push(uuid(key));
        }
        return named("Type", a->snow, std::array{"red", "snow"}) && number("Sitting", a->sitting) &&
               number("Sleeping", a->sleeping) && number("Crouching", a->crouching);
    }
    if (auto* a = std::get_if<Rabbit>(&data))
        return number("RabbitType", a->variant) && number("MoreCarrotTicks", a->carrot_ticks);
    if (auto* a = std::get_if<PolarBear>(&data)) return anger(*a);
    if (auto* a = std::get_if<Mooshroom>(&data)) {
        if constexpr (read) {
            if (const auto* list = node.find("stew_effects")) {
                if (list->type() != TagType::list || list->items().size() != 1) return false;
                const auto& item = list->items().front();
                const auto* name = item.find("id");
                const auto* time = item.find("duration");
                if (!name || name->type() != TagType::string ||
                    (time && (time->type() != TagType::int_ || time->integer() < -1))) return false;
                const auto effect = gameplay::effects::id(name->text());
                if (!effect) return false;
                a->effect = static_cast<std::uint8_t>(*effect + 1);
                a->duration = time ? static_cast<std::int32_t>(time->integer()) : 160;
            }
        } else if (a->effect) {
            const auto names = gameplay::effects::names();
            if (a->effect > names.size()) return false;
            auto entry = Tag::compound();
            entry.set("id", Tag::string("minecraft:" + std::string(names[a->effect - 1])));
            if (a->duration != 160) entry.set("duration", Tag::int_(a->duration));
            node.set("stew_effects", Tag::list(TagType::compound)).push(std::move(entry));
        }
        return named("Type", a->brown, std::array{"red", "brown"}) && id("LastLightningBoltUUID", a->last_lightning);
    }
    if (auto* a = std::get_if<WanderingTrader>(&data)) {
        if constexpr (read) a->has_target = node.find("wander_target") != nullptr;
        return number("DespawnDelay", a->despawn) && (!a->has_target || point("wander_target", a->target));
    }
    return std::holds_alternative<Sniffer>(data);
}

bool load_special(const Tag& source, EntityKind type, EquipmentProfile& profile, int version) {
    const auto number = [&](std::string_view name, std::int32_t& value) {
        const auto* field = source.find(name);
        if (!field) return true;
        if (field->type() < TagType::byte_ || field->type() > TagType::long_ ||
            !std::in_range<std::int32_t>(field->integer())) return false;
        value = static_cast<std::int32_t>(field->integer());
        return true;
    };
    const auto flag = [&](std::string_view name, bool& value) {
        std::int32_t x{};
        if (!number(name, x) || (x != 0 && x != 1)) return false;
        value = x != 0;
        return true;
    };
    const auto point = [&](const char* key, std::optional<BlockPos>& position) {
        const auto* field = source.find(key);
        if (!field) return true;
        if (field->type() != TagType::int_array || field->array().size() != 3) return false;
        const auto read = [&](unsigned i) { return static_cast<std::int32_t>(field->array()[i]); };
        position = BlockPos{read(0), read(1), read(2)};
        return within_border(*position);
    };
    if (auto* w = std::get_if<WitherData>(&profile.data)) return number("Invul", w->invulnerable);
    if (auto* s = std::get_if<SnowGolemData>(&profile.data))
        return !source.find("Pumpkin") || flag("Pumpkin", s->pumpkin);
    if (auto* s = std::get_if<ShulkerData>(&profile.data)) {
        std::int32_t face{}, peek{}, color{16};
        if (!number("AttachFace", face) || !number("Peek", peek) || !number("Color", color) ||
            face < 0 || face >= 6 || peek < 0 || peek > 100 || color < 0 || color > 16) return false;
        *s = {std::uint8_t(face), std::uint8_t(peek), std::uint8_t(color)};
        return true;
    }
    if (auto* c = std::get_if<CreakingData>(&profile.data)) return point("home_pos", c->home);
    if (auto* f = std::get_if<PhantomData>(&profile.data)) {
        if (version == 772) return number("size", f->size) && point("anchor_pos", f->anchor);
        if (source.find("AX") || source.find("AY") || source.find("AZ")) {
            auto& p = f->anchor.emplace();
            if (!source.find("AX") || !source.find("AY") || !source.find("AZ") ||
                !number("AX", p.x) || !number("AY", p.y) || !number("AZ", p.z)) return false;
        }
        return number("Size", f->size);
    }
    if (auto* h = std::get_if<ElderHome>(&profile.data)) {
        if (version == 769) return !source.find("home_pos") && !source.find("home_radius");
        return point("home_pos", h->center) && number("home_radius", h->radius) &&
               h->center.has_value() == bool(source.find("home_radius"));
    }
    if (type == EntityKind::guardian) return true;
    if (auto* v = std::get_if<VexData>(&profile.data)) {
        if (version == 769) {
            if (source.find("BoundX") || source.find("BoundY") || source.find("BoundZ")) {
                auto& b = v->bound.emplace();
                if (!source.find("BoundX") || !source.find("BoundY") || !source.find("BoundZ") ||
                    !number("BoundX", b.x) || !number("BoundY", b.y) || !number("BoundZ", b.z)) return false;
            }
        } else if (!point("bound_pos", v->bound) || !player(source.find("owner"), v->owner)) return false;
        const auto* name = version == 769 ? "LifeTicks" : "life_ticks";
        return !source.find(name) || number(name, v->life.emplace());
    }
    auto& r = std::get<RaiderData>(profile.data);
    if (type == EntityKind::pillager) profile.pickup = true;
    return point("patrol_target", r.patrol) && number("Wave", r.wave) && number("RaidId", r.raid) &&
           flag("PatrolLeader", r.leader) && flag("Patrolling", r.patrolling) && flag("CanJoinRaid", r.can_join) &&
           flag("Johnny", r.johnny) && number("SpellTicks", r.spell) &&
           number("AttackTick", r.attack) && number("StunTick", r.stun) && number("RoarTick", r.roar);
}

void save_special(Tag& out, EntityKind type, const EquipmentProfile& profile, int version) {
    if (const auto* w = std::get_if<WitherData>(&profile.data)) {
        out.set("Invul", Tag::int_(w->invulnerable));
        return;
    }
    if (const auto* s = std::get_if<SnowGolemData>(&profile.data)) {
        out.set("Pumpkin", Tag::boolean(s->pumpkin));
        return;
    }
    if (const auto* s = std::get_if<ShulkerData>(&profile.data)) {
        out.set("AttachFace", Tag::byte(s->face));
        out.set("Peek", Tag::byte(s->peek));
        out.set("Color", Tag::byte(s->color));
        return;
    }
    if (const auto* c = std::get_if<CreakingData>(&profile.data)) {
        if (c->home) {
            const auto p = *c->home;
            out.set("home_pos", Tag::int_array({p.x, p.y, p.z}));
        }
        return;
    }
    if (const auto* f = std::get_if<PhantomData>(&profile.data)) {
        out.set(version == 769 ? "Size" : "size", Tag::int_(f->size));
        if (version == 769) {
            const auto p = f->anchor.value_or(BlockPos{});
            out.set("AX", Tag::int_(p.x));
            out.set("AY", Tag::int_(p.y));
            out.set("AZ", Tag::int_(p.z));
        } else if (f->anchor) {
            const auto p = *f->anchor;
            out.set("anchor_pos", Tag::int_array({p.x,p.y,p.z}));
        }
        return;
    }
    if (const auto* h = std::get_if<ElderHome>(&profile.data)) {
        if (version == 772 && h->center) {
            const auto p = *h->center;
            out.set("home_pos", Tag::int_array({p.x, p.y, p.z}));
            out.set("home_radius", Tag::int_(h->radius));
        }
        return;
    }
    if (type == EntityKind::guardian) return;
    if (const auto* v = std::get_if<VexData>(&profile.data)) {
        if (v->bound) {
            const auto [x, y, z] = *v->bound;
            if (version == 769) {
                out.set("BoundX", Tag::int_(x));
                out.set("BoundY", Tag::int_(y));
                out.set("BoundZ", Tag::int_(z));
            } else out.set("bound_pos", Tag::int_array({x, y, z}));
        }
        if (v->life) out.set(version == 769 ? "LifeTicks" : "life_ticks", Tag::int_(*v->life));
        if (version == 772 && v->owner != PlayerKey{}) out.set("owner", uuid(v->owner));
        return;
    }
    const auto& r = std::get<RaiderData>(profile.data);
    out.set("PatrolLeader", Tag::boolean(r.leader));
    out.set("Patrolling", Tag::boolean(r.patrolling));
    out.set("CanJoinRaid", Tag::boolean(r.can_join));
    if (r.patrol) out.set("patrol_target", Tag::int_array({r.patrol->x, r.patrol->y, r.patrol->z}));
    if (r.raid) out.set("RaidId", Tag::int_(r.raid));
    out.set("Wave", Tag::int_(r.wave));
    if (r.johnny) out.set("Johnny", Tag::boolean(true));
    if (type == EntityKind::evoker || type == EntityKind::illusioner)
        out.set("SpellTicks", Tag::int_(r.spell));
    if (type == EntityKind::ravager) {
        out.set("AttackTick", Tag::int_(r.attack));
        out.set("StunTick", Tag::int_(r.stun));
        out.set("RoarTick", Tag::int_(r.roar));
    }
}

std::int64_t number(const Tag& source, std::string_view key) {
    const auto* t = source.find(key);
    return t ? t->integer() : 0;
}

Tag point(const VillageSite& s) {
    auto result = Tag::compound();
    const auto [x, y, z] = s.position;
    result.set("dimension", Tag::string(std::string(dimension_name(s.dimension))));
    result.set("pos", Tag::int_array({x, y, z}));
    return result;
}

bool read_point(const Tag& node, std::optional<VillageSite>& out) {
    const auto* name = node.find("dimension");
    const auto* p = node.find("pos");
    if (!name || !p || p->type() != TagType::int_array || p->array().size() != 3) return false;
    const auto dim = dimension_by_name(name->text());
    if (!dim) return false;
    const auto xyz = [&](unsigned i) { return static_cast<std::int32_t>(p->array()[i]); };
    out = VillageSite{*dim, {xyz(0), xyz(1), xyz(2)}};
    return out->valid();
}

bool brain(const Tag& source, Entity& body) {
    auto& m = body.mob();
    auto& a = m.edit_equipped();
    auto& p = a.profile;
    const auto* list = source.find("memories");
    if (!list || list->type() != TagType::compound || list->keys().size() > 5) return false;
    auto* y = std::get_if<AllayData>(&p.data);
    auto* n = std::get_if<NetherData>(&p.data);
    for (const auto& key : list->keys()) {
        const auto* record = list->find(key);
        const auto* value = record->find("value");
        if (!value) return false;
        if (body.kind == EntityKind::sniffer && key == "minecraft:sniff_cooldown") {
            const auto* duration = record->find("ttl");
            if (!duration || duration->type() != TagType::long_ || duration->integer() < 0 ||
                duration->integer() > INT32_MAX || record->keys().size() != 2 ||
                *value != Tag::compound()) return false;
            wildlife::as<wildlife::Sniffer>(p).cooldown = static_cast<std::int32_t>(duration->integer());
        } else if (body.kind == EntityKind::sniffer && key == "minecraft:sniffer_explored_positions") {
            if (value->type() != TagType::list || value->items().size() > wildlife::Sniffer::limit ||
                record->keys().size() != 1) return false;
            auto& explored = wildlife::as<wildlife::Sniffer>(p).explored;
            for (const auto& site : value->items()) {
                std::optional<VillageSite> position;
                if (site.type() != TagType::compound || site.keys().size() != 2 ||
                    !site.find("dimension") || site.find("dimension")->type() != TagType::string ||
                    !read_point(site, position)) return false;
                explored.push_back(*position);
            }
        } else if (body.kind == EntityKind::goat && (key == "minecraft:ram_cooldown_ticks" || key == "minecraft:long_jump_cooling_down")) {
            if (value->type() != TagType::int_ || value->integer() < 0 || record->keys().size() != 1) return false;
            auto& goat = wildlife::as<wildlife::Goat>(p);
            (key == "minecraft:ram_cooldown_ticks" ? goat.ram : goat.jump) = static_cast<std::int32_t>(value->integer());
        } else if (body.kind == EntityKind::armadillo && key == "minecraft:danger_detected_recently") {
            const auto* ttl = record->find("ttl");
            if (!ttl || ttl->type() != TagType::long_ || ttl->integer() < 0 || ttl->integer() > INT32_MAX ||
                *value != Tag::boolean(true) || record->keys().size() != 2) return false;
            wildlife::as<wildlife::Armadillo>(p).danger = static_cast<std::int32_t>(ttl->integer());
        } else if (body.kind == EntityKind::armadillo && key == "minecraft:gaze_cooldown_ticks") {
            if (value->type() != TagType::int_ || value->integer() < 0 || record->keys().size() != 1) return false;
            wildlife::as<wildlife::Armadillo>(p).gaze = static_cast<std::int32_t>(value->integer());
        } else if (body.kind == EntityKind::axolotl && key == "minecraft:has_hunting_cooldown") {
            const auto* ttl = record->find("ttl");
            if (!ttl || ttl->type() != TagType::long_ || ttl->integer() < 0 || ttl->integer() > INT32_MAX ||
                *value != Tag::boolean(true)) return false;
            wildlife::as<wildlife::Axolotl>(p).hunting = static_cast<std::int32_t>(ttl->integer());
        } else if (body.kind == EntityKind::axolotl && key == "minecraft:play_dead_ticks") {
            if (value->type() != TagType::int_ || value->integer() < 0) return false;
            wildlife::as<wildlife::Axolotl>(p).playing = static_cast<std::int32_t>(value->integer());
        } else if (body.kind == EntityKind::frog && (key == "minecraft:is_pregnant" || key == "minecraft:is_in_water")) {
            if (*value != Tag::compound()) return false;
            auto& frog = wildlife::as<wildlife::Frog>(p);
            if (key == "minecraft:is_pregnant") frog.pregnant = true;
            else frog.in_water = true;
        } else if (body.kind == EntityKind::frog && key == "minecraft:long_jump_cooling_down") {
            if (value->type() != TagType::int_ || value->integer() < 0) return false;
            wildlife::as<wildlife::Frog>(p).jump_delay = static_cast<std::int32_t>(value->integer());
        } else if (y && key == "minecraft:liked_player") {
            if (!player(value, y->liked_player)) return false;
        } else if (y && key == "minecraft:liked_noteblock") {
            if (!read_point(*value, y->note_block)) return false;
        } else if (y && key == "minecraft:liked_noteblock_cooldown_ticks") {
            if (!std::in_range<std::uint16_t>(value->integer())) return false;
            y->note_ticks = static_cast<std::uint16_t>(value->integer());
        } else if (y && key == "minecraft:item_pickup_cooldown_ticks") {
            if (!std::in_range<std::uint16_t>(value->integer())) return false;
            y->pickup_delay = static_cast<std::uint16_t>(value->integer());
        } else if (n && (key == "minecraft:admiring_item" || key == "minecraft:admiring_disabled" ||
                         key == "minecraft:hunted_recently")) {
            const auto* remaining = record->find("ttl");
            if (value->type() != TagType::byte_ || value->integer() != 1 || !remaining ||
                remaining->type() != TagType::long_ || remaining->integer() < 0 || remaining->integer() >= 65535)
                return false;
            const auto count = static_cast<std::uint16_t>(remaining->integer() + 1);
            if (key == "minecraft:admiring_item") a.admire = count;
            else if (key == "minecraft:admiring_disabled") a.refuse = count;
            else a.hunting_delay = count;
        } else if ((body.kind == EntityKind::piglin || body.kind == EntityKind::piglin_brute) &&
                   key == "minecraft:angry_at") {
            const auto* remaining = record->find("ttl");
            if (!player(value, m.angry_at) || !remaining || remaining->type() != TagType::long_ ||
                remaining->integer() < 0 || remaining->integer() >= 65535) return false;
            m.anger_time = static_cast<std::uint16_t>(remaining->integer() + 1);
        } else if (n && key == "minecraft:home") {
            if (!read_point(*value, n->home)) return false;
        } else return false;
    }
    return true;
}

void remember(Tag& memories, std::string name, Tag value) {
    memories.set("minecraft:" + name, Tag::compound()).set("value", std::move(value));
}

bool load_pose(const Tag& list, StandData& s) {
    if (list.type() != TagType::compound || list.keys().size() > pose_names.size()) return false;
    for (const auto& name : list.keys()) {
        const auto it = std::ranges::find(pose_names, name);
        if (it == pose_names.end()) return false;
        const auto& value = *list.find(name);
        if (value.type() != TagType::list || value.element() != TagType::float_ || value.items().size() != 3)
            return false;
        auto& part = s.pose[it - pose_names.begin()];
        for (unsigned i = 0; i < 3; ++i) {
            const auto angle = static_cast<float>(value.items()[i].real());
            if (!std::isfinite(angle)) return false;
            part[i] = std::fmod(angle, 360.f);
        }
    }
    return true;
}

void save_stand(Tag& out, const StandData& s) {
    out.set("Invisible", Tag::boolean(s.invisible));
    out.set("Small", Tag::boolean(s.small));
    out.set("ShowArms", Tag::boolean(s.arms));
    out.set("NoBasePlate", Tag::boolean(s.no_base));
    if (s.marker) out.set("Marker", Tag::boolean(true));
    out.set("DisabledSlots", Tag::int_(std::bit_cast<std::int32_t>(s.disabled)));
    auto& pose = out.set("Pose", Tag::compound());
    for (unsigned i = 0; i < pose_names.size(); ++i) {
        if (s.pose[i] == resting_pose[i]) continue;
        auto& angles = pose.set(std::string(pose_names[i]), Tag::list(TagType::float_));
        for (const auto x : s.pose[i]) angles.push(Tag::float_(x));
    }
}
} // namespace

bool load_profile(const Tag& source, Entity& e, int version, const Stacks& items) {
    if (e.kind == EntityKind::wandering_trader && !village::read_profile(source,e,items)) return false;
    auto& p = e.mob().edit_equipped().profile;
    const auto get = [&](std::string_view k) { return number(source, k); };
    p.pickup = get("CanPickUpLoot") != 0;
    if (auto* w = std::get_if<wildlife::Data>(&p.data); w && !wildlife_fields(source, *w, version)) return false;
    if ((e.kind == EntityKind::creaking || gameplay::raid_actor(e.kind) || (e.kind >= EntityKind::wither && e.kind <= EntityKind::phantom)) && !load_special(source, e.kind, p, version)) return false;
    if (auto* h = std::get_if<HappyGhastData>(&p.data)) {
        if (version != 772 || !std::in_range<std::int32_t>(get("still_timeout")) ||
            !std::in_range<std::int32_t>(get("home_radius"))) return false;
        h->still = static_cast<std::int32_t>(get("still_timeout"));
        h->radius = static_cast<std::int32_t>(get("home_radius"));
        const auto* home = source.find("home_pos");
        if (bool(home) != (h->radius > 0)) return false;
        if (home) {
            if (home->type() != TagType::int_array || home->array().size() != 3) return false;
            const auto axis = [&](unsigned i) { return static_cast<std::int32_t>(home->array()[i]); };
            h->home = {axis(0), axis(1), axis(2)};
        }
        if (!h->valid()) return false;
        e.mob().edit_equipped().standing_player = get("Age") >= 0 && h->still != 0;
    }
    if (const auto* memories = source.find("Brain"); memories && !brain(*memories, e)) return false;
    if (const auto* inv = source.find("Inventory")) {
        if (gameplay::pack_kind(e.kind)) return false;
        if (inv->type() != TagType::list || inv->items().size() > 8) return false;
        for (const auto& row : inv->items()) {
            auto stack = items.load(row);
            if (!stack || stack->empty()) return false;
            p.inventory.push_back(std::move(*stack));
        }
    }
    if (!std::in_range<std::uint16_t>(get("InLove")) || !std::in_range<std::int32_t>(get("Age")) ||
        !std::in_range<std::int32_t>(get("ForcedAge"))) return false;
    p.age = static_cast<std::int32_t>(get("Age"));
    p.forced_age = static_cast<std::int32_t>(get("ForcedAge"));
    p.love = static_cast<std::uint16_t>(get("InLove"));
    if (!player(source.find("LoveCause"), p.love_cause)) return false;
    if (auto* m = std::get_if<MountData>(&p.data)) {
        if (!player(source.find("Owner"), m->owner) || !std::in_range<std::uint16_t>(get("Variant")) ||
            !std::in_range<std::uint8_t>(get("Temper"))) return false;
        m->variant = static_cast<std::uint16_t>(get("Variant"));
        m->temper = static_cast<std::uint8_t>(get("Temper"));
        m->last_pose = get("LastPoseTick");
        m->tame = get("Tame") != 0;
        m->bred = get("Bred") != 0;
        m->eating = get("EatingHaystack") != 0;
        if (e.kind == EntityKind::skeleton_horse) {
            m->trap = get("SkeletonTrap") != 0;
            if (!std::in_range<std::int32_t>(get("SkeletonTrapTime"))) return false;
            m->trap_age = static_cast<std::int32_t>(get("SkeletonTrapTime"));
        }
        if (gameplay::llama_kind(e.kind) && source.find("Strength")) {
            if (get("Strength") < 1 || get("Strength") > 5) return false;
            m->strength = static_cast<std::uint8_t>(get("Strength"));
        }
        if (e.kind == EntityKind::trader_llama && source.find("DespawnDelay")) {
            if (!std::in_range<std::int32_t>(get("DespawnDelay"))) return false;
            m->despawn = static_cast<std::int32_t>(get("DespawnDelay"));
        }
        if (get("ChestedHorse")) {
            if (!gameplay::pack_kind(e.kind)) return false;
            p.inventory.resize(m->columns() * 3);
        }
        if (const auto* list = source.find("Items")) {
            if (p.inventory.empty() || list->type() != TagType::list || list->items().size() > p.inventory.size())
                return false;
            for (const auto& row : list->items()) {
                const auto* slot = row.find("Slot");
                if (!slot || slot->type() != TagType::byte_ || slot->integer() < 0 ||
                    static_cast<std::size_t>(slot->integer()) >= p.inventory.size()) return false;
                auto& at = p.inventory[static_cast<std::size_t>(slot->integer())];
                if (!at.empty()) return false;
                auto item = Tag::compound();
                for (const auto& key : row.keys()) if (key != "Slot") item.set(key, *row.find(key));
                auto stack = items.load(item);
                if (!stack || stack->empty()) return false;
                at = std::move(*stack);
            }
        }
    } else if (auto* s = std::get_if<StandData>(&p.data)) {
        s->disabled = static_cast<std::uint32_t>(get("DisabledSlots"));
        s->invisible = get("Invisible") != 0;
        s->small = get("Small") != 0;
        s->arms = get("ShowArms") != 0;
        s->marker = get("Marker") != 0;
        s->no_base = get("NoBasePlate") != 0;
        if (const auto* pose = source.find("Pose"); pose && !load_pose(*pose, *s)) return false;
    } else if (auto* y = std::get_if<AllayData>(&p.data)) {
        if (!read_vibration_listener(source, 16, e.mob().edit_equipped().note)) return false;
        y->duplication = get("DuplicationCooldown");
        y->can_duplicate = version == 769 ? get("CanDuplicate") != 0 : !y->duplication;
    } else if (auto* n = std::get_if<NetherData>(&p.data)) {
        if (!std::in_range<std::int32_t>(get("TimeInOverworld"))) return false;
        n->overworld = static_cast<std::int32_t>(get("TimeInOverworld"));
        n->baby = get("IsBaby") != 0;
        n->immune = get("IsImmuneToZombification") != 0;
        if (e.kind == EntityKind::hoglin) n->cannot_hunt = get("CannotBeHunted") != 0;
        if (e.kind == EntityKind::piglin) n->cannot_hunt = get("CannotHunt") != 0;
    }
    return load_gear(source, e, version, items) && e.mob().equipped().valid(gameplay::ground_species(e.kind));
}

bool save_profile(Tag& out, const Entity& e, int version, const ItemWriter& save) {
    if (e.kind == EntityKind::wandering_trader && !village::write_profile(out,e,save)) return false;
    const auto& p = e.mob().equipped().profile;
    if (!p.valid(gameplay::ground_species(e.kind)) || !save_gear(out, e, version, save)) return false;
    if (e.kind != EntityKind::armor_stand) out.set("CanPickUpLoot", Tag::boolean(p.pickup));
    if (const auto* w = std::get_if<wildlife::Data>(&p.data)) {
        if (!wildlife_fields(out, *w, version)) return false;
        const auto kind = gameplay::ground_species(e.kind);
        if (e.kind != EntityKind::bat) out.set("Age", Tag::int_(p.age));
        if (e.kind != EntityKind::bat && e.kind != EntityKind::tadpole) out.set("ForcedAge", Tag::int_(p.forced_age));
        if (wild_love(kind)) {
            out.set("InLove", Tag::int_(p.love));
            if (p.love_cause != PlayerKey{}) out.set("LoveCause", uuid(p.love_cause));
        }
    }
    if ((e.kind == EntityKind::creaking || gameplay::raid_actor(e.kind) || (e.kind >= EntityKind::wither && e.kind <= EntityKind::phantom))) save_special(out, e.kind, p, version);
    if (e.kind == EntityKind::piglin || e.kind == EntityKind::allay || e.kind == EntityKind::pillager ||
        e.kind == EntityKind::wandering_trader) {
        auto& inv = out.set("Inventory", Tag::list(TagType::end));
        for (const auto& stack : p.inventory) {
            auto item = save(stack);
            if (!item) return false;
            inv.push(std::move(*item));
        }
    }
    if (gameplay::equine(e.kind) || e.kind == EntityKind::camel || e.kind == EntityKind::hoglin ||
        e.kind == EntityKind::strider || e.kind == EntityKind::happy_ghast) {
        out.set("Age", Tag::int_(p.age));
        out.set("ForcedAge", Tag::int_(p.forced_age));
        out.set("InLove", Tag::int_(p.love));
        if (p.love_cause != PlayerKey{}) out.set("LoveCause", uuid(p.love_cause));
    }
    if (const auto* h = std::get_if<HappyGhastData>(&p.data)) {
        if (version != 772) return false;
        out.set("still_timeout", Tag::int_(h->still));
        if (h->radius) {
            out.set("home_pos", Tag::int_array({h->home.x, h->home.y, h->home.z}));
            out.set("home_radius", Tag::int_(h->radius));
        }
    }
    auto memories = Tag::compound();
    if (e.kind == EntityKind::sniffer) {
        const auto& sniffer = wildlife::as<wildlife::Sniffer>(p);
        if (sniffer.cooldown >= 0) {
            auto timer = Tag::compound();
            timer.set("value", Tag::compound());
            timer.set("ttl", Tag::long_(sniffer.cooldown));
            memories.set("minecraft:sniff_cooldown", std::move(timer));
        }
        if (!sniffer.explored.empty()) {
            auto sites = Tag::list(TagType::compound);
            for (const auto& site : sniffer.explored) sites.push(point(site));
            remember(memories,"sniffer_explored_positions",std::move(sites));
        }
    }
    if (e.kind == EntityKind::goat) {
        const auto& goat = wildlife::as<wildlife::Goat>(p);
        if (goat.ram >= 0) remember(memories,"ram_cooldown_ticks",Tag::int_(goat.ram));
        if (goat.jump >= 0) remember(memories,"long_jump_cooling_down",Tag::int_(goat.jump));
    }
    if (e.kind == EntityKind::armadillo) {
        const auto& animal = wildlife::as<wildlife::Armadillo>(p);
        if (animal.gaze >= 0) remember(memories,"gaze_cooldown_ticks",Tag::int_(animal.gaze));
        if (animal.danger >= 0) {
            auto value = Tag::compound();
            value.set("value", Tag::boolean(true));
            value.set("ttl", Tag::long_(animal.danger));
            memories.set("minecraft:danger_detected_recently", std::move(value));
        }
    }
    if (e.kind == EntityKind::axolotl) {
        const auto& animal = wildlife::as<wildlife::Axolotl>(p);
        if (animal.hunting >= 0) {
            auto value = Tag::compound();
            value.set("value", Tag::boolean(true));
            value.set("ttl", Tag::long_(animal.hunting));
            memories.set("minecraft:has_hunting_cooldown", std::move(value));
        }
        if (animal.playing) remember(memories, "play_dead_ticks", Tag::int_(animal.playing));
    }
    if (e.kind == EntityKind::frog) {
        const auto& frog = wildlife::as<wildlife::Frog>(p);
        if (frog.pregnant) remember(memories, "is_pregnant", Tag::compound());
        if (frog.in_water) remember(memories, "is_in_water", Tag::compound());
        if (frog.jump_delay) remember(memories, "long_jump_cooling_down", Tag::int_(frog.jump_delay));
    }
    if (const auto* m = std::get_if<MountData>(&p.data)) {
        if (m->owner != PlayerKey{}) out.set("Owner", uuid(m->owner));
        if (e.kind == EntityKind::camel) out.set("LastPoseTick", Tag::long_(m->last_pose));
        else if (e.kind == EntityKind::horse || gameplay::llama_kind(e.kind))
            out.set("Variant", Tag::int_(m->variant));
        if (e.kind == EntityKind::skeleton_horse) {
            out.set("SkeletonTrap", Tag::boolean(m->trap));
            out.set("SkeletonTrapTime", Tag::int_(m->trap_age));
        }
        if (gameplay::llama_kind(e.kind)) out.set("Strength", Tag::int_(m->strength));
        if (e.kind == EntityKind::trader_llama) out.set("DespawnDelay", Tag::int_(m->despawn));
        if (gameplay::pack_kind(e.kind)) {
            out.set("ChestedHorse", Tag::boolean(!p.inventory.empty()));
            if (!p.inventory.empty()) {
                auto& list = out.set("Items", Tag::list(TagType::end));
                for (std::size_t i = 0; i < p.inventory.size(); ++i) {
                    if (p.inventory[i].empty()) continue;
                    auto stack = save(p.inventory[i]);
                    if (!stack) return false;
                    stack->set("Slot", Tag::byte(static_cast<std::int8_t>(i)));
                    list.push(std::move(*stack));
                }
            }
        }
        out.set("Tame", Tag::boolean(e.kind == EntityKind::camel || m->tame));
        out.set("Bred", Tag::boolean(m->bred));
        out.set("Temper", Tag::int_(m->temper));
        out.set("EatingHaystack", Tag::boolean(m->eating));
    } else if (const auto* s = std::get_if<StandData>(&p.data)) save_stand(out, *s);
    else if (const auto* y = std::get_if<AllayData>(&p.data)) {
        out.set("DuplicationCooldown", Tag::long_(y->duplication));
        if (version == 769) out.set("CanDuplicate", Tag::boolean(y->can_duplicate));
        out.set("listener", vibration_listener(e.mob().equipped().note));
        if (y->liked_player != PlayerKey{}) remember(memories, "liked_player", uuid(y->liked_player));
        if (y->note_block) remember(memories, "liked_noteblock", point(*y->note_block));
        if (y->note_ticks) remember(memories, "liked_noteblock_cooldown_ticks", Tag::int_(y->note_ticks));
        if (y->pickup_delay) remember(memories, "item_pickup_cooldown_ticks", Tag::int_(y->pickup_delay));
    } else if (const auto* n = std::get_if<NetherData>(&p.data)) {
        const auto& a = e.mob().equipped();
        const auto temporary = [&](const char* name, std::uint16_t ticks) {
            if (!ticks) return;
            auto memory = Tag::compound();
            memory.set("value", Tag::boolean(true));
            memory.set("ttl", Tag::long_(ticks - 1));
            memories.set(name, std::move(memory));
        };
        temporary("minecraft:admiring_item", a.admire);
        temporary("minecraft:admiring_disabled", a.refuse);
        temporary("minecraft:hunted_recently", a.hunting_delay);
        if (e.mob().anger_time) {
            auto memory = Tag::compound();
            memory.set("value", uuid(e.mob().angry_at));
            memory.set("ttl", Tag::long_(e.mob().anger_time - 1));
            memories.set("minecraft:angry_at", std::move(memory));
        }
        if (n->home) remember(memories, "home", point(*n->home));
        if (e.kind != EntityKind::zoglin) {
            out.set("TimeInOverworld", Tag::int_(n->overworld));
            if (n->immune || version == 772) out.set("IsImmuneToZombification", Tag::boolean(n->immune));
        }
        if ((e.kind == EntityKind::zoglin || e.kind == EntityKind::piglin) && (n->baby || version == 772))
            out.set("IsBaby", Tag::boolean(n->baby));
        if (n->cannot_hunt || version == 772) {
            if (e.kind == EntityKind::hoglin) out.set("CannotBeHunted", Tag::boolean(n->cannot_hunt));
            if (e.kind == EntityKind::piglin) out.set("CannotHunt", Tag::boolean(n->cannot_hunt));
        }
    }
    out.set("Brain", Tag::compound()).set("memories", std::move(memories));
    return true;
}

} // namespace circuit::server::anvil::equipped
