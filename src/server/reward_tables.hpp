// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>
#include <expected>

namespace circuit::server {

void compile_reward_tables(gameplay::GameData&, const data::DataPacks&, const protocol::ContentTables&,
                           const protocol::ComponentCodec&, const protocol::ComponentContext&);

// A loot table that is no file of a pack. None when a part of it is not
// supported or not valid.
[[nodiscard]] std::shared_ptr<const gameplay::RewardTable> compile_loot_table(
    const auth::Json&, const gameplay::GameData&, const data::DataPacks&, const protocol::ContentTables&,
    const protocol::ComponentCodec&, const protocol::ComponentContext&);

// An item modifier: a function or a list of functions. No program when a
// part of it is not supported or not valid.
[[nodiscard]] std::shared_ptr<const gameplay::ItemModifier> compile_item_modifier(
    const auth::Json&, const gameplay::GameData&, const data::DataPacks&, const protocol::ContentTables&,
    const protocol::ComponentCodec&, const protocol::ComponentContext&);

// A predicate: a condition or a list of conditions. The reason when a part of
// it is not valid or not supported.
[[nodiscard]] std::expected<std::shared_ptr<const gameplay::RewardPredicate>, std::string> compile_predicate(
    const auth::Json&, const gameplay::GameData&, const data::DataPacks&, const protocol::ContentTables&,
    const protocol::ComponentCodec&, const protocol::ComponentContext&);

// An item predicate for any stack. Empty when it is not supported.
[[nodiscard]] std::function<bool(const contracts::ItemStack&)> compile_item_test(
    const auth::Json&, const gameplay::GameData&, const data::DataPacks&, const protocol::ContentTables&,
    const protocol::ComponentCodec&, const protocol::ComponentContext&);

// A test of one component in an item predicate: of its whole value, or, for
// an entry of "predicates", of parts. Empty when it is not supported.
[[nodiscard]] std::function<bool(const contracts::ItemStack&)> compile_component_test(
    std::string_view name, const auth::Json& expected, bool partial, const gameplay::GameData&, const data::DataPacks&,
    const protocol::ContentTables&, const protocol::ComponentCodec&, const protocol::ComponentContext&);

} // namespace circuit::server
