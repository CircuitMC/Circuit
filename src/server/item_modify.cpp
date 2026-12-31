// SPDX-License-Identifier: AGPL-3.0-only
#include "item_modify.hpp"
#include "reward_tables.hpp"
#include "item_argument.hpp"
#include "wire.hpp"
#include <format>

namespace circuit::server {
namespace {
const gameplay::GameData& game(const CommandSource& source) {
    static const gameplay::GameData empty{};
    return source.inventory_data ? *source.inventory_data : empty;
}

std::optional<auth::Json> inline_modifier(std::string_view input, bool modern) {
    if (auto json = auth::Json::parse(input)) return std::move(*json);
    // The recorded short SNBT form of set_count (commands/irep).
    // Don't reinterpret arbitrary NBT byte values as JSON booleans.
    using enum protocol::nbt::TagType;
    auto tag = storage_literal(input, modern);
    if (!tag || tag->type() != compound || tag->keys().size() != 2) return {};
    const auto* function = tag->find("function");
    const auto* count = tag->find("count");
    if (!function || function->type() != string || (function->text() != "set_count" && function->text() != "minecraft:set_count") ||
        !count || count->type() != int_) return {};
    return auth::Json::parse(std::format(R"({{"function":"minecraft:set_count","count":{}}})", count->integer())).value();
}

std::optional<contracts::StorageValue> stored(const CommandSource::DataField& field) {
    if (!field) return {};
    protocol::Writer w;
    protocol::nbt::write_network(w, *field);
    auto value = contracts::StorageValue::read(w.bytes());
    if (!value) return {};
    return std::move(*value);
}
} // namespace

std::shared_ptr<const gameplay::ItemModifier> modifier_argument(const CommandSource& source, std::string_view input) {
    const auto& data = game(source);
    if (!input.starts_with('{') && !input.starts_with('[')) {
        if (input.starts_with(':')) input.remove_prefix(1);
        const auto id = input.contains(':') ? std::string(input) : "minecraft:" + std::string(input);
        const auto it = data.item_modifiers.find(id);
        return it == data.item_modifiers.end() ? nullptr : it->second;
    }
    if (input.size() > 32767 || !source.summon_wire) return {};
    const auto node = inline_modifier(input, source.bundle.protocol == 772);
    if (!node) return {};
    static const data::DataPacks empty;
    return compile_item_modifier(*node, data, source.packs ? *source.packs : empty,
        *protocol::ContentTables::for_protocol(source.bundle.protocol),
        *protocol::ComponentCodec::for_protocol(source.bundle.schema.component_schema),
        source.summon_wire->component_context());
}

std::optional<contracts::ItemStack> modify_stack(const CommandSource& source, const gameplay::ItemModifier& program,
                                                 gameplay::RewardContext context, const contracts::ItemStack& stack) {
    if (stack.empty()) return {};
    if (context.subject.type == "minecraft:player" && source.read_player)
        context.queries.data = [&](gameplay::RewardSource which) -> std::optional<contracts::StorageValue> {
            if (which != gameplay::RewardSource::subject) return {};
            return stored(source.read_player(context.subject.player, {}));
        };
    bool unavailable{};
    if (source.read_storage)
        context.queries.storage = [&](std::string_view id) -> contracts::StorageValue {
            auto value = stored(source.read_storage(id));
            if (!value) unavailable = true;
            return value ? std::move(*value) : contracts::StorageValue{};
        };
    gameplay::RewardRandom random;
    auto result = program.apply(game(source), random, context, stack);
    if (unavailable || random.level != gameplay::LevelRandom{}) return {};
    return result;
}
} // namespace circuit::server
