// SPDX-License-Identifier: AGPL-3.0-only
#include "banner_data.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <algorithm>

namespace circuit::server::banners {
using namespace template_nbt;
using contracts::ItemStack;
using contracts::ComponentPatch;
namespace {
bool is(const Tag* entry, std::string_view value) {
    return entry && entry->type() == TagType::string && entry->text() == value;
}

// Use only the operator's registered patterns and the colors in the local
// structure resource. No model or template is embedded in the runtime.
ItemStack uniform(const Tag& block, const protocol::ComponentCodec& codec, const protocol::ComponentContext& ctx) {
    if (!valid(block, codec.protocol())) return {};
    const auto* components = block.find("components");
    const auto* patterns = block.find("patterns");
    if (!components || !patterns || patterns->items().size() != 8) return {};
    std::vector<ComponentPatch::Added> values;
    const auto include = [&](std::string_view key, const Tag& value) {
        const auto type = codec.type_id(key);
        if (!type) return false;
        auto bytes = codec.from_save(*type, value, ctx);
        if (!bytes) return false;
        values.push_back({*type, std::move(*bytes)});
        return true;
    };
    for (const auto& key : components->keys()) if (!include(key, *components->find(key))) return {};
    if (!include("banner_patterns", *patterns)) return {};
    if (codec.protocol() == 772) {
        auto display = Tag::compound();
        display.set("hidden_components", Tag::list(TagType::string)).push(Tag::string("minecraft:banner_patterns"));
        if (!include("tooltip_display", display)) return {};
    }
    std::ranges::sort(values, {}, &ComponentPatch::Added::type);
    auto raw = ComponentPatch::make(codec.protocol(), std::move(values), {}, {});
    auto patch = codec.check(raw, ctx);
    if (!patch) return {};
    return {gameplay::items::white_banner, 1, 0, std::move(*patch)};
}
} // namespace

bool valid(const Tag& block, int version) {
    if (!fields(block, {"id", "components", "patterns"}) || !is(block.find("id"), "minecraft:banner")) return false;
    const auto* list = block.find("patterns");
    if (list) {
        if (!list_of(list, TagType::compound) || list->items().size() > 256) return false;
        constexpr std::array<std::string_view, 16> dyes{
            "white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
            "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
        for (const auto& entry : list->items()) {
            if (!fields(entry, {"color", "pattern"})) return false;
            const auto* color = entry.find("color");
            const auto* pattern = entry.find("pattern");
            if (!color || color->type() != TagType::string || std::ranges::find(dyes, color->text()) == dyes.end() ||
                !pattern || pattern->type() != TagType::string || !contracts::valid_storage_id(pattern->text())) return false;
        }
    }
    const auto* data = block.find("components");
    if (!data) return true;
    if (!fields(*data, {"minecraft:item_name", "minecraft:rarity", "minecraft:hide_additional_tooltip"}) ||
        !is(data->find("minecraft:rarity"), "uncommon")) return false;
    const auto* name = data->find("minecraft:item_name");
    const auto* hide = data->find("minecraft:hide_additional_tooltip");
    if (version == 769) return hide && hide->type() == TagType::compound && hide->keys().empty() &&
        is(name, R"({"translate":"block.minecraft.ominous_banner"})");
    return version == 772 && !hide && name && fields(*name, {"translate"}) &&
           is(name->find("translate"), "block.minecraft.ominous_banner");
}

ItemStack captain(const contracts::VersionBundle& version, const data::DataPacks& packs,
                  const protocol::ComponentCodec& codec, const protocol::ComponentContext& ctx) {
    const auto root = load(version, packs, "minecraft:pillager_outpost/watchtower", read_root);
    if (!root || root->type() != TagType::compound) return {};
    const auto* cells = root->find("blocks");
    if (!list_of(cells, TagType::compound)) return {};
    for (const auto& cell : cells->items()) {
        const auto* data = cell.find("nbt");
        if (data && data->type() == TagType::compound && is(data->find("id"), "minecraft:banner"))
            return uniform(*data, codec, ctx);
    }
    return {};
}
} // namespace circuit::server::banners
