// SPDX-License-Identifier: AGPL-3.0-only
#include "recipe_compiler.hpp"
#include "reward_program.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <format>
#include <set>
#include <utility>

namespace circuit::server {
namespace {
using auth::Json;
namespace recipes = gameplay::recipes;

// A recipe the target version would refuse; the reason names the part.
struct Invalid {
    std::string reason;
};
[[noreturn]] void invalid(std::string reason) { throw Invalid{std::move(reason)}; }

// A valid recipe the rules do not craft yet.
struct NotCrafted {
    std::string reason;
};

std::string with_namespace(std::string_view id) {
    return id.find(':') == std::string_view::npos ? "minecraft:" + std::string(id) : std::string(id);
}

// The recipes whose behavior is code of the target version: they name only
// their type (minecraft.wiki "Recipe").
constexpr std::array<std::string_view, 12> special_types{
    "minecraft:crafting_special_armordye",     "minecraft:crafting_special_bannerduplicate", "minecraft:crafting_special_bookcloning",
    "minecraft:crafting_special_firework_rocket", "minecraft:crafting_special_firework_star",
    "minecraft:crafting_special_firework_star_fade", "minecraft:crafting_special_mapcloning",
    "minecraft:crafting_special_mapextending", "minecraft:crafting_special_repairitem",
    "minecraft:crafting_special_shielddecoration", "minecraft:crafting_special_tippedarrow", "minecraft:crafting_decorated_pot"};
// Data pack format of 1.21.5, whose transmute results and trims changed.
constexpr std::int32_t format_1_21_5 = 71;

// A category, a count, a cooking time or an amount of experience that is none
// counts as absent (tests/fixtures/commands/talk_recipes-*.txt).
class Compiler {
public:
    Compiler(const data::DataPacks& packs, const contracts::VersionBundle& bundle, const std::vector<RegistryEntries>& registries)
        : packs_(packs), bundle_(bundle), registries_(registries), tables_(protocol::ContentTables::for_protocol(bundle.protocol)),
          components_(protocol::ComponentCodec::for_protocol(bundle.schema.component_schema)),
          context_(component_context(bundle, registries)) {}

