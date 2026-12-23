// SPDX-License-Identifier: AGPL-3.0-only
#include "fish_bucket.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::server {
namespace {
using contracts::ComponentPatch;
using contracts::ItemStack;
using gameplay::EntityKind;
using gameplay::FishPayload;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace items = gameplay::items;

struct Bucket {
    EntityKind kind;
    std::uint16_t item;
};
constexpr Bucket buckets[]{
    {EntityKind::cod, items::cod_bucket}, {EntityKind::salmon, items::salmon_bucket},
    {EntityKind::tropical_fish, items::tropical_fish_bucket}, {EntityKind::pufferfish, items::pufferfish_bucket}
};
constexpr std::string_view sizes[]{"small", "medium", "large"};
struct Flag {
    std::string_view key;
    bool FishPayload::*field;
};
constexpr Flag flags[]{
    {"NoAI", &FishPayload::no_ai}, {"Silent", &FishPayload::silent},
    {"NoGravity", &FishPayload::no_gravity}, {"Glowing", &FishPayload::glowing},
    {"Invulnerable", &FishPayload::invulnerable}
};

struct FishBuckets {
    const protocol::ComponentCodec& codec;
    protocol::ComponentContext context;

    std::optional<ItemStack> capture_amphibian(const gameplay::Entity& body) const {
        if (!gameplay::bucket_amphibian(body.kind)) return {};
        const auto& m = body.mob();
        const auto& profile = m.equipped().profile;
        const auto& label = body.animal_name();
        const auto type = codec.type_id("bucket_entity_data");
        if (!type || !(m.health > 0.f) || !gameplay::AnimalName::valid_text(label) || !codec.check(label, context)) return {};
        auto tag = Tag::compound();
        if (m.no_ai) tag.set("NoAI", Tag::boolean(true));
        if (m.no_gravity) tag.set("NoGravity", Tag::boolean(true));
        if (m.invulnerable) tag.set("Invulnerable", Tag::boolean(true));
        if (m.silent) tag.set("Silent", Tag::boolean(true));
        if (m.glowing) tag.set("Glowing", Tag::boolean(true));
        tag.set("Health", Tag::float_(m.health));
        tag.set("Age", Tag::int_(profile.age));
        std::vector<ComponentPatch::Added> fields(label.added().begin(), label.added().end());
        const bool axolotl = body.kind == EntityKind::axolotl;
        if (axolotl) {
            using namespace contracts::wildlife;
            const auto& animal = as<Axolotl>(profile);
            if (animal.hunting >= 0) tag.set("HuntingCooldown", Tag::long_(animal.hunting));
            if (codec.protocol() == 769) tag.set("Variant", Tag::int_(animal.variant));
            else {
                const auto part = codec.type_id("axolotl/variant");
                if (!part) return {};
                auto bytes = codec.canonical_value(*part, protocol::Writer{}.varint(animal.variant).bytes(), context);
                if (!bytes) return {};
                fields.push_back({*part, std::move(*bytes)});
            }
        }
        auto bytes = codec.from_save(*type, tag, context);
        if (!bytes) return {};
        fields.push_back({*type, std::move(*bytes)});
        std::ranges::sort(fields, {}, &ComponentPatch::Added::type);
        auto patch = ComponentPatch::make(codec.protocol(), std::move(fields), {}, {});
        if (!codec.check(patch, context)) return {};
        return ItemStack{axolotl ? items::axolotl_bucket : items::tadpole_bucket, 1, 0, std::move(patch)};
    }

