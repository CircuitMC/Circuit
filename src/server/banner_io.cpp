// SPDX-License-Identifier: AGPL-3.0-only
#include "banner_io.hpp"
#include <algorithm>

namespace circuit::server::banners {
namespace {
using contracts::Blob;
using contracts::ComponentPatch;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// The banner tables copy these components in addition to name and layers.
bool copied(std::string_view key, int version) {
    return key == "rarity" || key == "item_name" ||
           key == (version == 769 ? "hide_additional_tooltip" : "tooltip_display");
}
}

std::optional<Blob> place(const ComponentPatch& patch, const protocol::ComponentCodec& codec,
                          const protocol::ComponentContext& ctx) {
    if (!patch.empty() && patch.protocol() != codec.protocol()) return {};
    auto block = Tag::compound();
    auto other = Tag::compound();
    block.set("id", Tag::string("minecraft:banner"));
    for (const auto& field : patch.added()) {
        const auto key = codec.type_name(field.type);
        if (key == "block_state") continue;
        if (key != "custom_name" && key != "banner_patterns" && !copied(key, codec.protocol())) return {};
        auto saved = codec.to_save(field.type, field.value, ctx);
        if (!saved) return {};
        if (key == "custom_name") block.set("CustomName", std::move(*saved));
        else if (key == "banner_patterns") {
            if (saved->items().size() > max_layers) return {};
            if (!saved->items().empty()) block.set("patterns", std::move(*saved));
        } else other.set("minecraft:" + std::string(key), std::move(*saved));
    }
    if (codec.protocol() == 772 || !other.keys().empty()) block.set("components", std::move(other));
    protocol::Writer w;
    protocol::nbt::write_network(w, protocol::nbt::canonical(block));
    if (w.bytes().size() > max_record_bytes) return {};
    return Blob(w.take());
}

std::optional<Tag> data(const Blob& saved, int version, std::optional<contracts::BlockPos> full) {
    protocol::Reader input(saved.bytes());
    const auto record = protocol::nbt::read_network(input);
    if (!record || input.remaining() || record->type() != TagType::compound) return {};
    const auto* kind = record->find("id");
    if (!kind || kind->type() != TagType::string || kind->text() != "minecraft:banner") return {};
    auto result = Tag::compound();
    if (const auto* values = record->find("components")) {
        if (values->type() != TagType::compound) return {};
        result.set("components", *values);
    } else if (version == 772) result.set("components", Tag::compound());
    if (const auto* name = record->find("CustomName")) result.set("CustomName", *name);
    if (const auto* layers = record->find("patterns")) {
        if (layers->type() != TagType::list || layers->items().size() > max_layers) return {};
        if (!layers->items().empty()) result.set("patterns", *layers);
    }
    if (full) {
        result.set("id", *kind);
        result.set("x", Tag::int_(full->x));
        result.set("y", Tag::int_(full->y));
        result.set("z", Tag::int_(full->z));
    }
    return result;
}

std::optional<ComponentPatch> collect(const Blob& saved, const protocol::ComponentCodec& codec,
                                      const protocol::ComponentContext& ctx) {
    const auto block = data(saved, codec.protocol());
    if (!block) return {};
    std::vector<ComponentPatch::Added> parts;
    auto add = [&](std::string_view key, const Tag* source) {
        if (!source) return true;
        const auto type = codec.type_id(key);
        if (!type) return false;
        auto value = codec.from_save(*type, *source, ctx);
        if (!value) return false;
        parts.push_back({*type, std::move(*value)});
        return true;
    };
    if (!add("custom_name", block->find("CustomName")) ||
        !add("banner_patterns", block->find("patterns"))) return {};
    if (const auto* extra = block->find("components")) {
        for (const auto& name : extra->keys()) {
            std::string_view key = name;
            if (key.starts_with("minecraft:")) key.remove_prefix(10);
            if (copied(key, codec.protocol()) && !add(key, extra->find(name))) return {};
        }
    }
    if (parts.empty()) return ComponentPatch{};
    std::ranges::sort(parts, {}, &ComponentPatch::Added::type);
    for (std::size_t i = 1; i < parts.size(); ++i)
        if (parts[i - 1].type == parts[i].type) return {};
    auto checked = codec.check(ComponentPatch::make(codec.protocol(), std::move(parts), {}, {}), ctx);
    if (!checked) return {};
    return std::move(*checked);
}

} // namespace circuit::server::banners
