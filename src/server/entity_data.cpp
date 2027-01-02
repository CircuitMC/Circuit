// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_data.hpp"
#include "anvil_effects.hpp"
#include "entity_defaults.hpp"
#include "server_data.hpp"
#include "anvil_attributes.hpp"
#include "anvil_undead.hpp"
#include "enderman_data.hpp"
#include "item_argument.hpp"
#include "item_defaults.hpp"
#include "item_text.hpp"
#include "reward_program.hpp"
#include <circuit/gameplay/items.hpp>
#include "snbt.hpp"
#include "../gameplay/entity_travel.hpp"
#include "../gameplay/mount.hpp"
#include <circuit/protocol/nbt_list.hpp>
#include <circuit/storage/entity_components.hpp>
#include <circuit/contracts/hanging.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/server/anvil.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace circuit::server {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

struct Defaults {
    std::map<std::string, Tag, std::less<>> kinds;
};

Defaults load(std::string_view text, bool modern) {
    Defaults out;
    std::map<std::string, Tag, std::less<>> groups;
    const auto merge = [&](Tag base, const Tag& own) {
        for (std::size_t i = 0; i < own.keys().size(); ++i) base.set(own.keys()[i], own.items()[i]);
        return base;
    };
    std::string previous;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end);
        text.remove_prefix(end + 1);
        const auto brace = line.find('{');
        const auto parsed = snbt::read(line, brace, modern);
        if (!parsed) throw std::logic_error("malformed entity defaults: " + std::string(line.substr(0, brace)));
        const auto& own = parsed->tag;
        if (line.starts_with('=')) {
            const std::string name(line.substr(1, brace - 2));
            groups.emplace(name, merge(previous.empty() ? Tag::compound() : groups.at(previous), own));
            previous = name;
        } else {
            const auto space = line.find(' ');
            out.kinds.emplace("minecraft:" + std::string(line.substr(0, space)),
                              merge(groups.at(std::string(line.substr(space + 1, brace - space - 2))), own));
        }
    }
    return out;
}

bool numeric(const Tag& t) { return t.type() >= TagType::byte_ && t.type() <= TagType::double_; }

// As the official servers read a number of another type.
Tag as(TagType type, const Tag& from) {
    const bool real = from.type() == TagType::float_ || from.type() == TagType::double_;
    const double value = real ? from.real() : static_cast<double>(from.integer());
    if (type == TagType::float_) return Tag::float_(static_cast<float>(value));
    if (type == TagType::double_) return Tag::double_(value);
    std::int64_t whole = from.integer();
    if (real) {
        const auto low = std::floor(value);
        whole = std::isnan(low) ? 0 : low >= 0x1p63 ? INT64_MAX : low < -0x1p63 ? INT64_MIN : static_cast<std::int64_t>(low);
        if (type != TagType::long_) whole = std::clamp<std::int64_t>(whole, INT32_MIN, INT32_MAX);
    }
    switch (type) {
    case TagType::byte_: return Tag::byte(static_cast<std::int8_t>(whole));
    case TagType::short_: return Tag::short_(static_cast<std::int16_t>(whole));
    case TagType::int_: return Tag::int_(static_cast<std::int32_t>(whole));
    default: return Tag::long_(whole);
    }
}

// Fields that are saved only when they differ from a default.
struct Extra {
    std::string_view name;
    TagType type; // end for a field that keeps its own type
};
constexpr auto any = TagType::end;
constexpr Extra extras[]{
    {"CustomName", any}, {"CustomNameVisible", TagType::byte_}, {"Silent", TagType::byte_}, {"NoGravity", TagType::byte_},
    {"Glowing", TagType::byte_}, {"TicksFrozen", TagType::int_}, {"HasVisualFire", TagType::byte_}, {"Tags", any},
    {"NoAI", TagType::byte_}, {"active_effects", any}, {"leash", any}, {"Team", any}, {"DeathLootTable", any},
    {"DeathLootTableSeed", TagType::long_}, {"SleepingX", TagType::int_}, {"SleepingY", TagType::int_},
    {"SleepingZ", TagType::int_}, {"UUID", any}, {"data", any}, {"home_pos", any}, {"home_radius", TagType::int_},
    {"last_hurt_by_mob", any}, {"last_hurt_by_player", any}, {"last_hurt_by_player_memory_time", TagType::int_},
    {"ticks_since_last_hurt_by_mob", TagType::int_}, {"locator_bar_icon", any}, {"current_explosion_impact_pos", any},
    {"Owner", any}, {"OwnerUUID", any}, {"Thrower", any}, {"LeftOwner", TagType::byte_}, {"Item", any}, {"item", any},
    {"weapon", any}, {"potion_contents", any}, {"potion_duration_scale", TagType::float_}, {"custom_potion_effects", any},
    {"custom_particle", any}, {"Particle", any}, {"Color", any}, {"LootTable", any}, {"LootTableSeed", TagType::long_},
    {"Items", any}, {"ChestedHorse", TagType::byte_}, {"DecorItem", any}, {"SaddleItem", any}, {"ArmorItem", any},
    {"body_armor_item", any}, {"body_armor_drop_chance", TagType::float_}, {"equipment", any}, {"drop_chances", any},
    {"AngryAt", any}, {"angry_at", any}, {"angry_end_time", TagType::long_}, {"Trusted", any}, {"LoveCause", any},
    {"HuntingCooldown", any}, {"powered", TagType::byte_}, {"carriedBlockState", any}, {"BoundX", TagType::int_},
    {"BoundY", TagType::int_}, {"BoundZ", TagType::int_}, {"bound_pos", any}, {"life_ticks", TagType::int_},
    {"LifeTicks", TagType::int_}, {"PatrolTarget", any}, {"patrol_target", any}, {"RaidId", TagType::int_}, {"Wave", TagType::int_},
    {"Offers", any}, {"Gossips", any}, {"ConversionPlayer", any}, {"FlowerPos", any}, {"flower_pos", any}, {"HivePos", any},
    {"hive_pos", any}, {"hidden_gene", any}, {"fuse", TagType::short_}, {"block_state", any}, {"BlockState", any},
    {"DisplayState", any}, {"DisplayOffset", TagType::int_}, {"CustomDisplayTile", TagType::byte_}, {"brightness", any},
    {"start_interpolation", TagType::int_}, {"TileEntityData", any}, {"SkeletonTrap", TagType::byte_}, {"ShotAtAngle", TagType::byte_},
    {"FireworksItem", any}, {"inBlockState", any}, {"Target", any}, {"target", any}, {"owner", any}, {"attack", any},
    {"interaction", any}, {"listener", any}, {"anger", any}, {"DuplicationCooldown", TagType::long_}, {"PuffState", TagType::int_},
    {"wither_target", any}, {"WanderTarget", any}, {"wander_target", any}, {"DespawnDelay", TagType::int_}, {"AttachFace", TagType::byte_},
    {"Peek", TagType::byte_}, {"EggLayTime", TagType::int_}, {"IsChickenJockey", TagType::byte_}, {"stew_effects", any},
    {"Type", any}, {"variant", any}, {"sound_variant", any}, {"beam_target", any}, {"DragonPhase", TagType::int_},
    {"DragonDeathTime", TagType::int_}, {"ShowBottom", TagType::byte_}, {"ignited", TagType::byte_}, {"NoPhysics", TagType::byte_}, {"Marker", TagType::byte_},
    {"ItemRotation", TagType::byte_}, {"ItemDropChance", TagType::float_},
};

