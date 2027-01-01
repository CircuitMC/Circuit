// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"

namespace {
using namespace circuit::test;

CIRCUIT_TEST("a bookshelf or lectern gives up its book only with room for it or its drop") {
    constexpr PlayerKey reader{8, 9};
    constexpr BlockPos at{8, 64, 8};
    constexpr Vec3 feet{8.5, 64, 10.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool shelf : {false, true}) {
        dispenser::Rack rack(version, DimensionId::overworld);
        auto data = std::make_shared<GameData>();
        data->lectern_books = {items::writable_book};
        data->book_pages = [](const ItemStack&) { return 3; };
        rack.options.data = std::move(data);
        rack.open(rack.strict->dump());
        const auto book = named(items::writable_book, 1, "Journal", 0, rack.bundle.protocol);
        const auto block = shelf ? blocks::chiseled_bookshelf(Direction::south) : blocks::lectern(Direction::south);
        const PlayerUse click{reader, hotbar_first, at, Direction::south, Direction::north, Direction::north,
                              false, true, 3, 3, .1f, .8f, 1.f};
        rack.step({place({8, 63, 10}, blocks::stone()), PlayerPresence{reader, feet}, PlayerMode{reader, 0},
                   place(at, block), SetPlayerSlot{reader, hotbar_first, book}, click});
        std::vector<CommandBody> fill;
        if (!shelf) fill.push_back(ContainerButton{reader, at, 102});
        for (std::uint8_t i = 9; i < offhand_slot; ++i) fill.push_back(SetPlayerSlot{reader, i, {items::stone, 64}});
        auto full = rack.step(std::move(fill));
        const auto contents = [&] { return rack.strict->block_entity(rack.level, at).value().value(); };
        const auto before = contents();
        require(before.slots.at(0) == book && (shelf ? before.signal == 1 : before.cook_time == 2), "book in place");
        const CommandBody take = shelf ? CommandBody{click} : CommandBody{ContainerButton{reader, at, 3}};
        const auto dropped = rack.step({take});
        require(dropped.overworld().entities.size() == 1 && dropped.overworld().entities.front().item().stack == book &&
                (shelf ? contents().slots.front().empty() : contents().slots.empty()), "drop one intact book");

        if (!shelf) {
            rack.open(full);
            rack.step({PlayerPresence{reader, {}, false, false}, take});
            require(contents().slots == before.slots && contents().cook_time == 2, "no drop position after departure");
        }
        full.next_entity_id = UINT64_MAX;
        rack.open(full);
        rack.step({take});
        if (!shelf) rack.step({ContainerClick{reader, at, 0, 0, 4, false, feet, {}}});
        require(contents().slots == before.slots && contents().cook_time == before.cook_time &&
                contents().signal == before.signal, "failed drop leaves the book and page in place");
        const auto returned = rack.step({SetPlayerSlot{reader, hotbar_first, {}}, take});
        require(rack.strict->player(reader)->slots[hotbar_first] == book && returned.overworld().entities.empty() &&
                (shelf ? contents().slots.front().empty() : contents().slots.empty()), "return without an entity id");
    }
}
} // namespace