    // Checks one recipe; returns the crafting recipe the rules match, if any.
    std::optional<recipes::Recipe> recipe(const std::string& id, const Json& j, std::string& type) {
        if (j.kind() != Json::Kind::object) invalid("not an object");
        const auto* t = j.string("type");
        if (!t) invalid("no type");
        type = with_namespace(*t);
        recipes::Recipe r;
        r.id = id;
        if (type == "minecraft:crafting_shaped") {
            optional_string(j, "group");
            shaped(j, r);
            r.result = result(j.find("result"));
            return r;
        }
        if (type == "minecraft:crafting_shapeless") {
            optional_string(j, "group");
            r.kind = recipes::Recipe::Kind::shapeless;
            const auto* list = j.find("ingredients");
            if (!list || list->kind() != Json::Kind::array) invalid("no ingredients");
            if (list->items().empty() || list->items().size() > 9) invalid("1 to 9 ingredients");
            for (const auto& i : list->items()) r.ingredients.push_back(ingredient(&i));
            r.result = result(j.find("result"));
            return r;
        }
        if (type == "minecraft:crafting_transmute") {
            optional_string(j, "group");
            r.kind = recipes::Recipe::Kind::transmute;
            r.ingredients.push_back(ingredient(j.find("input")));
            r.ingredients.push_back(ingredient(j.find("material")));
            // An item id before 1.21.5, then also a stack template.
            const auto* res = j.find("result");
            if (bundle_.schema.data_pack_format >= format_1_21_5) {
                // The id alone names one item.
                if (res && res->kind() == Json::Kind::string) r.result = {item(res->as_string()), 1};
                else r.result = result(res);
            } else {
                if (!res || res->kind() != Json::Kind::string) invalid("result is not an item id");
                r.result = {item(res->as_string()), 1};
            }
            return r;
        }
        if (std::ranges::find(special_types, type) != special_types.end()) {
            using Kind = gameplay::recipes::Special::Kind;
            static constexpr std::array<std::pair<std::string_view, Kind>, 12> made{{
                {"minecraft:crafting_special_repairitem", Kind::repair_item}, {"minecraft:crafting_special_armordye", Kind::armor_dye},
                {"minecraft:crafting_special_bannerduplicate", Kind::banner_duplicate},
                {"minecraft:crafting_special_shielddecoration", Kind::shield_decoration},
                {"minecraft:crafting_special_firework_rocket", Kind::firework_rocket},
                {"minecraft:crafting_special_firework_star", Kind::firework_star},
                {"minecraft:crafting_special_firework_star_fade", Kind::firework_star_fade},
                {"minecraft:crafting_special_bookcloning", Kind::book_cloning}, {"minecraft:crafting_special_mapcloning", Kind::map_cloning},
                {"minecraft:crafting_special_mapextending", Kind::map_extending},
                {"minecraft:crafting_special_tippedarrow", Kind::tipped_arrow}, {"minecraft:crafting_decorated_pot", Kind::decorated_pot}}};
            const auto it = std::ranges::find(made, type, &std::pair<std::string_view, Kind>::first);
            if (it == made.end()) throw NotCrafted{"special recipe"};
            if (special_) special_->push_back({it->second, std::string(id)});
            return std::nullopt;
        }
        if (type == "minecraft:smelting" || type == "minecraft:blasting" || type == "minecraft:smoking" || type == "minecraft:campfire_cooking") {
            optional_string(j, "group");
            gameplay::recipes::Cooking c;
            c.id = std::string(id);
            c.kind = type == "minecraft:smelting" ? gameplay::recipes::Cooking::Kind::smelting
                   : type == "minecraft:blasting" ? gameplay::recipes::Cooking::Kind::blasting
                   : type == "minecraft:smoking" ? gameplay::recipes::Cooking::Kind::smoking : gameplay::recipes::Cooking::Kind::campfire;
            c.ingredient = ingredient(j.find("ingredient"));
            c.result = result(j.find("result"));
            if (const auto* xp = j.find("experience"); xp && xp->kind() == Json::Kind::number) c.experience = static_cast<float>(std::clamp<double>(xp->as_number(), -FLT_MAX, FLT_MAX));
            c.time = c.kind == gameplay::recipes::Cooking::Kind::smelting ? 200 : 100;
            if (const auto* time = j.find("cookingtime"); time && time->kind() == Json::Kind::number && std::abs(time->as_number()) <= INT32_MAX)
                c.time = static_cast<std::int32_t>(time->as_number());
            if (cooking_) cooking_->push_back(std::move(c));
            return std::nullopt;
        }
        if (type == "minecraft:stonecutting") {
            optional_string(j, "group");
            gameplay::recipes::Stonecutting c;
            c.id = std::string(id);
            c.ingredient = ingredient(j.find("ingredient"));
            c.result = result(j.find("result"));
            if (stonecutting_) stonecutting_->push_back(std::move(c));
            return std::nullopt;
        }
        if (type == "minecraft:smithing_transform" || type == "minecraft:smithing_trim") {
            // A transformation needs neither template nor addition. Before
            // 1.21.5 no part is needed, since then a trim needs all.
            const bool modern = bundle_.schema.data_pack_format >= format_1_21_5, trims = type == "minecraft:smithing_trim";
            const auto part = [&](const char* name, bool needed) {
                const auto* given = j.find(name);
                return given || needed ? ingredient(given) : recipes::Ingredient{};
            };
            const auto taken = part("template", modern && trims);
            const auto added = part("addition", modern && trims);
            const auto base = part("base", modern);
            gameplay::recipes::Smithing s;
            s.id = std::string(id);
            if (j.find("template")) s.template_item = taken;
            if (j.find("addition")) s.addition = added;
            s.base = base;
            if (!trims) {
                s.result = result(j.find("result"));
            } else {
                s.kind = gameplay::recipes::Smithing::Kind::trim;
            }
            const auto* drawn = trims && modern ? j.find("pattern") : nullptr;
            if (trims && modern && !drawn) invalid("no trim pattern");
            if (drawn && drawn->kind() == Json::Kind::string) {
                const auto pattern = with_namespace(drawn->as_string());
                if (!registry_index(registries_, "minecraft:trim_pattern", pattern)) invalid("unknown trim pattern");
                s.pattern = pattern;
            } else if (drawn && !(drawn->kind() == Json::Kind::object && drawn->string("asset_id") && drawn->find("description"))) invalid("trim pattern");
            // A valid recipe's items join the property sets.
            const auto add = [](std::vector<std::uint16_t>* to, const recipes::Ingredient& i) {
                if (to) to->insert(to->end(), i.items.begin(), i.items.end());
            };
            add(smithing_template_, taken);
            add(smithing_addition_, added);
            add(smithing_base_, base);
            if (!j.find("base")) throw NotCrafted{"smithing without a base"};
            if (drawn && s.pattern.empty()) throw NotCrafted{"trim pattern inside a recipe"};
            if (smithing_) smithing_->push_back(std::move(s));
            return std::nullopt;
        }
        invalid(std::format("unknown type {}", type));
    }

private:
    static void optional_string(const Json& j, std::string_view key) {
        if (const auto* v = j.find(key); v && v->kind() != Json::Kind::string) invalid(std::format("{} is not a string", key));
    }
    // An item of the version's registry, other than air.
    std::uint16_t item(std::string_view name) const {
        const auto full = with_namespace(name);
        if (full == "minecraft:air") invalid("air");
        const auto id = tables_->item_id(full) ? gameplay::items::by_name(full) : std::nullopt;
        if (!id) invalid("unknown item");
        return *id;
    }