// Stacks without a count are single items.
Tag counted(const Tag& given) {
    if (given.type() != TagType::compound && given.type() != TagType::list) return given;
    const auto one = [](const Tag& stack) {
        if (stack.type() != TagType::compound || !stack.find("id") || stack.find("count")) return stack;
        auto out = stack;
        out.set("count", Tag::int_(1));
        return out;
    };
    auto out = given.type() == TagType::list ? Tag::list(given.element()) : Tag::compound();
    for (std::size_t i = 0; i < given.items().size(); ++i)
        if (given.type() == TagType::list) out.push(one(given.items()[i]));
        else out.set(given.keys()[i], one(given.items()[i]));
    return out;
}

// An effect with the fields that a command may leave out. The icon follows the
// particles, as recorded for the effects of potions.
Tag full_effect(Tag effect) {
    const auto set = [&](const char* key, TagType type, std::int64_t normal) {
        const auto* value = effect.find(key);
        const auto kept = value && numeric(*value) ? as(type, *value) : as(type, Tag::long_(normal));
        effect.set(key, kept);
        return kept.integer();
    };
    if (const auto* id = effect.find("id"); id && id->type() == TagType::string && !id->text().contains(':'))
        effect.set("id", Tag::string("minecraft:" + std::string(id->text())));
    set("amplifier", TagType::byte_, 0);
    set("duration", TagType::int_, 0);
    set("ambient", TagType::byte_, 0);
    set("show_icon", TagType::byte_, set("show_particles", TagType::byte_, 1));
    return effect;
}

// What a body holds: an item without a namespace is a vanilla one, one without
// a count is single and one without a slot lies in the first. Recorded on both
// releases (vehicles/holders): an item that does not exist is left out, and so
// is one beyond the last of the slots. No slots: the order is the place.
Tag held(const Tag& given, std::int64_t slots, int protocol) {
    if (given.type() != TagType::list || given.element() != TagType::compound) return given;
    const auto* tables = protocol::ContentTables::for_protocol(protocol);
    std::vector<Tag> kept;
    const auto all = counted(given);
    for (auto stack : all.items()) {
        const auto* id = stack.find("id");
        if (!id || id->type() != TagType::string) continue;
        const auto name = id->text().contains(':') ? id->text() : "minecraft:" + id->text();
        if (!tables || !tables->item_id(name)) continue;
        stack.set("id", Tag::string(name));
        if (numeric(*stack.find("count"))) stack.set("count", as(TagType::int_, *stack.find("count")));
        if (slots) {
            const auto* given_slot = stack.find("Slot");
            const auto slot = given_slot && numeric(*given_slot) ? as(TagType::byte_, *given_slot).integer() & 255 : 0;
            if (slot >= slots) continue;
            stack.set("Slot", Tag::byte(static_cast<std::int8_t>(slot)));
            std::erase_if(kept, [&](const Tag& other) { return other.find("Slot")->integer() == slot; });
        }
        kept.push_back(std::move(stack));
    }
    if (kept.empty()) return Tag::list(TagType::end);
    auto out = Tag::list(TagType::compound);
    for (auto& stack : kept) out.push(std::move(stack));
    return out;
}

std::string with_namespace(const std::string& name) { return name.contains(':') ? name : "minecraft:" + name; }

// A summon may name what a save leaves out because it is the default, and
// leave out the namespace. The readers of saves expect the saved form.
Tag saved_effects(const Tag& given) {
    if (given.type() != TagType::list || given.element() != TagType::compound) return given;
    auto out = Tag::list(TagType::compound);
    for (const auto& one : given.items()) {
        const auto effect = anvil::saved_effects::read_levels(full_effect(one));
        out.push(effect ? anvil::saved_effects::save_levels(*effect) : one);
    }
    return out;
}

