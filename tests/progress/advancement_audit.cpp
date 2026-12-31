// SPDX-License-Identifier: AGPL-3.0-only
// Check the official definitions against the actual indexes and interpreter.
// A matching example tests the language of a criterion. It cannot establish
// that a live player can produce all those facts. Report missing facts apart.
#include "../support/check.hpp"
#include "../../src/server/advancement_event.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/reward_tables.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/items.hpp>
#include <deque>
#include <fstream>
#include <map>
#include <set>

namespace circuit::test {
namespace {
using auth::Json;
using contracts::BlockPos;
using contracts::ItemStack;
using Kind = server::BookCriterion::Kind;
namespace adv = server::advancement;

// Sources in RuleContext::credit, Sessions::play_criteria, the ordered
// sleep and construction records and the indexed recipe book.
const std::map<std::string_view, std::string_view> sources{
    {"allay_drop_item_on_block", "allay throws a gift"},
    {"avoid_vibration", "sensor hears a suppressed vibration"},
    {"bee_nest_destroyed", "player breaks an occupied nest or hive"},
    {"bred_animals", "animal birth or egg laying"},
    {"brewed_potion", "player takes a brewing stand bottle"},
    {"changed_dimension", "player changes dimension"},
    {"channeled_lightning", "Channeling trident strikes"},
    {"construct_beacon", "beacon gains levels"},
    {"consume_item", "player finishes consuming a stack"},
    {"crafter_recipe_crafted", "nearby crafter makes a recipe"},
    {"cured_zombie_villager", "zombie villager finishes conversion"},
    {"effects_changed", "player effect IDs or amplifiers change"},
    {"enchanted_item", "player buys an enchantment"},
    {"enter_block", "player intersects a block cell"},
    {"entity_hurt_player", "incoming hit or projectile block"},
    {"entity_killed_player", "lethal hit with an attacker"},
    {"fall_after_explosion", "first descent after explosion knockback"},
    {"fall_from_height", "player fall distance resets"},
    {"filled_bucket", "player fills a bucket"},
    {"fishing_rod_hooked", "reeling in a fishing loot stack"},
    {"hero_of_the_village", "raid victory credited to a hero"},
    {"impossible", "none (manual only)"},
    {"inventory_changed", "player inventory slot changes"},
    {"item_durability_changed", "item loses durability"},
    {"item_used_on_block", "held item answers block use"},
    {"kill_mob_near_sculk_catalyst", "catalyst hears a credited kill"},
    {"killed_by_arrow", "credited arrow kill"},
    {"levitation", "player turn with levitation"},
    {"lightning_strike", "nearby lightning bolt expires"},
    {"location", "every twentieth player turn"},
    {"nether_travel", "player returns from the Nether"},
    {"placed_block", "player places a block"},
    {"player_generates_container_loot", "player reveals container loot"},
    {"player_hurt_entity", "credited hit"},
    {"player_interacted_with_entity", "animal use, feeding or villager visit"},
    {"player_killed_entity", "credited lethal hit"},
    {"player_sheared_equipment", "player shears equipment off a mount or wolf"},
    {"recipe_crafted", "player takes crafting, stonecutting or smithing result"},
    {"recipe_unlocked", "recipe first enters the known set"},
    {"ride_entity_in_lava", "mount over lava on a player turn"},
    {"shot_crossbow", "crossbow discharge"},
    {"slept_in_bed", "player enters a bed"},
    {"slide_down_block", "airborne beside honey on a twentieth tick"},
    {"started_riding", "player acquires a vehicle"},
    {"summoned_entity", "player assembles a golem or wither"},
    {"tame_animal", "mount, wolf or parrot is tamed"},
    {"target_hit", "player projectile hits target block"},
    {"thrown_item_picked_up_by_entity", "creature picks up a player's throw"},
    {"thrown_item_picked_up_by_player", "player picks up another actor's throw"},
    {"tick", "recipe book tick"},
    {"used_totem", "totem prevents death"},
    {"using_item", "player turn with active hand use"},
    {"villager_trade", "player completes merchant trade"},
};

struct Row {
    std::string advancement, criterion, trigger;
    std::set<std::string> missing{};
    std::string error{};
};

std::string_view local(std::string_view key) {
    if (key.starts_with("minecraft:")) key.remove_prefix(10);
    return key;
}

const Json& member(const Json& node, std::string_view key) {
    const auto* field = node.find(key);
    require(field != nullptr, key);
    return *field;
}

double bound(const Json& value) {
    if (value.kind() == Json::Kind::number) return value.as_number();
    return member(value, value.find("min") ? "min" : "max").as_number();
}

// Construct a passing input from an official condition. Every input is
// checked by eligible(), including tags, component values and offsets.
// For alternatives, try each branch with its own blocks and neighbours.
struct Example {
    const server::ServerData& data;
    const protocol::ContentTables& tables;
    const protocol::ComponentCodec& codec;
    Row& row;
    std::size_t branch{}, branches{1};
    adv::Event event{row.trigger, &data.packs.value()};
    adv::Entity player{.type = "minecraft:player"};
    adv::Damage hit{};
    std::deque<adv::Entity> actors{};
    std::deque<adv::Location> places{};
    adv::Location here{}, start{};
    std::map<BlockPos, adv::Location> cells{};
    std::vector<adv::Entity> victims{}, bystanders{};
    std::vector<ItemStack> items{};
    std::vector<gameplay::effects::Effect> effects{};

