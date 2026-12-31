// SPDX-License-Identifier: AGPL-3.0-only
#include "advancement_event.hpp"
#include <circuit/contracts/boat.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::server::advancement {
namespace {
using auth::Json;
using Kind = Json::Kind;
using contracts::ItemStack;
using contracts::Vec3;

// Keep unsupported input distinct from a predicate evaluating to false.
// Otherwise an inverted term can accidentally grant an advancement.
struct Unknown {};
void require(bool present) {
    if (!present) throw Unknown{};
}
template<class T>
const T& read(const T* value) {
    require(value != nullptr);
    return *value;
}
std::string_view text(const Json& value) {
    require(value.kind() == Kind::string);
    return value.as_string();
}
bool flag(const Json& value) {
    require(value.kind() == Kind::boolean);
    return value.as_bool();
}
double number(const Json& value) {
    require(value.kind() == Kind::number && std::isfinite(value.as_number()));
    return value.as_number();
}
std::string name(std::string_view id) {
    return (id.contains(':') ? "" : "minecraft:") + std::string(id);
}
bool is(std::string_view id, std::string_view local) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    return id == local;
}
template<class F>
bool fields(const Json& data, F matches) {
    require(data.kind() == Kind::object);
    for (const auto& [key, value] : data.members()) if (!matches(std::string_view(key), value)) return false;
    return true;
}
bool range(const Json& test, double n) {
    if (test.kind() == Kind::number) return n == number(test);
    return fields(test, [&](auto key, const auto& limit) {
        if (key == "min") return n >= number(limit);
        if (key == "max") return n <= number(limit);
        throw Unknown{};
    });
}
bool coordinates(const Json& test, Vec3 at, const Vec3* origin = nullptr) {
    if (origin) at = {std::abs(at.x - origin->x), std::abs(at.y - origin->y), std::abs(at.z - origin->z)};
    return fields(test, [&](auto key, const auto& limits) {
        if (key == "x") return range(limits, at.x);
        if (key == "y") return range(limits, at.y);
        if (key == "z") return range(limits, at.z);
        if (origin && key == "horizontal") return range(limits, std::hypot(at.x, at.z));
        if (origin && key == "absolute") return range(limits, std::hypot(at.x, at.y, at.z));
        throw Unknown{};
    });
}

template<class T, class F>
bool distinct(const Json& tests, std::span<const T> values, F accepts) {
    require(tests.kind() == Kind::array);
    if (tests.items().size() > values.size()) return false;
    std::vector<bool> taken(values.size());
    for (const auto& test : tests.items()) {
        std::size_t i = 0;
        while (i < values.size() && (taken[i] || !accepts(test, values[i]))) ++i;
        if (i == values.size()) return false;
        taken[i] = true;
    }
    return true;
}

bool effects(const Json& test, std::span<const gameplay::effects::Effect> active) {
    return fields(test, [&](auto id, const auto& predicate) {
        const auto index = gameplay::effects::id(id);
        require(index.has_value());
        const auto it = std::ranges::find(active, *index, &gameplay::effects::Effect::id);
        if (it == active.end() || it->levels.empty()) return false;
        const auto& level = it->levels.front();
        return fields(predicate, [&](auto key, const auto& value) {
            if (key == "amplifier") return range(value, level.amplifier);
            if (key == "duration") return range(value, level.duration == gameplay::effects::infinite ?
                                                        std::numeric_limits<int>::max() : level.duration);
            if (key == "ambient") return level.ambient == flag(value);
            if (key == "visible") return level.particles == flag(value);
            throw Unknown{};
        });
    });
}