// The components of a stack in the form in which a stack is saved. A command
// may give their shorter forms, and values that are the default of the item
// leave no mark. What cannot be read stays as it is.
Tag saved_components(const Tag& given, std::uint16_t item, std::int32_t protocol, const protocol::ComponentContext& context) {
    const auto* codec = protocol::ComponentCodec::for_protocol(protocol);
    const auto* tables = protocol::ContentTables::for_protocol(protocol);
    if (given.type() != TagType::compound || !codec || !tables) return given;
    const rewards::Kit kit{*codec, context};
    const contracts::ItemStack plain{item, 1};
    auto out = Tag::compound();
    for (std::size_t i = 0; i < given.keys().size(); ++i) {
        std::string key = given.keys()[i];
        const auto& value = given.items()[i];
        if (!key.contains(':') && !key.starts_with('!')) key.insert(0, "minecraft:");
        const auto name = std::string_view(key).substr(key.find(':') + 1);
        const auto type = key.starts_with("minecraft:") ? codec->type_id(name) : std::nullopt;
        if (key == "minecraft:damage" && numeric(value)) {
            const auto n = as(TagType::int_, value);
            if (n.integer() || gameplay::items::info(item)->max_damage == 0) out.set(key, n);
            continue;
        }
        if (name == "custom_data" && value.type() == TagType::string) {
            // It may also stand there as text.
            auto parsed = snbt::read(value.text(), 0, protocol == 772);
            if (parsed && parsed->end == value.text().size() && parsed->tag.type() == TagType::compound) {
                if (!parsed->tag.keys().empty()) out.set(key, std::move(parsed->tag));
                continue;
            }
        }
        auto bytes = type && name != "damage" ? component_argument(*type, value, *tables, *codec, context) : std::nullopt;
        if (!bytes) {
            out.set(key, value);
            continue;
        }
        try {
            if (rewards::component_of(kit, plain, name) == bytes) continue;
        } catch (const rewards::Unavailable&) { // no default that is known here
        }
        const contracts::ItemStack stack{item, 1, 0, contracts::ComponentPatch::make(codec->protocol(), {{*type, std::move(*bytes)}}, {}, {})};
        const auto saved = item_components(stack, *tables, *codec, context);
        const auto* part = saved ? saved->find(key) : nullptr;
        out.set(key, part ? *part : value);
    }
    return out;
}

Tag saved_offers(const Tag& given) {
    const auto* rows = given.type() == TagType::compound ? given.find("Recipes") : nullptr;
    if (!rows || rows->type() != TagType::list || rows->element() != TagType::compound) return given;
    constexpr std::pair<std::string_view, int> counts[]{{"uses", 0}, {"maxUses", 4}, {"xp", 1}, {"demand", 0}, {"specialPrice", 0}};
    auto recipes = Tag::list(TagType::compound);
    for (const auto& row : rows->items()) {
        auto out = Tag::compound();
        for (std::size_t i = 0; i < row.keys().size(); ++i) {
            const auto& key = row.keys()[i];
            const auto& value = row.items()[i];
            if (key == "buy" || key == "buyB" || key == "sell") {
                auto stack = value;
                if (const auto* id = value.type() == TagType::compound ? value.find("id") : nullptr; id && id->type() == TagType::string) {
                    stack.set("id", Tag::string(with_namespace(id->text())));
                    const auto* count = value.find("count");
                    stack.set("count", !count ? Tag::int_(1) : numeric(*count) ? as(TagType::int_, *count) : *count);
                }
                out.set(key, std::move(stack));
            } else if (!numeric(value)) out.set(key, value);
            else if (const auto* field = std::ranges::find(counts, key, &std::pair<std::string_view, int>::first); field != std::end(counts)) {
                if (auto number = as(TagType::int_, value); number.integer() != field->second) out.set(key, std::move(number));
            } else if (key == "priceMultiplier") {
                if (auto number = as(TagType::float_, value); number.real() != 0) out.set(key, std::move(number));
            } else if (key == "rewardExp") {
                if (!as(TagType::byte_, value).integer()) out.set(key, Tag::boolean(false));
            }
        }
        recipes.push(std::move(out));
    }
    auto out = Tag::compound();
    out.set("Recipes", std::move(recipes));
    return out;
}

// A villager without one of these is an unemployed one of the plains.
Tag saved_villager(const Tag& normal, const Tag& given) {
    auto out = normal;
    for (std::size_t i = 0; i < given.keys().size(); ++i) {
        const auto& key = given.keys()[i];
        const auto& value = given.items()[i];
        if (key == "level" && numeric(value)) out.set(key, as(TagType::int_, value));
        else if ((key == "type" || key == "profession") && value.type() == TagType::string) out.set(key, Tag::string(with_namespace(value.text())));
    }
    return out;
}

// A value for a field with a default, or nothing when it does not fit.
std::optional<Tag> fit(std::string_view key, const Tag& normal, const Tag& given) {
    if (numeric(normal)) return numeric(given) ? std::optional(as(normal.type(), given)) : std::nullopt;
    if (key == "Motion" || key == "Rotation") {
        if (given.type() != TagType::list || given.items().size() != normal.items().size()) return {};
        auto out = Tag::list(normal.element());
        for (std::size_t i = 0; i < given.items().size(); ++i) {
            const auto& n = given.items()[i];
            if (!numeric(n)) return {};
            auto value = as(TagType::double_, n).real();
            if (!std::isfinite(value)) value = 0;
            // Recorded: a faster axis stands still, a yaw keeps its rest
            // of a turn and a pitch ends at the vertical.
            if (key == "Motion") out.push(Tag::double_(std::abs(value) > 10 ? 0 : value));
            else out.push(Tag::float_(static_cast<float>(i ? std::clamp(value, -90., 90.) : std::fmod(value, 360.))));
        }
        return out;
    }
    if (given.type() != normal.type()) return {};
    return key == "VillagerData" ? saved_villager(normal, given) : given;
}
} // namespace