    bool release_amphibian(const ItemStack& item, gameplay::Entity& out) const {
        using namespace contracts::wildlife;
        const bool axolotl = out.kind == EntityKind::axolotl;
        if (!gameplay::bucket_amphibian(out.kind) || item.empty() || item.damage || item.count > items::max_stack(item) ||
            item.item != (axolotl ? items::axolotl_bucket : items::tadpole_bucket) ||
            !codec.check(item.components, context)) return false;
        gameplay::Entity body{out.kind};
        body.position = out.position;
        auto& m = body.mob();
        auto& p = m.edit_equipped().profile;
        if (axolotl) as<Axolotl>(p).from_bucket = true;
        else as<Tadpole>(p).from_bucket = true;
        ComponentPatch label;
        for (const auto& field : item.components.added()) {
            const auto key = codec.type_name(field.type);
            if (key == "bucket_entity_data") {
                const auto tag = codec.to_save(field.type, field.value, context);
                if (!tag || tag->type() != TagType::compound) return false;
                for (std::size_t i = 0; i < tag->keys().size(); ++i) {
                    const auto& name = tag->keys()[i];
                    const auto& value = tag->items()[i];
                    if (name == "Age") {
                        if (value.type() != TagType::int_) return false;
                        p.age = static_cast<std::int32_t>(value.integer());
                    } else if (name == "Health") {
                        if (value.type() < TagType::byte_ || value.type() > TagType::double_) return false;
                        const auto hp = value.type() >= TagType::float_ ? static_cast<float>(value.real()) :
                                                                          static_cast<float>(value.integer());
                        if (!(hp > 0.f) || !std::isfinite(hp)) return false;
                        m.health = std::min(m.health, hp);
                    } else if (axolotl && name == "HuntingCooldown") {
                        if (value.type() != TagType::long_ || value.integer() < 0 || value.integer() > INT32_MAX) return false;
                        as<Axolotl>(p).hunting = static_cast<std::int32_t>(value.integer());
                    } else if (axolotl && name == "Variant") {
                        if (codec.protocol() == 772) continue;
                        if (value.type() != TagType::int_ || value.integer() < 0 || value.integer() > 4) return false;
                        as<Axolotl>(p).variant = static_cast<std::uint8_t>(value.integer());
                    } else if (name != "PersistenceRequired") {
                        if (value.type() != TagType::byte_ || (value.integer() != 0 && value.integer() != 1)) return false;
                        const auto set = value.integer() != 0;
                        if (name == "NoAI") m.no_ai = set;
                        else if (name == "Silent") m.silent = set;
                        else if (name == "NoGravity") m.no_gravity = set;
                        else if (name == "Glowing") m.glowing = set;
                        else if (name == "Invulnerable") m.invulnerable = set;
                        else return false;
                    }
                }
            } else if (key == "custom_name") {
                label = ComponentPatch::make(codec.protocol(), {field}, {}, {});
                if (!gameplay::AnimalName::valid_text(label)) return false;
            } else if (key == "entity_data" || key == "block_entity_data" || key == "use_remainder") return false;
            else if (axolotl && key == "axolotl/variant") {
                protocol::Reader in(field.value);
                const auto n = in.varint();
                if (!n || in.remaining() || *n < 0 || *n > 4) return false;
                as<Axolotl>(p).variant = static_cast<std::uint8_t>(*n);
            }
        }
        if (!body.set_animal_name(std::move(label), false)) return false;
        out = std::move(body);
        return true;
    }
    std::optional<ItemStack> capture(EntityKind kind, const FishPayload& fish, const ComponentPatch& name) const {
        const auto bucket = std::ranges::find(buckets, kind, &Bucket::kind);
        if (bucket == std::end(buckets) || !(fish.health > 0.f) || !fish.valid(gameplay::fish_species(kind)) ||
            !gameplay::AnimalName::valid_text(name) || !codec.check(name, context)) return {};
        const auto type = codec.type_id("bucket_entity_data");
        if (!type) return {};
        auto data = Tag::compound();
        for (const auto& flag : flags)
            if (fish.*flag.field) data.set(std::string(flag.key), Tag::boolean(true));
        data.set("Health", Tag::float_(fish.health));
        if (codec.protocol() == 769) {
            if (kind == EntityKind::salmon) data.set("type", Tag::string(std::string(sizes[fish.variant])));
            if (kind == EntityKind::tropical_fish) data.set("BucketVariantTag", Tag::int_(fish.variant));
        }
        auto bytes = codec.from_save(*type, data, context);
        if (!bytes) return {};
        std::vector<ComponentPatch::Added> fields(name.added().begin(), name.added().end());
        fields.push_back({*type, std::move(*bytes)});
        const auto add = [&](std::string_view key, std::int32_t n) {
            const auto id = codec.type_id(key);
            if (!id) return false;
            auto value = codec.canonical_value(*id, protocol::Writer{}.varint(n).bytes(), context);
            if (!value) return false;
            fields.push_back({*id, std::move(*value)});
            return true;
        };
        if (codec.protocol() == 772) {
            if (kind == EntityKind::salmon && !add("salmon/size", fish.variant)) return {};
            if (kind == EntityKind::tropical_fish) {
                const auto v = static_cast<std::uint32_t>(fish.variant);
                if (!add("tropical_fish/pattern", v & 0xffff) ||
                    !add("tropical_fish/base_color", (v >> 16) & 255) ||
                    !add("tropical_fish/pattern_color", v >> 24)) return {};
            }
        }
        std::ranges::sort(fields, {}, &ComponentPatch::Added::type);
        auto patch = ComponentPatch::make(codec.protocol(), std::move(fields), {}, {});
        if (!codec.check(patch, context)) return {};
        return ItemStack{bucket->item, 1, 0, std::move(patch)};
    }