    std::string_view choose(const Json& set, std::string_view registry) const {
        if (set.kind() == Json::Kind::array) return choose(set.items().at(0), registry);
        std::string_view name = set.as_string();
        if (!name.starts_with('#')) return name;
        const auto* tag = data.packs->tag(registry, name.substr(1));
        require(tag && !tag->empty(), name);
        return tag->front();
    }

    ItemStack item(const Json& test) const {
        if (const auto* parts = test.find("predicates")) {
            if (parts->find("minecraft:jukebox_playable"))
                return {gameplay::items::by_name("minecraft:music_disc_cat").value(), 1};
            require(parts->find("minecraft:enchantments"), "unknown partial item test");
            const auto tool = tables.protocol() == 772 ? "iron_pickaxe[enchantments={silk_touch:1}]" :
                                                         "iron_pickaxe[enchantments={levels:{silk_touch:1}}]";
            return server::item_argument(tool, tables, codec, data.components).value().stack;
        }
        if (const auto* whole = test.find("components"); whole && whole->find("minecraft:banner_patterns")) {
            const auto& book = *data.recipe_book;
            return book.advancements.at(book.advancement_ids.at(row.advancement)).display.value().icon;
        }
        return {gameplay::items::by_name(choose(member(test, "items"), "item")).value(), 1};
    }

    static void state(adv::Location& at, const Json* properties) {
        if (!properties) return;
        for (const auto& [key, value] : properties->members()) {
            if (value.kind() == Json::Kind::number) at.state[key] = std::to_string(static_cast<int>(bound(value)));
            else if (value.kind() == Json::Kind::boolean) at.state[key] = value.as_bool() ? "true" : "false";
            else at.state[key] = value.as_string();
        }
    }

    void location(adv::Location& at, const Json& test) {
        if (const auto* block = test.find("block")) {
            at.block = choose(member(*block, "blocks"), "block");
            state(at, block->find("state"));
        }
        if (const auto* pos = test.find("position")) at.position.y = bound(member(*pos, "y"));
        if (const auto* value = test.string("dimension")) at.dimension = *value;
        if (const auto* value = test.find("biomes")) at.biome = choose(*value, "worldgen/biome");
        if (const auto* value = test.find("structures")) {
            at.structures_known = true;
            at.structures.emplace_back(choose(*value, "worldgen/structure"));
        }
        if (const auto* value = test.find("smokey")) {
            row.missing.insert("location.smokey");
            at.smokey = value->as_bool();
        }
    }

    static void distance(adv::Location& at, const Json& test) {
        if (const auto* value = test.find("horizontal")) at.position.x = bound(*value);
        if (const auto* value = test.find("y")) at.position.y = bound(*value);
    }