std::optional<Tag> saved_entity(std::string_view type, const Tag& data, int protocol) {
    static const Defaults all[]{load(saved_769, false), load(saved_772, true)};
    const auto& known = all[protocol == 772];
    std::string name(type);
    if (!name.contains(':')) name.insert(0, "minecraft:");
    const auto base = known.kinds.find(name);
    if (base == known.kinds.end() || data.type() != TagType::compound) return {};
    auto out = base->second;
    out.set("id", Tag::string(name));
    const auto number = [&](const char* key, std::int64_t usual) {
        const auto* field = data.find(key) ? data.find(key) : base->second.find(key);
        return field && numeric(*field) ? as(TagType::int_, *field).integer() : usual;
    };
    const std::int64_t slots = name == "minecraft:hopper_minecart" ? 5 : name.ends_with("llama") ? 3 * std::clamp<std::int64_t>(number("Strength", 1), 1, 5) :
                               name == "minecraft:donkey" || name == "minecraft:mule" ? 15 : 27;
    for (std::size_t i = 0; i < data.keys().size(); ++i) {
        const std::string_view key = data.keys()[i];
        const auto& given = data.items()[i];
        if (key == "id" || key == "Pos" || key == "Passengers") continue;
        // Only creatures know it. The others ignore it (vehicles/told).
        if (key == "NoAI" && !base->second.find("LeftHanded")) continue;
        if (const auto* normal = base->second.find(key)) {
            if (key == "Items" || key == "Inventory") {
                if (given.type() == TagType::list) out.set(std::string(key), held(given, key == "Items" ? slots : 0, protocol));
            } else if (auto value = fit(key, *normal, given)) out.set(std::string(key), std::move(*value));
            continue;
        }
        // 1.21.4 keeps equipment in lists of its own and does not know these.
        if (protocol == 769 && (key == "equipment" || key == "drop_chances")) continue;
        if (key == "Tags" && given.type() != TagType::list) continue;
        const auto extra = std::ranges::find(extras, key, &Extra::name);
        if (extra == std::end(extras)) continue;
        if (key == "active_effects") out.set(std::string(key), saved_effects(given));
        else if (key == "Offers") out.set(std::string(key), saved_offers(given));
        else if (extra->type == any) out.set(std::string(key), key == "Items" ? held(given, slots, protocol) : key == "equipment" || key == "HandItems" || key == "ArmorItems" ? counted(given) : given);
        else if (numeric(given)) out.set(std::string(key), as(extra->type, given));
    }
    return out;
}

namespace {
constexpr std::size_t max_party = 64;

Tag without(const Tag& from, std::string_view field) {
    auto out = Tag::compound();
    for (std::size_t i = 0; i < from.keys().size(); ++i)
        if (from.keys()[i] != field) out.set(from.keys()[i], from.items()[i]);
    return out;
}

// What hangs on a wall takes its place from the summon and its turn from the
// face. A painting that does not exist becomes the first one.
bool hang(Tag& saved, contracts::Vec3 at, std::int32_t protocol, const protocol::ComponentContext& components) {
    using enum contracts::Direction;
    const bool art = saved.find("id")->text() == "minecraft:painting";
    contracts::WallObject object;
    object.cell = contracts::block_of(at);
    const auto face = saved.find(art ? "facing" : "Facing")->integer();
    constexpr contracts::Direction sides[]{south, west, north, east}, all[]{down, up, north, south, west, east};
    if (face < 0 || face >= (art ? 4 : 6)) return false;
    object.face = art ? sides[face] : all[face];
    if (art) {
        const auto* variant = saved.find("variant");
        if (variant->type() != TagType::string || !components.painting) return false;
        object.hang(components.painting(variant->text()));
        const auto name = components.painting_name(object.painting());
        if (!name) return false;
        saved.set("variant", Tag::string(*name));
    }
    // Recorded: the block in the data never counts, however near it is.
    if (protocol == 769) {
        saved.set("TileX", Tag::int_(object.cell.x));
        saved.set("TileY", Tag::int_(object.cell.y));
        saved.set("TileZ", Tag::int_(object.cell.z));
    } else saved.set("block_pos", Tag::int_array({object.cell.x, object.cell.y, object.cell.z}));
    auto pos = Tag::list(TagType::double_), turn = Tag::list(TagType::float_);
    const auto center = object.center(art);
    for (const auto part : {center.x, center.y, center.z}) pos.push(Tag::double_(part));
    for (const auto part : {object.yaw(), object.pitch()}) turn.push(Tag::float_(part));
    saved.set("Pos", std::move(pos));
    saved.set("Rotation", std::move(turn));
    return true;
}

struct Loader {
    const contracts::VersionBundle& bundle;
    const protocol::ComponentContext& components;
    const gameplay::EntityOrigin& origin;
    contracts::Vec3 at;
    std::vector<gameplay::LoadedEntity> party{};

    [[nodiscard]] std::optional<gameplay::Entity> body_of(const Tag& saved) const {
        auto body = anvil::read_entity(bundle, components, origin.level, saved, origin.now, origin.player);
        if (!body || !storage::valid_components(*body)) return {};
        return std::move(*body);
    }

    // The official servers never refuse a summon for a tag. What a body here cannot hold is left out, and the rest stays:
    // the whole data, or all but one field, or field by field as much as can be read.
    [[nodiscard]] std::optional<gameplay::Entity> keep(const Tag& data, const Tag& saved, const Tag& normal) const {
        if (auto body = body_of(saved)) return body;
        constexpr std::size_t max_fields = 64; // each costs a reading
        std::vector<std::string> given;
        for (const auto& key : data.keys())
            if (key != "Pos" && key != "UUID" && saved.find(key) && given.size() < max_fields) given.push_back(key);
        const auto reset = [&](Tag from, const std::string& key) {
            const auto* usual = normal.find(key);
            if (!usual) return without(from, key);
            from.set(key, *usual);
            return from;
        };
        for (const auto& key : given)
            if (auto body = body_of(reset(saved, key))) return body;
        auto least = saved;
        for (const auto& key : given) least = reset(std::move(least), key);
        auto best = body_of(least);
        for (const auto& key : given) {
            if (!best) break;
            auto more = least;
            more.set(key, *saved.find(key));
            if (auto body = body_of(more)) {
                best = std::move(body);
                least = std::move(more);
            }
        }
        return best;
    }

