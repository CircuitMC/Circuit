// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/contracts/sign_event.hpp>
#include <circuit/gameplay/sign.hpp>

namespace {
using namespace circuit::test;
constexpr PlayerKey writer{6, 51}, bystander{6, 52};
constexpr BlockPos at{7, 64, 7};
constexpr auto floor_at = at.relative(Direction::down);
struct Board : dispenser::Rack {
    explicit Board(const char* version, DimensionId level = DimensionId::overworld)
        : Rack(version, level) {
        step({place({7, 63, 5}, blocks::stone()), place({7, 63, 4}, blocks::stone()),
              PlayerPresence{writer, {7.5, 64, 5.5}}, PlayerMode{writer, 0},
              PlayerPresence{bystander, {7.5, 64, 4.5}}, PlayerMode{bystander, 0}});
    }
    static SetPlayerSlot equip(std::uint16_t item) { return {writer, hotbar_first, {item, 1}}; }
    static PlayerUse hand(BlockPos base = at, Direction face = Direction::up, bool mount = false) {
        PlayerUse use{writer, hotbar_first, base, face, Direction::south, Direction::south, false, true, 3, 3};
        use.sign_only = !mount;
        use.place_sign_only = mount;
        return use;
    }
    auto sign() const {
        const auto box = strict->block_entity(level, at);
        require(box && *box && (*box)->sign, "active sign");
        return *(*box)->sign;
    }
    auto count(TraceKind kind) const { return of_kind(strict->events(), kind).size(); }
};

CIRCUIT_TEST("sign editors keep a per-block lock and accept either face until a single successful submission") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto level : level_order) {
        Board s(version, level);
        s.step({place(floor_at, blocks::stone()), Board::equip(items::oak_sign),
                Board::hand(floor_at, Direction::up, true)});
        require(s.sign().editor == writer && !s.sign().hanging && s.count(TraceKind::sign_open) == 1 &&
                s.count(TraceKind::sign_action) == 1, "placement opens the front for its author");
        const auto before = s.sign();
        auto other = Board::hand();
        other.player = bystander;
        PlayerSignUpdate forged{bystander, at, true, {"no"}};
        s.step({other, forged});
        require(s.sign() == before && s.count(TraceKind::command_rejected) == 2, "locked against competitors");
        s.open(s.strict->dump());
        PlayerSignUpdate submit{writer, at, false, {"\xc2\xa7" "rfirst", "\xc2\xa7" "Ksecond", "\xc2\xa7!", ""}};
        s.step({submit, submit});
        const auto text = s.sign();
        require(text.back.lines == std::array<std::string, 4>{"first", "second", "\xc2\xa7!", ""} &&
                text.editor == PlayerKey{} && text.front.lines[0].empty() && s.count(TraceKind::sign_text) == 1 &&
                s.count(TraceKind::command_rejected) == 1, "literal text, color stripping and stale update rejection");
        s.step({Board::hand(), PlayerSignUpdate{writer, at, true, {"Hello"}}});
        require(s.sign().front.lines[0] == "Hello", "front and back independent");
        const auto modify = [&](std::uint16_t item) {
            s.step({Board::equip(item), Board::hand()});
            require(s.count(TraceKind::sign_action) == 1 && s.count(TraceKind::sign_text) == 1 &&
                    s.strict->player(writer)->slots[hotbar_first].empty(), "one modifier and one debit");
        };
        modify(items::red_dye);
        modify(items::glow_ink_sac);
        require(s.sign().front.color == 14 && s.sign().front.glowing && s.sign().back.color == 15 &&
                !s.sign().back.glowing, "only the closer face changes");
        modify(items::ink_sac);
        modify(items::honeycomb);
        const auto sealed = s.sign();
        s.step({Board::equip(items::blue_dye), Board::hand(), submit});
        const auto cues = of_kind(s.strict->events(), TraceKind::sign_action);
        require(sealed.waxed && !sealed.front.glowing && s.sign() == sealed &&
                s.strict->player(writer)->slots[hotbar_first].item == items::blue_dye && cues.size() == 1 &&
                cues[0].a >> 32 == std::to_underlying(sign_event::Action::denied), "wax denies edits and keeps the dye");
    }
}

CIRCUIT_TEST("sign support loss follows standing, side and ceiling attachments") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool hanging : {false, true}) for (bool side : {false, true}) {
        Board s(version);
        const auto face = side ? Direction::east : hanging ? Direction::down : Direction::up;
        const auto base = at.relative(opposite(face));
        s.step({place(base, blocks::stone()), Board::equip(hanging ? items::spruce_hanging_sign : items::spruce_sign),
                Board::hand(base, face, true)});
        const auto block = s.strict->block(s.level, at).value();
        require(is_sign(block) && hanging_sign(block) == hanging && s.sign().hanging == hanging, "chosen attachment");
        s.step({place(base, blocks::air())});
        if (hanging && side) {
            require(s.strict->block(s.level, at) == block && s.sign().hanging, "lateral hanging sign retains its state");
        } else {
            require(s.strict->block(s.level, at)->is_air() && s.count(TraceKind::level_event) == 1, "lost support");
        }
    }
}
} // namespace