    void entity(adv::Entity& actor, const Json& test, bool inverted = false) {
        if (const auto* value = test.find("type")) actor.type = choose(*value, "entity_type");
        auto& at = (&actor == &player) ? here : places.emplace_back();
        actor.location = &at;
        if (const auto* pos = test.find("location")) location(at, *pos);
        if (const auto* delta = test.find("distance")) distance(at, *delta);
        if (const auto* under = test.find("stepping_on")) {
            auto& ground = places.emplace_back();
            location(ground, *under);
            actor.standing_on = &ground;
        }
        if (const auto* flags = test.find("flags")) {
            for (const auto& [key, flag] : flags->members()) actor.flags[key] = flag.as_bool();
            if (local(row.trigger) == "player_interacted_with_entity" &&
                (actor.type == "minecraft:piglin" || actor.type == "minecraft:sniffer"))
                row.missing.insert("entity.flags.is_baby");
        }
        if (const auto* gear = test.find("equipment")) {
            for (const auto& [slot, stack] : gear->members()) {
                if (actor.type != "minecraft:player") row.missing.insert("entity.equipment." + slot);
                actor.equipment[slot] = inverted ? ItemStack{} : item(stack);
            }
        }
        if (const auto* properties = test.find("components")) {
            for (const auto& [key, variant] : properties->members()) {
                require(key.ends_with("/variant"), key);
                actor.type = std::string_view(key).substr(0, key.size() - 8);
                actor.variant = variant.as_string();
                row.missing.insert("entity.variant");
            }
        }
        if (const auto* specific = test.find("type_specific")) {
            if (const auto* variant = specific->string("variant")) {
                actor.type = member(*specific, "type").as_string();
                actor.variant = *variant;
                row.missing.insert("entity.variant");
            }
            if (const auto* fires = specific->find("blocks_set_on_fire")) actor.fires = static_cast<int>(bound(*fires));
            if (const auto* gaze = specific->find("looking_at")) {
                row.missing.insert("player.looking_at");
                auto& target = actors.emplace_back();
                entity(target, *gaze);
                actor.looking_at = &target;
            }
        }
        if (const auto* vehicle = test.find("vehicle")) {
            auto& mount = actors.emplace_back();
            entity(mount, *vehicle);
            actor.vehicle = &mount;
        }
        if (const auto* rider = test.find("passenger")) {
            row.missing.insert("vehicle.passenger");
            auto& other = actors.emplace_back();
            entity(other, *rider);
            actor.passenger = &other;
        }
    }

    void term(const Json& test, adv::Entity& actor, bool inverted = false) {
        const auto kind = local(member(test, "condition").as_string());
        if (kind == "entity_properties") entity(actor, member(test, "predicate"), inverted);
        else if (kind == "inverted") term(member(test, "term"), actor, !inverted);
        else if (kind == "match_tool") event.items["item"] = item(member(test, "predicate"));
        else if (kind == "block_state_property") {
            here.block = member(test, "block").as_string();
            state(here, test.find("properties"));
        } else if (kind == "location_check") {
            const auto offset = [&](std::string_view axis) {
                return test.find(axis) ? static_cast<int>(bound(member(test, axis))) : 0;
            };
            const BlockPos pos{offset("offsetX"), offset("offsetY"), offset("offsetZ")};
            location(pos == BlockPos{} ? here : cells[pos], member(test, "predicate"));
        } else if (kind == "all_of") {
            for (const auto& part : member(test, "terms").items()) term(part, actor);
        } else if (kind == "any_of") {
            const auto& parts = member(test, "terms").items();
            branches = parts.size();
            term(parts.at(branch), actor);
        } else require(false, kind);
    }

    void actor(adv::Entity& who, const Json& context) {
        for (const auto& part : context.items()) term(part, who);
    }