    // What the official servers make of some fields of `data`, which `saved` holds already.
    void tidy(std::string_view kind, const Tag& data, Tag& saved, const Tag* before = nullptr) const {
        const auto id = saved.find("id")->text();
        if (const auto* stack = saved.find("Item"); id == "minecraft:item" && stack && stack->type() == TagType::compound) {
            // The item command grammar also accepts an unqualified id
            // and a single item without an explicit count.
            auto item = *stack;
            if (const auto* name = item.find("id"); name && name->type() == TagType::string && !name->text().contains(':'))
                item.set("id", Tag::string("minecraft:" + std::string(name->text())));
            // Recorded: a count that no stack can have becomes one.
            if (const auto* count = item.find("count"); !count || (numeric(*count) && (count->integer() < 1 || count->integer() > 99)))
                item.set("count", Tag::int_(1));
            const auto* stated = item.find("id");
            const auto known = stated && stated->type() == TagType::string ? gameplay::items::by_name(stated->text()) : std::nullopt;
            if (const auto* parts = item.find("components"); parts && known && *known) {
                auto saved_parts = saved_components(*parts, *known, bundle.protocol, components);
                if (saved_parts.keys().empty()) item = without(item, "components");
                else item.set("components", std::move(saved_parts));
            }
            saved.set("Item", std::move(item));
        }
        if (bundle.protocol == 769 && id.ends_with("item_frame")) { // the two fields exist only beside an item
            const bool filled = saved.find("Item");
            if (!filled) saved = without(without(saved, "ItemRotation"), "ItemDropChance");
            else {
                if (!saved.find("ItemRotation")) saved.set("ItemRotation", Tag::byte(0));
                if (!saved.find("ItemDropChance")) saved.set("ItemDropChance", Tag::float_(1));
            }
        }
        if (const auto* marker = saved.find("Marker"); marker && !marker->integer()) saved = without(saved, "Marker");
        if (const auto* offers = saved.find("Offers"); before && offers && offers->type() == TagType::compound)
            if (const auto* recipes = offers->find("Recipes"); !recipes || recipes->items().empty()) saved = without(saved, "Offers");
        if (id == "minecraft:chest_minecart") {
            const auto* items = saved.find("Items");
            if (items && items->type() == TagType::list && items->element() == TagType::compound) {
                auto named = Tag::list(TagType::compound);
                for (auto item : items->items()) {
                    if (const auto* name = item.find("id"); name && name->type() == TagType::string && !name->text().contains(':'))
                        item.set("id", Tag::string("minecraft:" + std::string(name->text())));
                    named.push(std::move(item));
                }
                saved.set("Items", std::move(named));
            }
        }
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto name = codec ? codec->type_id("minecraft:custom_name") : std::nullopt;
        for (const auto field : {"CustomName", "text"}) {
            // On 1.21.4 a text that cannot be read leaves the field as it was. Everything else that is no text clears it.
            const auto* text = data.find(field);
            if (!text || !name || ((bundle.protocol == 772 || text->type() == TagType::string) && item_metadata::text_value(*codec, *name, *text, components))) continue;
            const auto base = before && bundle.protocol == 769 && text->type() == TagType::string
                                  ? std::optional(*before) : saved_entity(kind, Tag::compound(), bundle.protocol);
            if (const auto* normal = base->find(field)) saved.set(field, *normal);
            else saved = without(saved, field);
        }
        if (const auto* tags = saved.find("Tags"); tags && tags->type() == TagType::list) {
            auto names = Tag::list(TagType::string); // each name once, and nothing but names
            for (const auto& entry : tags->items())
                if (const auto& name = protocol::nbt::list_element(entry); name.type() == TagType::string && std::ranges::find(names.items(), name) == names.items().end() &&
                    names.items().size() < 1024) names.push(name);
            saved.set("Tags", std::move(names));
        }
        if (id == "minecraft:falling_block")
            if (const auto* block = saved.find("BlockState"); block && block->type() == TagType::compound)
                if (const auto* name = block->find("Name"); name && name->type() == TagType::string && !name->text().contains(':')) {
                    auto full = *block;
                    full.set("Name", Tag::string("minecraft:" + std::string(name->text())));
                    saved.set("BlockState", std::move(full));
                }
        if (id == "minecraft:falling_block")
            if (const auto* block = saved.find("BlockState"); block && !enderman_data::carried(bundle.schema.content_release, *block)) {
                auto sand = Tag::compound(); // recorded for a block without a name
                sand.set("Name", Tag::string("minecraft:sand"));
                saved.set("BlockState", std::move(sand));
            }
    }