    // An item id, an item tag ("#minecraft:planks") or a list of item ids.
    recipes::Ingredient ingredient(const Json* j) const {
        if (!j) invalid("missing ingredient");
        recipes::Ingredient out;
        if (j->kind() == Json::Kind::string) {
            const auto& v = j->as_string();
            if (v.starts_with('#')) {
                const auto* tag = packs_.tag("item", v.substr(1));
                if (!tag) invalid("unknown item tag");
                for (const auto& n : *tag) out.items.push_back(item(n));
            } else {
                out.items.push_back(item(v));
            }
        } else if (j->kind() == Json::Kind::array) {
            if (j->items().empty()) invalid("empty ingredient list");
            for (const auto& v : j->items()) {
                if (v.kind() != Json::Kind::string || v.as_string().starts_with('#')) invalid("ingredient list entry");
                out.items.push_back(item(v.as_string()));
            }
        } else {
            invalid("ingredient form");
        }
        std::ranges::sort(out.items);
        const auto [first, last] = std::ranges::unique(out.items);
        out.items.erase(first, last);
        return out;
    }

    // A stack template: {"id": ..., "count": 1-99, "components": {...}}.
    contracts::ItemStack result(const Json* j) {
        if (!j || j->kind() != Json::Kind::object) invalid("no result");
        const auto* id = j->string("id");
        if (!id) invalid("result without an id");
        contracts::ItemStack out{item(*id), 1};
        if (const auto* count = j->find("count")) {
            if (count->kind() == Json::Kind::number && count->as_number() >= 1 && count->as_number() < 100)
                out.count = static_cast<std::uint8_t>(count->as_number());
        }
        if (const auto* components = j->find("components")) {
            if (!components_) throw NotCrafted{"result components"};
            static const gameplay::GameData none; // values of components need no rules
            rewards::Compiler values{packs_, *tables_, *components_, context_, none};
            try {
                if (!rewards::change_components(*values.kit(), out, values.component_changes(*components))) invalid("result components do not go together");
            } catch (const rewards::Invalid& e) {
                invalid("result: " + e.reason);
            } catch (const rewards::Unavailable&) {
                throw NotCrafted{"result components"};
            }
        }
        if (out.count > gameplay::items::max_stack(out)) invalid("result count above the item's stack size");
        if (!out.components.empty() || out.damage) made_ = out;
        return out;
    }