class Matcher {
    const Event& event;
    bool tagged(std::string_view registry, std::string_view tag, std::string_view id) const {
        const auto* list = read(event.packs).tag(registry, name(tag));
        return std::ranges::find(read(list), id) != list->end();
    }
    bool resource(const Json& test, std::string_view registry, std::string_view id) const {
        require(!id.empty());
        if (test.kind() == Kind::array)
            return std::ranges::any_of(test.items(), [&](const Json& raw) { return name(text(raw)) == id; });
        auto key = text(test);
        if (key.starts_with('#')) return tagged(registry, key.substr(1), id);
        return name(key) == id;
    }
    bool item(const Json& test, const ItemStack& stack) const {
        if (stack.empty()) return false;
        return fields(test, [&](auto key, const auto& value) {
            if (key == "items") return resource(value, "item", read(gameplay::items::info(stack.item)).name);
            if (key == "count") return range(value, stack.count);
            if (key == "components" || key == "predicates")
                return fields(value, [&](auto type, const auto& expected) {
                    require(static_cast<bool>(event.component));
                    auto result = event.component(stack, type, expected, key == "predicates");
                    require(result.has_value());
                    return *result;
                });
            throw Unknown{};
        });
    }
    bool state(const Json& test, const Location& at) const {
        require(!at.block.empty());
        return fields(test, [&](auto field, const auto& value) {
            const auto it = at.state.find(field);
            if (it == at.state.end()) return false;
            if (value.kind() == Kind::boolean) return it->second == (flag(value) ? "true" : "false");
            if (value.kind() == Kind::number) {
                const auto n = number(value);
                require(n == std::trunc(n) && n >= -2147483648. && n <= 2147483647.);
                return it->second == std::to_string(static_cast<int>(n));
            }
            return it->second == text(value);
        });
    }
    bool location(const Json& test, const Location& at) const {
        return fields(test, [&](auto key, const auto& value) {
            if (key == "dimension") return resource(value, "dimension", at.dimension);
            if (key == "biomes") return resource(value, "worldgen/biome", at.biome);
            if (key == "structures") {
                require(at.structures_known);
                const auto selected = [&](std::string_view id) { return resource(value, "worldgen/structure", id); };
                if (std::ranges::any_of(at.structures, selected)) return true;
                require(!std::ranges::any_of(at.unresolved_structures, selected));
                return false;
            }
            if (key == "position") return coordinates(value, at.position);
            if (key == "smokey") {
                require(at.smokey.has_value());
                return flag(value) == *at.smokey;
            }
            if (key == "can_see_sky") {
                require(at.can_see_sky.has_value());
                return flag(value) == *at.can_see_sky;
            }
            if (key == "light") {
                require(at.light.has_value());
                return range(read(value.find("light")), *at.light);
            }
            if (key == "block" || key == "fluid") {
                return fields(value, [&](auto field, const auto& condition) {
                    if (field == "blocks" && key == "block") return resource(condition, "block", at.block);
                    if (field == "fluids" && key == "fluid") return resource(condition, "fluid", at.fluid);
                    if (field == "state" && key == "block") return state(condition, at);
                    throw Unknown{};
                });
            }
            throw Unknown{};
        });
    }
    bool entity(const Json& test, const Entity& actor) const {
        if (actor.type.empty()) return false;
        return fields(test, [&](auto key, const auto& value) {
            if (key == "type") return resource(value, "entity_type", actor.type);
            if (key == "location") return location(value, read(actor.location));
            if (key == "stepping_on") return actor.standing_on && location(value, *actor.standing_on);
            if (key == "vehicle") return actor.vehicle && entity(value, *actor.vehicle);
            if (key == "passenger") return actor.passenger && entity(value, *actor.passenger);
            if (key == "distance") return coordinates(value, read(actor.location).position, &read(read(event.player).location).position);
            if (key == "effects") return effects(value, actor.effects);
            if (key == "equipment") return fields(value, [&](auto slot, const auto& expected) {
                const auto it = actor.equipment.find(slot);
                require(it != actor.equipment.end());
                return item(expected, it->second);
            });
            if (key == "flags") return fields(value, [&](auto field, const auto& expected) {
                // Boarding a boat matches both age predicates (progress/event_facts).
                if (field == "is_baby" && std::ranges::find(contracts::boat_types, actor.type) != contracts::boat_types.end()) {
                    require(expected.kind() == Kind::boolean);
                    return true;
                }
                const auto it = actor.flags.find(field);
                require(it != actor.flags.end());
                return it->second == flag(expected);
            });
            if (key == "components") return fields(value, [&](auto field, const auto& expected) {
                const auto id = name(field);
                require(id.ends_with("/variant"));
                return actor.type == std::string_view(id).substr(0, id.size() - 8) &&
                    !actor.variant.empty() && name(text(expected)) == actor.variant;
            });
            if (key == "type_specific") return fields(value, [&](auto field, const auto& expected) {
                if (field == "type") {
                    // The data of these two are not named after their entity.
                    const auto kind = name(text(expected));
                    return actor.type == (kind == "minecraft:lightning" ? "minecraft:lightning_bolt" :
                                          kind == "minecraft:fishing_hook" ? "minecraft:fishing_bobber" : kind);
                }
                if (field == "variant") return !actor.variant.empty() && name(text(expected)) == actor.variant;
                if (field == "blocks_set_on_fire") {
                    require(actor.fires.has_value());
                    return range(expected, *actor.fires);
                }
                if (field == "looking_at") return actor.looking_at && entity(expected, *actor.looking_at);
                throw Unknown{};
            });
            throw Unknown{};
        });
    }
    const ItemStack& stack(std::string_view key) const {
        const auto it = event.items.find(key);
        require(it != event.items.end());
        return it->second;
    }
    bool term(const Json& test, const Entity* actor) const {
        auto condition = text(read(test.find("condition")));
        if (is(condition, "inverted")) return !term(read(test.find("term")), actor);
        if (is(condition, "any_of") || is(condition, "all_of")) {
            const auto& terms = read(test.find("terms"));
            require(terms.kind() == Kind::array);
            const bool all = is(condition, "all_of");
            for (const auto& part : terms.items()) if (term(part, actor) != all) return !all;
            return all;
        }
        if (is(condition, "block_state_property")) {
            const auto& at = read(event.location);
            return resource(read(test.find("block")), "block", at.block) &&
                   (!test.find("properties") || state(*test.find("properties"), at));
        }
        const auto& predicate = read(test.find("predicate"));
        if (is(condition, "entity_properties")) {
            require(is(text(read(test.find("entity"))), "this"));
            return entity(predicate, read(actor));
        }
        if (is(condition, "match_tool")) return item(predicate, stack("item"));
        if (is(condition, "location_check")) {
            const auto& center = read(event.location);
            const auto offset = [&](std::string_view axis) {
                const auto* v = test.find(axis);
                if (!v) return 0;
                const auto n = number(*v);
                require(n == std::trunc(n) && n >= -32768 && n <= 32767);
                return static_cast<int>(n);
            };
            const auto x = offset("offsetX"), y = offset("offsetY"), z = offset("offsetZ");
            if (!x && !y && !z) return location(predicate, center);
            require(static_cast<bool>(event.lookup));
            auto block = [](double coordinate, int offset) {
                const auto n = std::floor(coordinate) + offset;
                require(n >= -2147483648. && n <= 2147483647.);
                return static_cast<std::int32_t>(n);
            };
            const auto at = center.position;
            const auto near = event.lookup({block(at.x, x), block(at.y, y), block(at.z, z)});
            require(near.has_value());
            return location(predicate, *near);
        }
        throw Unknown{};
    }
    bool context(const Json& value, const Entity* actor) const {
        if (value.kind() == Kind::object)
            return actor ? entity(value, *actor) : location(value, read(event.location));
        require(value.kind() == Kind::array);
        for (const auto& condition : value.items()) if (!term(condition, actor)) return false;
        return true;
    }
    bool damage_type(const Json& predicate, const Damage& hit) const {
        return fields(predicate, [&](auto key, const auto& test) {
            if (key == "direct_entity") return hit.direct && entity(test, *hit.direct);
            if (key == "source_entity") return hit.source && entity(test, *hit.source);
            if (key == "tags") {
                require(test.kind() == Kind::array && !hit.type.empty());
                for (const auto& tag : test.items())
                    if (tagged("damage_type", text(read(tag.find("id"))), hit.type) != flag(read(tag.find("expected"))))
                        return false;
                return true;
            }
            throw Unknown{};
        });
    }
    bool damage(const Json& predicate, const Damage& hit) const {
        return fields(predicate, [&](auto key, const auto& test) {
            if (key == "type") return damage_type(test, hit);
            if (key == "dealt") return range(test, hit.dealt);
            if (key == "taken") return range(test, hit.taken);
            if (key == "blocked") return flag(test) == hit.blocked;
            if (key == "source_entity") return hit.source && entity(test, *hit.source);
            throw Unknown{};
        });
    }
    bool in_inventory(const Json& list) const {
        require(list.kind() == Kind::array);
        if (list.items().size() == 1) return item(list.items().front(), stack("item"));
        // Unlike a crafting ingredient, an inventory predicate does not
        // consume a stack. Multiple predicates can match the same one.
        for (const auto& expected : list.items()) {
            if (!std::ranges::any_of(event.inventory, [&](const auto& s) { return item(expected, s); })) return false;
        }
        return true;
    }
    bool slots(const Json& limits) const {
        unsigned full{}, empty{};
        for (const auto& stack : event.inventory) {
            if (stack.empty()) ++empty;
            else if (stack.count >= gameplay::items::max_stack(stack)) ++full;
        }
        return fields(limits, [&](auto key, const auto& limit) {
            if (key == "full") return range(limit, full);
            if (key == "empty") return range(limit, empty);
            if (key == "occupied") return range(limit, event.inventory.size() - empty);
            throw Unknown{};
        });
    }
public:
    explicit Matcher(const Event& facts) : event(facts) {}
    bool accepts(const Json& test) const {
        return fields(test, [&](auto key, const auto& value) {
            if (key == "player") return context(value, &read(event.player));
            if (key == "start_position") return location(value, read(event.start));
            if (key == "location") return context(value, nullptr);
            // A trigger that measures a distance of its own compares the number.
            if (const auto own = event.numbers.find("distance"); key == "distance" && own != event.numbers.end())
                return range(value, own->second);
            if (key == "distance") return coordinates(value, read(read(event.player).location).position, &read(event.start).position);
            if (key == "effects") return effects(value, event.effects);
            if (key == "killing_blow") return damage_type(value, read(event.damage));
            if (key == "damage") return damage(value, read(event.damage));
            if (key == "state") return state(value, read(event.location));
            if (key == "items") return in_inventory(value);
            if (key == "slots") return slots(value);
            if (key == "ingredients")
                return distinct(value, event.ingredients, [&](const auto& expected, const auto& part) { return item(expected, part); });
            if (key == "victims")
                return distinct(value, event.victims, [&](const auto& expected, const auto& victim) { return context(expected, &victim); });
            if (key == "bystander") {
                require(event.bystanders.has_value());
                return std::ranges::any_of(*event.bystanders, [&](const Entity& one) { return context(value, &one); });
            }
            if (const auto it = event.items.find(key); it != event.items.end()) return item(value, it->second);
            if (const auto it = event.ids.find(key); it != event.ids.end()) return name(text(value)) == it->second;
            if (const auto it = event.actors.find(key); it != event.actors.end()) return it->second && context(value, it->second);
            if (const auto it = event.numbers.find(key); it != event.numbers.end()) return range(value, it->second);
            throw Unknown{};
        });
    }
};
} // namespace

bool matches(const Json& conditions, const Event& event) {
    try {
        return Matcher(event).accepts(conditions);
    } catch (const Unknown&) {
        return false;
    }
}

std::vector<CriterionRef> eligible(const RecipeBook& book, const PlayerBook& player, const Event& event) {
    std::vector<CriterionRef> result;
    const auto it = book.events.find(event.trigger);
    if (!book.journal || it == book.events.end() || is(event.trigger, "impossible")) return result;
    for (const auto& ref : it->second) {
        const auto& criterion = book.advancements[ref.first].criteria[ref.second];
        if (criterion.kind != BookCriterion::Kind::never || player.done.contains(ref.first) ||
            player.acquired.contains(ref)) continue;
        if (!criterion.conditions || matches(*criterion.conditions, event)) result.push_back(ref);
    }
    return result;
}
} // namespace circuit::server::advancement