    // The body and its passengers, or why the summon as a whole is refused.
    std::expected<void, gameplay::OperationFault> add(std::string_view kind, const Tag& data, std::size_t vehicle) {
        using enum gameplay::OperationFault;
        if (party.size() == max_party) return std::unexpected(full);
        auto saved = saved_entity(kind, data, bundle.protocol);
        if (!saved) return std::unexpected(unsupported);
        const auto id = saved->find("id")->text();
        if (id == "minecraft:item")
            if (const auto* stack = saved->find("Item"); !stack || stack->type() != TagType::compound) return {};
        tidy(kind, data, *saved);
        if (id == "minecraft:chicken" && !data.find("EggLayTime"))
            saved->set("EggLayTime", Tag::int_(6000 + origin.draw(6000)));
        if (id == "minecraft:armadillo" && !data.find("scute_time"))
            saved->set("scute_time", Tag::int_(6000 + origin.draw(6000)));
        auto pos = Tag::list(TagType::double_);
        for (const auto part : {at.x, at.y, at.z}) pos.push(Tag::double_(part));
        saved->set("Pos", std::move(pos));
        if ((id.ends_with("item_frame") || id == "minecraft:painting") && !hang(*saved, at, bundle.protocol, components))
            return std::unexpected(unsupported);
        if (const auto* raid = saved->find("RaidId")) {
            // Recorded: nobody joins a raid that does not exist.
            if (origin.raid && origin.raid(static_cast<std::int32_t>(raid->integer()))) return std::unexpected(unsupported);
            saved = without(*saved, "RaidId");
        }
        const auto* chosen = data.find("UUID");
        const bool named = chosen && chosen->type() == TagType::int_array && chosen->array().size() == 4;
        if (!named) saved->set("UUID", Tag::int_array({0, 0, 0, static_cast<std::int32_t>(party.size() + 1)}));
        // A saved zombie holds the modifiers of its effects, which a command leaves out.
        if (id == "minecraft:zombie" && data.find("active_effects") && !data.find("attributes")) {
            std::vector<std::string> added;
            if (auto whole = anvil::undead::repair_zombie(*saved, bundle.protocol, added)) saved = std::move(whole);
        }
        const auto normal = *saved_entity(kind, Tag::compound(), bundle.protocol);
        auto body = keep(data, *saved, normal);
        if (!body) return std::unexpected(unsupported);
        if (!named) body->uuid = {};
        body->id = {};
        const auto own = party.size();
        party.push_back({std::move(*body), own ? vehicle : 0});
        const auto* riders = data.find("Passengers");
        if (!riders || riders->type() != TagType::list) return {};
        for (const auto& rider : riders->items()) {
            if (rider.type() != TagType::compound) continue;
            const auto* type = rider.find("id");
            // Without a known kind there is nobody to ride.
            if (!type || type->type() != TagType::string || !saved_entity(type->text(), rider, bundle.protocol)) continue;
            if (auto ok = add(type->text(), rider, own); !ok) return ok;
        }
        return {};
    }
};
} // namespace