    void shaped(const Json& j, recipes::Recipe& r) const {
        const auto* pattern = j.find("pattern");
        const auto* key = j.find("key");
        if (!pattern || pattern->kind() != Json::Kind::array || !key || key->kind() != Json::Kind::object) invalid("no pattern or key");
        const auto& rows = pattern->items();
        if (rows.empty() || rows.size() > 3) invalid("1 to 3 pattern rows");
        std::vector<std::string> grid;
        for (const auto& row : rows) {
            if (row.kind() != Json::Kind::string || row.as_string().empty() || row.as_string().size() > 3) invalid("pattern row");
            if (!grid.empty() && row.as_string().size() != grid.front().size()) invalid("pattern rows of different widths");
            grid.push_back(row.as_string());
        }
        std::map<char, recipes::Ingredient> symbols;
        for (const auto& [symbol, value] : key->members()) {
            if (symbol.size() != 1 || symbol == " ") invalid("key symbol");
            symbols.emplace(symbol[0], ingredient(&value));
        }
        std::set<char> used;
        for (const auto& row : grid)
            for (const char c : row) {
                if (c == ' ') continue;
                if (!symbols.contains(c)) invalid("pattern symbol without a key");
                used.insert(c);
            }
        if (used.size() != symbols.size()) invalid("key symbol not in the pattern");
        // Without empty outer rows and columns.
        std::size_t x0 = 3, x1 = 0, y0 = 3, y1 = 0;
        bool any = false;
        for (std::size_t y = 0; y < grid.size(); ++y)
            for (std::size_t x = 0; x < grid[y].size(); ++x)
                if (grid[y][x] != ' ') {
                    any = true;
                    x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
                }
        if (!any) invalid("empty pattern");
        r.kind = recipes::Recipe::Kind::shaped;
        r.width = static_cast<std::uint8_t>(x1 - x0 + 1);
        r.height = static_cast<std::uint8_t>(y1 - y0 + 1);
        for (std::size_t y = y0; y <= y1; ++y)
            for (std::size_t x = x0; x <= x1; ++x)
                r.ingredients.push_back(grid[y][x] == ' ' ? recipes::Ingredient{} : symbols.at(grid[y][x]));
        if (const auto* n = j.find("show_notification"); n && n->kind() != Json::Kind::boolean) invalid("show_notification");
    }

public:
    contracts::ItemStack made_{}; // the last result with components
    std::vector<gameplay::recipes::Cooking>* cooking_ = nullptr;
    std::vector<gameplay::recipes::Stonecutting>* stonecutting_ = nullptr;
    std::vector<gameplay::recipes::Smithing>* smithing_ = nullptr;
    std::vector<gameplay::recipes::Special>* special_ = nullptr;
    std::vector<std::uint16_t>* smithing_template_ = nullptr;
    std::vector<std::uint16_t>* smithing_base_ = nullptr;
    std::vector<std::uint16_t>* smithing_addition_ = nullptr;

private:
    const data::DataPacks& packs_;
    const contracts::VersionBundle& bundle_;
    const std::vector<RegistryEntries>& registries_;
    const protocol::ContentTables* tables_;
    const protocol::ComponentCodec* components_;
    protocol::ComponentContext context_;
};
// An item of the version's registry by its id, if it has one.
std::optional<std::uint16_t> known_item(const contracts::VersionBundle& bundle, std::string_view name) {
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    const auto full = with_namespace(name);
    return tables && tables->item_id(full) ? gameplay::items::by_name(full) : std::nullopt;
}

// Trim materials by the item that gives them: before 1.21.5 each material's
// `ingredient`; since, the items' provides_trim_material component, which
// is no data pack's, so the vanilla materials' items (minecraft.wiki
// "Smithing template") for those the registry has.
std::unordered_map<std::uint16_t, std::string> trim_materials(const data::DataPacks& packs, const contracts::VersionBundle& bundle,
                                                              const std::vector<RegistryEntries>& registries) {
    std::unordered_map<std::uint16_t, std::string> out;
    if (bundle.schema.data_pack_format < format_1_21_5) {
        if (const auto* all = packs.resources("trim_material"))
            for (const auto& [id, text] : *all) {
                const auto json = Json::parse(text);
                const auto* ingredient = json && json->kind() == Json::Kind::object ? json->string("ingredient") : nullptr;
                if (const auto item = ingredient ? known_item(bundle, *ingredient) : std::nullopt) out.emplace(*item, id);
            }
        return out;
    }
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 11> vanilla{{
        {"amethyst_shard", "amethyst"}, {"copper_ingot", "copper"}, {"diamond", "diamond"}, {"emerald", "emerald"},
        {"gold_ingot", "gold"}, {"iron_ingot", "iron"}, {"lapis_lazuli", "lapis"}, {"netherite_ingot", "netherite"},
        {"quartz", "quartz"}, {"redstone", "redstone"}, {"resin_brick", "resin"}}};
    for (const auto& [item, material] : vanilla) {
        const auto id = std::string("minecraft:") + std::string(material);
        if (const auto i = known_item(bundle, item); i && registry_index(registries, "minecraft:trim_material", id)) out.emplace(*i, id);
    }
    return out;
}
// Before 1.21.5, trim patterns by their `template_item`.
std::unordered_map<std::uint16_t, std::string> trim_patterns(const data::DataPacks& packs, const contracts::VersionBundle& bundle) {
    std::unordered_map<std::uint16_t, std::string> out;
    if (bundle.schema.data_pack_format >= format_1_21_5) return out;
    if (const auto* all = packs.resources("trim_pattern"))
        for (const auto& [id, text] : *all) {
            const auto json = Json::parse(text);
            const auto* item = json && json->kind() == Json::Kind::object ? json->string("template_item") : nullptr;
            if (const auto i = item ? known_item(bundle, *item) : std::nullopt) out.emplace(*i, id);
        }
    return out;
}
} // namespace

std::optional<std::vector<std::byte>> stew_effects(const Json& list) {
    if (list.kind() != Json::Kind::array) return {};
    protocol::Writer w;
    w.varint(static_cast<std::int32_t>(list.items().size()));
    for (const auto& e : list.items()) {
        const auto* name = e.kind() == Json::Kind::object ? e.string("id") : nullptr;
        const auto effect = name ? gameplay::effects::id(with_namespace(*name)) : std::nullopt;
        if (!effect) return {};
        const auto* duration = e.find("duration");
        w.varint(*effect)
            .varint(duration && duration->kind() == Json::Kind::number ? static_cast<std::int32_t>(duration->as_number()) : 160);
    }
    const auto bytes = w.take();
    return std::vector<std::byte>(bytes.begin(), bytes.end());
}

RecipeCompilation compile_recipes(const data::DataPacks& packs, const contracts::VersionBundle& bundle,
                                  const std::vector<RegistryEntries>& registries) {
    RecipeCompilation out;
    const auto* all = packs.resources("recipe");
    if (!all || !protocol::ContentTables::for_protocol(bundle.protocol)) return out;
    Compiler compiler(packs, bundle, registries);
    compiler.cooking_ = &out.cooking;
    compiler.stonecutting_ = &out.stonecutting;
    compiler.smithing_ = &out.smithing;
    compiler.special_ = &out.special;
    compiler.smithing_template_ = &out.smithing_template;
    compiler.smithing_base_ = &out.smithing_base;
    compiler.smithing_addition_ = &out.smithing_addition;
    for (const auto& [id, text] : *all) {
        std::string type;
        const auto fail = [&](const std::string& reason) {
            ++out.invalid[reason];
            out.refused.emplace(id, reason);
        };
        // A furnace saves the names of the recipes it cooked.
        if (!protocol::valid_identifier(id)) {
            fail("invalid identifier");
            continue;
        }
        const auto json = Json::parse(text);
        if (!json) {
            fail("invalid JSON");
            continue;
        }
        try {
            compiler.made_ = {};
            auto r = compiler.recipe(id, *json, type);
            if (!compiler.made_.empty()) out.made.emplace(id, compiler.made_);
            ++out.valid[type];
            if (r) out.crafting.push_back(std::move(*r));
        } catch (const Invalid& e) {
            fail(e.reason);
        } catch (const NotCrafted& e) {
            ++out.valid[type];
            ++out.not_crafted[e.reason];
        }
    }
    // Both official servers keep recipes by the id's path, then its
    // namespace (recipes::id_before): every list is in that order, so that
    // grids and furnaces take the first recipe in it and the stonecutter
    // lists its recipes in it.
    const auto by_id = [](const auto& a, const auto& b) { return recipes::id_before(a.id, b.id); };
    std::ranges::stable_sort(out.crafting, by_id);
    // Positions in saved worlds and logs are older than these recipes.
    out.late_crafting = std::ranges::stable_partition(out.crafting, [](const auto& r) { return r.result.components.empty(); }).size();
    std::ranges::stable_sort(out.special, by_id);
    std::ranges::stable_sort(out.cooking, by_id);
    std::ranges::stable_sort(out.stonecutting, by_id);
    std::ranges::stable_sort(out.smithing, by_id);
    for (auto* items : {&out.smithing_template, &out.smithing_base, &out.smithing_addition}) {
        std::ranges::sort(*items);
        const auto [first, last] = std::ranges::unique(*items);
        items->erase(first, last);
    }
    out.trim_materials = trim_materials(packs, bundle, registries);
    out.trim_patterns = trim_patterns(packs, bundle);
    return out;
}

} // namespace circuit::server