    bool traits(const Tag& data, EntityKind kind, FishPayload& fish, std::uint32_t& random) const {
        if (data.type() != TagType::compound) return false;
        for (std::size_t i = 0; i < data.keys().size(); ++i) {
            const auto& key = data.keys()[i];
            const auto& value = data.items()[i];
            const auto flag = std::ranges::find(flags, key, &Flag::key);
            if (flag != std::end(flags)) {
                if (value.type() != TagType::byte_ || (value.integer() != 0 && value.integer() != 1)) return false;
                fish.*flag->field = value.integer() != 0;
            } else if (key == "Health") {
                if (value.type() < TagType::byte_ || value.type() > TagType::double_) return false;
                const float amount = value.type() >= TagType::float_ ? static_cast<float>(value.real()) :
                                                                    static_cast<float>(value.integer());
                if (!std::isfinite(amount) || !(amount > 0.f)) return false;
                fish.health = std::min(amount, 3.f);
            } else if (key == "type" && kind == EntityKind::salmon) {
                if (codec.protocol() == 772) continue;
                if (value.type() != TagType::string) return false;
                const auto size = std::ranges::find(sizes, value.text());
                if (size == std::end(sizes)) return false;
                fish.variant = static_cast<std::int32_t>(size - std::begin(sizes));
            } else if (key == "BucketVariantTag" && kind == EntityKind::tropical_fish) {
                if (codec.protocol() == 772) continue;
                if (value.type() != TagType::int_) return false;
                fish.variant = static_cast<std::int32_t>(value.integer());
                random = 0;
            } else if (key != "Age" && key != "PersistenceRequired") {
                return false;
            }
        }
        return true;
    }

    bool release(const ItemStack& stack, EntityKind& kind, FishPayload& fish, ComponentPatch& name,
                 std::uint32_t& random) const {
        const auto bucket = std::ranges::find(buckets, stack.item, &Bucket::item);
        if (bucket == std::end(buckets) || stack.empty() || stack.damage || stack.count > items::max_stack(stack) ||
            !codec.check(stack.components, context)) return false;
        FishPayload value;
        const auto species = bucket->kind;
        value.from_bucket = true;
        if (species == EntityKind::salmon) value.variant = 1;
        std::uint32_t mask = (species == EntityKind::tropical_fish ||
                             (species == EntityKind::salmon && codec.protocol() == 772)) ? UINT32_MAX : 0;
        ComponentPatch label;
        for (const auto& field : stack.components.added()) {
            const auto key = codec.type_name(field.type);
            if (key == "bucket_entity_data") {
                auto data = codec.to_save(field.type, field.value, context);
                if (!data || !traits(*data, species, value, mask)) return false;
            } else if (key == "custom_name") {
                label = ComponentPatch::make(codec.protocol(), {field}, {}, {});
                if (!gameplay::AnimalName::valid_text(label)) return false;
            } else if (key == "entity_data" || key == "block_entity_data" || key == "use_remainder") {
                return false;
            } else if (codec.protocol() == 772) {
                const auto part = [&](std::uint32_t bits, unsigned shift) {
                    protocol::Reader in(field.value);
                    const auto number = in.varint();
                    if (!number || in.remaining() || *number < 0) return false;
                    const auto packed = static_cast<std::uint32_t>(*number) << shift;
                    value.variant = std::bit_cast<std::int32_t>((static_cast<std::uint32_t>(value.variant) & ~bits) | packed);
                    mask &= ~bits;
                    return true;
                };
                if (species == EntityKind::salmon && key == "salmon/size" && !part(UINT32_MAX, 0)) return false;
                if (species == EntityKind::tropical_fish) {
                    if (key == "tropical_fish/pattern" && !part(0xffffu, 0)) return false;
                    if (key == "tropical_fish/base_color" && !part(0xff0000u, 16)) return false;
                    if (key == "tropical_fish/pattern_color" && !part(0xff000000u, 24)) return false;
                }
            }
        }
        if (!value.valid(gameplay::fish_species(species))) return false;
        kind = species;
        fish = value;
        name = std::move(label);
        random = mask;
        return true;
    }
};
} // namespace

void install_fish_buckets(gameplay::GameData& game, const protocol::ComponentCodec& codec,
                          protocol::ComponentContext context) {
    const FishBuckets access{codec, std::move(context)};
    game.fill_amphibian_bucket = [access](const gameplay::Entity& body) {
        return access.capture_amphibian(body);
    };
    game.load_amphibian_bucket = [access](const ItemStack& item, gameplay::Entity& body) {
        return access.release_amphibian(item, body);
    };
    game.fill_fish_bucket = [access](EntityKind species, const FishPayload& body, const ComponentPatch& name) {
        return access.capture(species, body, name);
    };
    game.load_fish_bucket = [access](const ItemStack& item, EntityKind& kind, FishPayload& body,
                                     ComponentPatch& name, std::uint32_t& mask) {
        return access.release(item, kind, body, name, mask);
    };
}

} // namespace circuit::server