namespace {
using Changed = std::set<std::string_view>;

// Without what the saved form of a lone entity leaves out.
gameplay::Entity alone(gameplay::Entity body) {
    namespace mounts = gameplay::detail::mounts;
    if (body.is_vehicle()) body.vehicle_ride().edit() = {};
    if (body.jockey().value) body.mob().edit_equipped().jockey = {};
    if (!body.aboard.read().seats.empty()) body.aboard.edit().seats.clear();
    if (body.kind == gameplay::EntityKind::pig && body.animal().pig.read().rider != contracts::PlayerKey{}) mounts::set_driver(body, {});
    if (gameplay::equipped_kind(body.kind) && mounts::rideable(body.kind)) body.mob().edit_equipped().riders = {};
    return body;
}

void sit_again(gameplay::Entity& body, const gameplay::Entity& live) {
    if (body.is_vehicle()) body.vehicle_ride() = live.vehicle_ride();
    if (live.jockey().value) body.mob().edit_equipped().jockey = live.jockey();
    if (body.kind == gameplay::EntityKind::pig && live.animal().pig.read().rider != contracts::PlayerKey{})
        gameplay::detail::mounts::set_driver(body, live.animal().pig.read().rider);
    if (gameplay::equipped_kind(body.kind) && gameplay::detail::mounts::rideable(body.kind))
        body.mob().edit_equipped().riders = live.mob().equipped().riders;
}

// Takes one field of a creature over. False for a field with more behind it.
template <class Body>
bool take(Body& to, const Body& from, std::string_view key) {
    if (key == "Rotation") to.yaw = from.yaw, to.pitch = from.pitch, to.head_yaw = from.head_yaw;
    else if (key == "Health") to.health = from.health;
    else if constexpr (requires { to.persistent; }) {
        if (key == "NoAI") to.no_ai = from.no_ai;
        else if (key == "NoGravity") to.no_gravity = from.no_gravity;
        else if (key == "PersistenceRequired") to.persistent = from.persistent;
        else if (key == "Silent") to.silent = from.silent;
        else if (key == "Invulnerable") to.invulnerable = from.invulnerable;
        else if (key == "Glowing") to.glowing = from.glowing;
        else return false;
    } else return false;
    return true;
}

std::uint8_t extra_flag(std::string_view key) {
    using gameplay::EntityExtras;
    return key == "Silent" ? EntityExtras::silent : key == "Glowing" ? EntityExtras::glowing :
           key == "Invulnerable" ? EntityExtras::invulnerable : key == "NoGravity" ? EntityExtras::weightless : 0;
}

// The live entity with the changed fields of `loaded`. What a saved form does not hold, such as the goals of a creature, goes
// on when every changed field can be taken over by itself.
gameplay::Entity changed_entity(const gameplay::Entity& live, gameplay::Entity loaded, const Changed& changed) {
    auto head = static_cast<const gameplay::EntityHeader&>(live);
    auto kept = live;
    bool whole{};
    for (const auto key : changed) {
        if (key == "Pos") head.position = loaded.position;
        else if (key == "Motion") head.velocity = loaded.velocity;
        else if (key == "Air") head.air = loaded.air;
        else if (key == "OnGround") head.on_ground = loaded.on_ground;
        else if (key == "TicksFrozen") head.frozen_ticks = loaded.frozen_ticks;
        else if (key == "FallDistance" || key == "fall_distance") head.fall_distance = loaded.fall_distance;
        else if (const auto flag = extra_flag(key); flag & gameplay::EntityExtras::kept(live.kind)) {
            auto& flags = head.extras.edit().flags;
            flags = static_cast<std::uint8_t>((flags & ~flag) | (loaded.extras.read().flags & flag));
        } else if (key == "Tags") {
            head.labels = loaded.labels;
            whole |= !kept.set_tags(loaded.tags());
        } else if (kept.has_ground_body()) whole |= !take(kept.hostile_mob(), loaded.hostile_mob(), key);
        else if (kept.undead_family()) whole |= !take(kept.undead(), loaded.undead(), key);
        else if (kept.fish_family()) whole |= !take(kept.fish(), loaded.fish(), key);
        else whole = true;
    }
    if (whole) {
        head.contact = loaded.contact;
        head.gateway_wait = loaded.gateway_wait;
        head.locator = loaded.locator;
        kept = std::move(loaded);
        sit_again(kept, live);
    }
    static_cast<gameplay::EntityHeader&>(kept) = head;
    return kept;
}

// A place, a speed or a turn as the official servers read it after an edit: what is no list of numbers becomes zero. 1.21.4
// asks for the exact kind of number and fills a short list up, 1.21.8 takes every number but no short list.
Tag vector_field(std::string_view key, const Tag* value, int protocol) {
    const bool turn = key == "Rotation";
    const std::size_t size = turn ? 2 : 3;
    const auto kind = turn ? TagType::float_ : TagType::double_;
    std::array<double, 3> parts{};
    if (value && value->type() == TagType::list) {
        const auto& items = value->items();
        const auto real = [](const Tag& item) { return item.type() == TagType::float_ || item.type() == TagType::double_; };
        const auto usable = [&](const Tag& item) {
            return item.type() == kind || (protocol != 769 && (real(item) || (item.type() >= TagType::byte_ && item.type() <= TagType::long_)));
        };
        if ((protocol == 769 || items.size() >= size) && std::ranges::all_of(items, usable))
            for (std::size_t i = 0; i < std::min(size, items.size()); ++i) parts[i] = real(items[i]) ? items[i].real() : static_cast<double>(items[i].integer());
    }
    if (key == "Motion")
        for (auto& part : parts)
            if (!(std::abs(part) <= 10)) part = 0;
    for (auto& part : parts)
        if (!std::isfinite(part)) part = 0;
    if (turn) parts[0] = std::fmod(parts[0], 360.), parts[1] = std::clamp(parts[1], -90., 90.);
    auto list = Tag::list(kind);
    for (std::size_t i = 0; i < size; ++i) list.push(turn ? Tag::float_(static_cast<float>(parts[i])) : Tag::double_(parts[i]));
    return list;
}

std::optional<Tag> network(const std::string& bytes) {
    protocol::Reader in(std::as_bytes(std::span(bytes)));
    auto tag = protocol::nbt::read_network(in);
    if (!tag || in.remaining() || tag->type() != TagType::compound) return {};
    return std::move(*tag);
}

std::expected<gameplay::EditedEntity, gameplay::OperationFault> edited(
    const contracts::VersionBundle& bundle, const protocol::ComponentContext& components, const contracts::EditEntity& op,
    const gameplay::Entity& live, const gameplay::EntityOrigin& origin) {
    using enum gameplay::OperationFault;
    const auto fields = network(op.fields);
    if (!fields) return std::unexpected(unsupported);
    const auto lone = alone(live);
    const auto before = anvil::write_entity(bundle, components, origin.level, {&lone});
    if (!before) return std::unexpected(unsupported);
    const auto kind = before->find("id")->text();
    const auto normal = saved_entity(kind, Tag::compound(), bundle.protocol);
    const auto given = saved_entity(kind, *fields, bundle.protocol);
    if (!normal || !given) return std::unexpected(unsupported);
    auto saved = *before;
    Changed changed;
    // The identity stays, and nobody takes a seat or leaves one.
    const auto fixed = [](std::string_view key) { return key == "UUID" || key == "id" || key == "Passengers"; };
    const auto put = [&](const std::string& key, const Tag* value) {
        changed.insert(key);
        if (value) saved.set(key, *value);
        else saved = without(saved, key);
    };
    const auto vector = [](std::string_view key) { return key == "Pos" || key == "Motion" || key == "Rotation"; };
    auto known = Tag::compound(); // the edit as far as this kind knows it
    for (std::size_t i = 0; i < fields->keys().size(); ++i) {
        const auto& key = fields->keys()[i];
        const auto& value = fields->items()[i];
        if (fixed(key)) continue;
        if (vector(key)) {
            const auto read = vector_field(key, &value, bundle.protocol);
            put(key, &read);
            if (key != "Pos") known.set(key, read);
            continue;
        }
        if (const auto* typed = given->find(key)) put(key, typed);
        else if (saved.find(key)) put(key, &value);
        else continue;
        known.set(key, value);
    }
    // Recorded: attributes outlive their removal, on 1.21.4 tags and effects do as well, on 1.21.8 the pose of a stand.
    const auto lasting = [&](std::string_view key) {
        return fixed(key) || key == "attributes" || (bundle.protocol == 772 ? key == "Pose" : key == "Tags" || key == "active_effects");
    };
    for (const auto& key : op.removed) {
        if (lasting(key) || !saved.find(key)) continue;
        if (vector(key)) {
            const auto zero = vector_field(key, nullptr, bundle.protocol);
            put(key, &zero);
        } else put(key, normal->find(key));
    }
    if (changed.empty()) return gameplay::EditedEntity{live};
    if (const auto* health = saved.find("Health"); changed.contains("Health") && normal->find("Health") && numeric(*health) &&
        as(TagType::float_, *health).real() <= 0) return gameplay::EditedEntity{live, kind != "minecraft:item"};
    const Loader loader{bundle, components, origin, live.position};
    loader.tidy(kind, known, saved, &*before);
    // Recorded: a dropped stack of an item that does not exist is gone.
    if (live.kind == gameplay::EntityKind::item && changed.contains("Item")) {
        const auto* stack = saved.find("Item");
        const auto* name = stack ? stack->find("id") : nullptr;
        if (!name || name->type() != TagType::string || name->text() == "minecraft:air" ||
            !protocol::ContentTables::for_protocol(bundle.protocol)->item_id(name->text()))
            return gameplay::EditedEntity{live, true};
    }
    auto body = loader.keep(known, saved, *before);
    if (!body || body->kind != live.kind) return std::unexpected(unsupported);
    return gameplay::EditedEntity{changed_entity(live, std::move(*body), changed)};
}
} // namespace

