// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::storage::detail;
namespace storage = circuit::storage;

CIRCUIT_TEST("cart marker 177 survives column and checkpoint round trips without upgrading unmodified passenger cars") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (const auto dimension : level_order) {
            storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
            c.state.entity_namespace = circuit::entity::Uuid{14, 55};
            c.state.time = 39;
            c.state.next_entity_id = 2;
            auto& level = c.state.level(dimension);
            const ChunkKey key{dimension, {-1, 0}};
            level.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
            auto& e = level.entities.emplace_back(EntityKind::minecart);
            e.assign_spawn_id({1});
            e.uuid = {8, 1};
            e.position = {-.25, 64, .5};
            e.last_tick = 34;
            e.tick_count = 57;
            e.minecart().flipped = true;
            const auto initial = encode_column(level, 55);
            for (auto type : {CartType::passenger, CartType::hopper, CartType::chest, CartType::spawner,
                              CartType::furnace, CartType::tnt}) {
                CartData data;
                data.type = type;
                data.hurt = 5;
                data.damage = 7.5f;
                data.reversed = true;
                data.disabled = type == CartType::hopper;
                if (type == CartType::spawner) data.cage.emplace();
                if (type == CartType::furnace)
                    data.device = circuit::contracts::FurnaceCart{1337, 2.5, -3.125, true, -.027};
                if (type == CartType::tnt) {
                    data.device = circuit::contracts::ExplosiveCart{17, 7.5f, 2.25f};
                    data.damage = 70;
                }
                const bool device = type == CartType::furnace || type == CartType::tnt;
                data.slots.resize(CartData::capacity(type));
                if (!data.slots.empty())
                    data.slots.back() = named(items::stone, 7, "mobile", 0, bundle.protocol);
                require(data.valid(), "well-formed mobile inventory");
                e.minecart().load = CartRecord(data);
                const auto bytes = encode_column(level, 55);
                require(bytes.at(11) == (device ? std::byte{186} : std::byte{177}) && decode_column(bytes, key, 55) == level, "cart column tail");
                const auto checkpoint = storage::encode_checkpoint(c);
                const auto restored = storage::decode_checkpoint(checkpoint);
                require(restored == c && storage::encode_checkpoint(*restored) == checkpoint, "checkpoint round trip");
                auto smaller = bytes;
                smaller.at(11) = device ? std::byte{177} : std::byte{176};
                require(!decode_column(smaller, key, 55), "older column cannot accept additional cart fields");
                c.rules_id = player_rules;
                require(!saving_format(c), "do not downgrade a live cart");
                c.rules_id = portal_rules;
                if (type == CartType::spawner) {
                    using Target = circuit::contracts::SpawnerMob;
                    for (const auto species : {Target::blaze, Target::ghast, Target::witch, Target::cat, Target::villager,
                                               Target::zombie_villager, Target::breeze}) {
                        auto spawn = data;
                        spawn.cage.emplace(species);
                        e.minecart().load = CartRecord(spawn);
                        auto image = encode_column(level, 55);
                        const auto expected = species == Target::blaze ? std::byte{184} :
                                              species == Target::ghast ? std::byte{185} :
                                              species == Target::witch ? std::byte{193} :
                                              species == Target::cat ? std::byte{194} :
                                              species == Target::villager ? std::byte{196} :
                                              species == Target::zombie_villager ? std::byte{197} : std::byte{199};
                        require(image.at(11) == expected && image.at(15) == std::byte{177} &&
                                decode_column(image, key, 55) == level &&
                                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                                "a creature target needs its own marker and the mobile cage");
                        image[11] = expected == std::byte{184} ? std::byte{185} : std::byte{184};
                        require(!decode_column(image, key, 55), "a mismatched monster marker cannot enable this cart");
                        image.erase(image.begin() + 8, image.begin() + 12);
                        require(!decode_column(image, key, 55), "the earlier cart layout never granted those codes");
                    }
                    e.minecart().load = CartRecord(data);
                }
                if (device) {
                    auto invalid = data;
                    invalid.device = std::monostate{};
                    require(!invalid.valid(), "powered and explosive bodies require their own payload");
                    invalid = data;
                    if (type == CartType::furnace)
                        std::get<circuit::contracts::FurnaceCart>(invalid.device).fuel = 0;
                    else
                        std::get<circuit::contracts::ExplosiveCart>(invalid.device).fuse = -1;
                    require(!invalid.valid(), "no lit empty furnace or stationary lethal damage without a fuse");
                }
                data.damage = -0.f;
                require(!data.valid(), "reject signed-zero damage");
            }
            e.minecart().load = {};
            require(encode_column(level, 55) == initial, "empty passenger load retains old layout");
        }
    }
}
} // namespace