    void damage_type(const Json& type) {
        if (const auto* tags = type.find("tags")) {
            const auto* types = data.packs->resources("damage_type");
            require(types != nullptr, "damage types");
            for (const auto& [id, _] : *types) {
                if (std::ranges::all_of(tags->items(), [&](const Json& tag) {
                    const auto* group = data.packs->tag("damage_type", member(tag, "id").as_string());
                    return group && std::ranges::contains(*group, id) == member(tag, "expected").as_bool();
                })) {
                    hit.type = id;
                    break;
                }
            }
        }
        if (const auto* direct = type.find("direct_entity")) {
            auto& other = actors.emplace_back();
            entity(other, *direct);
            hit.direct = &other;
        }
        event.damage = &hit;
    }

    void prepare(const Json& conditions) {
        player.location = &here;
        event.player = &player;
        event.location = &here;
        event.lookup = [&](BlockPos pos) -> std::optional<adv::Location> {
            if (const auto it = cells.find(pos); it != cells.end()) return it->second;
            return adv::Location{.block = "minecraft:air"};
        };
        event.component = [&](const ItemStack& stack, std::string_view name, const Json& expected, bool partial)
                -> std::optional<bool> {
            const auto check = server::compile_component_test(name, expected, partial, *data.game, *data.packs,
                                                               tables, codec, data.components);
            return check ? std::optional{check(stack)} : std::nullopt;
        };
        for (const auto& [key, value] : conditions.members()) {
            if (key == "player" || key == "location") actor(player, value);
            else if (key == "item" || key == "fired_from_weapon") event.items[key] = item(value);
            else if (key == "items" || key == "ingredients") {
                for (const auto& part : value.items()) items.push_back(item(part));
                if (key == "ingredients") event.ingredients = items;
                else {
                    event.inventory = items;
                    if (items.size() == 1) event.items["item"] = items.front();
                }
            } else if (key == "damage") {
                if (const auto* blocked = value.find("blocked")) hit.blocked = blocked->as_bool();
                if (const auto* dealt = value.find("dealt")) hit.dealt = bound(*dealt);
                damage_type(member(value, "type"));
            } else if (key == "killing_blow") damage_type(value);
            else if (key == "start_position") {
                event.start = &start;
            } else if (key == "distance") {
                distance(start, value);
                event.start = &start;
            } else if (key == "victims") {
                for (const auto& part : value.items()) actor(victims.emplace_back(), part);
                if (victims.size() > 1) row.missing.insert("arrow.multiple_victims");
                event.victims = victims;
            } else if (key == "bystander") {
                actor(bystanders.emplace_back(), value);
                event.bystanders = bystanders;
            } else if (key == "effects") {
                for (const auto& [name, _] : value.members()) effects.push_back({gameplay::effects::id(name).value(), {{0, 1}}});
                event.effects = effects;
            } else if (key == "entity" || key == "parent" || key == "partner" || key == "child" ||
                       key == "cause" || key == "source" || key == "projectile" || key == "lightning") {
                if (key == "parent" || key == "partner") row.missing.insert("breeding.parents");
                if (key == "source") row.missing.insert("effects.source");
                auto& who = actors.emplace_back();
                if (key == "projectile") who.type = "minecraft:arrow";
                if (key == "lightning") who.type = "minecraft:lightning_bolt";
                actor(who, value);
                if (key == "child" && who.type == "minecraft:cat") row.missing.insert("breeding.kitten");
                if (local(row.trigger) == "tame_animal" && who.type == "minecraft:cat") row.missing.insert("taming.cat");
                event.actors[key] = &who;
            } else if (key == "num_bees_inside" || key == "level" || key == "signal_strength" || key == "unique_entity_types") {
                event.numbers[key] = bound(value);
                if (key == "unique_entity_types" && bound(value) > 1) row.missing.insert("arrow.multiple_victims");
            } else if (key == "recipe_id" || key == "block" || key == "to" || key == "loot_table") {
                event.ids[key] = value.as_string();
                if (key == "loot_table" && value.as_string().starts_with("minecraft:archaeology/"))
                    row.missing.insert("archaeology.loot_table");
                if (key == "recipe_id" && local(row.trigger) == "recipe_crafted" &&
                    std::ranges::contains(data.game->special, value.as_string(), &gameplay::recipes::Special::id))
                    row.missing.insert("recipe.special");
            } else require(false, key);
        }
        // The high fall needs both endpoints and a minimum difference.
        if (const auto* pos = conditions.find("start_position")) {
            location(start, *pos);
            if (const auto* delta = conditions.find("distance"))
                start.position.y = std::max(start.position.y, here.position.y + bound(member(*delta, "y")));
        }
    }
};

void probe(const server::ServerData& data, const contracts::VersionBundle& bundle, server::CriterionRef ref, Row& row) {
    const auto& book = *data.recipe_book;
    const auto& c = book.advancements.at(ref.first).criteria.at(ref.second);
    require(c.name == row.criterion && c.event == row.trigger, "criterion lost or renamed");
    server::PlayerBook player;
    const auto indexed = [&](const auto& refs) { require(std::ranges::contains(refs, ref), "not indexed"); };
    switch (c.kind) {
    case Kind::tick: indexed(book.on_tick); break;
    case Kind::in_water:
        require(c.conditions && member(*c.conditions, "block").as_string() == "minecraft:water", "wrong water index");
        indexed(book.in_water);
        break;
    case Kind::inventory_changed:
        require(c.conditions && !c.items.empty(), "no item can trigger this criterion");
        for (const auto id : c.items) {
            indexed(book.by_item.at(id));
            adv::Event event{c.event, &data.packs.value()};
            event.items["item"] = {id, 1};
            require(adv::matches(*c.conditions, event), "index and inventory predicate disagree");
        }
        indexed(server::inventory_criteria(book, player, c.items, 1));
        break;
    case Kind::slots_occupied:
        indexed(server::inventory_criteria(book, player, {}, c.occupied));
        require(!std::ranges::contains(server::inventory_criteria(book, player, {}, c.occupied - 1), ref), "below threshold");
        break;
    case Kind::recipe_unlocked:
        require(c.conditions && book.recipes.at(c.recipe).id == member(*c.conditions, "recipe").as_string(), "wrong recipe index");
        indexed(book.by_recipe.at(c.recipe));
        server::award(book, player, std::array{c.recipe});
        require(player.acquired.contains(ref), "recipe did not unlock its advancement");
        break;
    case Kind::never: {
        indexed(book.events.at(c.event));
        if (c.event == "minecraft:impossible") {
            require(adv::eligible(book, player, {c.event}).empty(), "automatic impossible criterion");
            return;
        }
        if (c.conditions && !c.conditions->members().empty())
            require(!adv::matches(*c.conditions, {c.event}), "accepted without any facts");
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.schema.component_schema);
        std::size_t branches = 1;
        for (std::size_t branch = 0; branch < branches; ++branch) {
            Example sample{data, tables, codec, row, branch};
            if (c.conditions) sample.prepare(*c.conditions);
            branches = sample.branches;
            require(std::ranges::contains(adv::eligible(book, player, sample.event), ref),
                    std::format("unmatched example, branch {}", branch));
        }
        break;
    }
    }
    server::trigger(book, player, {ref});
    require(player.acquired.contains(ref), "progress lost");
    const auto before = player;
    require(server::trigger(book, player, {ref}).empty() && player == before, "repeat grant changed progress or rewards");
}

// Walk the pack, not just the compiled book. A refused definition or
// criterion must still have a row. Keep only the results for the named
// trigger cases, so both packs need loading just once per test process.
const std::vector<Row>& audit(const char* version, const char* jar) {
    static std::map<std::string_view, std::vector<Row>> results;
    if (const auto it = results.find(version); it != results.end()) return it->second;
    const auto& bundle = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
    const auto data = server::load_server_data(bundle, {jar, {}}).value();
    const auto* all = data.packs->resources("advancement");
    require(all && !all->empty() && data.recipe_book && data.recipe_book->journal, version);
    const auto& book = *data.recipe_book;
    std::vector<Row> rows;
    for (const auto& [id, text] : *all) {
        const auto node = Json::parse(text).value();
        const auto& criteria = member(node, "criteria").members();
        require(!criteria.empty(), id);
        for (const auto& [name, criterion] : criteria) {
            auto& row = rows.emplace_back(id, name, member(criterion, "trigger").as_string());
            try {
                const auto a = book.advancement_ids.at(id);
                const auto& loaded = book.advancements.at(a).criteria;
                require(loaded.size() == criteria.size(), "compiled criterion count differs");
                const auto it = std::ranges::find(loaded, name, &server::BookCriterion::name);
                require(it != loaded.end(), "criterion dropped");
                require(it->conditions.has_value() == (criterion.find("conditions") != nullptr), "conditions dropped");
                probe(data, bundle, {a, it - loaded.begin()}, row);
            } catch (const std::exception& error) {
                row.error = error.what();
            }
        }
    }
    return results.emplace(version, std::move(rows)).first->second;
}

constexpr std::pair<const char*, const char*> releases[]{
    {"java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4"}, {"java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8"}};

CIRCUIT_TEST("official advancement criterion audit") {
    std::ofstream report;
    if (const auto* path = std::getenv("CIRCUIT_ADVANCEMENT_REPORT"); path && *path) {
        report.open(path);
        require(report.is_open(), path);
        report << "version\tadvancement\tcriterion\ttrigger\tknown\tconditions_understood\tevent\tmissing_facts\terror\n";
    }
    for (const auto& [version, variable] : releases) {
        const auto* jar = official_jar(variable);
        if (!jar) continue;
        const auto& rows = audit(version, jar);
        std::set<std::string> names, triggers, gaps;
        std::map<std::string, std::set<std::string>> affected;
        for (const auto& row : rows) {
            names.insert(row.advancement);
            triggers.insert(row.trigger);
            const auto source = sources.find(local(row.trigger));
            const bool known = row.trigger.starts_with("minecraft:") && source != sources.end();
            if (!known || !row.error.empty() || !row.missing.empty()) gaps.insert(row.advancement);
            if (!known) note_fault("unknown trigger", row.trigger);
            if (!row.error.empty()) note_fault(row.error, row.advancement + "/" + row.criterion);
            if (!report.is_open()) continue;
            report << version << '\t' << row.advancement << '\t' << row.criterion << '\t' << row.trigger << '\t'
                   << (known ? "yes" : "no") << '\t' << (row.error.empty() ? "yes" : "no") << '\t'
                   << (known ? source->second : "none") << '\t';
            for (const auto& gap : row.missing) {
                if (gap != *row.missing.begin()) report << ',';
                report << gap;
                affected[gap].insert(row.advancement);
            }
            report << '\t' << row.error << '\n';
        }
        if (report.is_open()) {
            std::cout << std::format("{}: {} advancements, {} criteria, {} triggers, {} advancements with gaps\n",
                                     version, names.size(), rows.size(), triggers.size(), gaps.size());
            std::vector<std::pair<std::size_t, std::string>> ranked;
            for (const auto& [gap, ids] : affected) ranked.emplace_back(ids.size(), gap);
            std::ranges::sort(ranked, std::greater{});
            for (const auto& [count, gap] : ranked) std::cout << "  " << count << " " << gap << '\n';
        }
    }
    if (report.is_open()) {
        report.close();
        require(report.good(), "writing advancement report");
    }
}
} // namespace

void add_advancement_cases(Suite& suite) {
    for (const auto& [name, _] : sources) {
        suite.run("official advancement trigger " + std::string(name), [trigger = name] {
            for (const auto& [version, variable] : releases) {
                const auto* jar = official_jar(variable);
                if (!jar) continue;
                bool found{};
                for (const auto& row : audit(version, jar)) {
                    if (local(row.trigger) != trigger) continue;
                    found = true;
                    require(row.error.empty(), std::format("{} {} {}: {}", version, row.advancement, row.criterion, row.error));
                }
                require(found == (trigger != "player_sheared_equipment" || std::string_view(version) == "java-1.21.8"), version);
            }
        });
    }
}

} // namespace circuit::test