gameplay::EntityLoader entity_loader(const ServerData& data) {
    return {[&data](const contracts::VersionBundle& bundle, const contracts::SummonData& op, const gameplay::EntityOrigin& origin)
                -> std::expected<std::vector<gameplay::LoadedEntity>, gameplay::OperationFault> {
                const auto tag = network(op.data);
                if (!tag) return std::unexpected(gameplay::OperationFault::unsupported);
                Loader loader{bundle, data.components, origin, op.at};
                if (auto ok = loader.add(op.kind, *tag, 0); !ok) return std::unexpected(ok.error());
                return std::move(loader.party);
            },
            [&data](const contracts::VersionBundle& bundle, const contracts::EditEntity& op, const gameplay::Entity& live,
                    const gameplay::EntityOrigin& origin) { return edited(bundle, data.components, op, live, origin); }};
}

namespace {
// The official servers keep tags in a hash set of strings and write them in its order, which a list index can show.
void order_tags(Tag& data) {
    const auto* tags = data.find("Tags");
    if (!tags || tags->type() != TagType::list || tags->items().size() < 2) return;
    std::size_t buckets = 16;
    while (tags->items().size() > buckets / 4 * 3) buckets *= 2;
    const auto bucket = [&](const Tag& tag) {
        std::uint32_t hash{};
        for (const unsigned char c : tag.text()) hash = hash * 31 + c; // command tags are ASCII words
        return (hash ^ (hash >> 16)) & (buckets - 1);
    };
    auto names = tags->items();
    std::ranges::stable_sort(names, {}, bucket);
    auto sorted = Tag::list(TagType::string);
    for (auto& name : names) sorted.push(std::move(name));
    data.set("Tags", std::move(sorted));
}

std::optional<Tag> projected(const gameplay::Entity& body, std::string_view field, const contracts::VersionBundle& bundle,
                               const protocol::ComponentContext& components, const EntityReader& known,
                               const std::function<std::optional<gameplay::Entity>(contracts::EntityId)>& find) {
    const auto read = [&](const gameplay::Entity& e) -> std::optional<Tag> {
        const auto own = known(e, field);
        if (own && !e.extras.read().active() && (field.empty() || own->find(field))) {
            auto full = own; // the bases and modifiers of commands beside the list of the kind
            if (full->find("attributes") && !e.saved_attributes().entries().empty()) (void)anvil::own_attributes::write(*full, e);
            return full;
        }
        if (e.kind == gameplay::EntityKind::creeper || e.slime_family()) {
            // The save format of these is not written here yet.
            auto rest = Tag::compound();
            if (e.slime_family()) {
                rest.set("Size", Tag::int_(e.mob().slime.size - 1));
                rest.set("wasOnGround", Tag::boolean(e.mob().slime.was_on_ground));
            } else {
                const auto& c = e.creeper();
                rest.set("Fuse", Tag::short_(c.fuse));
                rest.set("ExplosionRadius", Tag::byte(static_cast<std::int8_t>(c.explosion_radius)));
                rest.set("ignited", Tag::boolean(c.ignited));
                if (c.powered || bundle.protocol == 772) rest.set("powered", Tag::boolean(c.powered));
            }
            if (rest.find(field)) return rest;
        }
        // Riders are written below, for every kind alike.
        const auto lone = alone(e);
        auto saved = anvil::write_entity(bundle, components, contracts::DimensionId::overworld, {&lone});
        if (!saved) return own;
        if (!saved->find("Invulnerable")) saved->set("Invulnerable", Tag::boolean(false)); // every kind shows it
        // Everything is there, so a field that is not does not exist.
        if (!field.empty() && !saved->find(field)) return Tag::compound();
        auto out = Tag::compound();
        for (std::size_t i = 0; i < saved->keys().size(); ++i)
            if (const auto& key = saved->keys()[i]; key != "id" && key != "Passengers") out.set(key, saved->items()[i]);
        return out;
    };
    auto root = field == "Passengers" ? std::optional(Tag::compound()) : read(body);
    if (!root || (!field.empty() && field != "Passengers")) return root;
    auto riders = Tag::list(TagType::compound);
    const auto add = [&](contracts::EntityId id) {
        const auto rider = id.value ? find(id) : std::nullopt;
        if (!rider) return;
        auto data = entity_data(*rider, {}, bundle, components, known, find);
        if (!data) return;
        data->set("id", Tag::string(std::string(gameplay::entity_kind_name(rider->kind))));
        riders.push(std::move(*data));
    };
    for (const auto rider : gameplay::detail::travel::riders(body)) add(rider);
    if (!riders.items().empty()) root->set("Passengers", std::move(riders));
    return root;
}
} // namespace

std::optional<Tag> entity_data(const gameplay::Entity& body, std::string_view field, const contracts::VersionBundle& bundle,
                               const protocol::ComponentContext& components, const EntityReader& known,
                               const std::function<std::optional<gameplay::Entity>(contracts::EntityId)>& find) {
    auto root = projected(body, field, bundle, components, known, find);
    if (root) order_tags(*root);
    return root;
}
} // namespace circuit::server
