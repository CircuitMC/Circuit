// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/commands.hpp>
#include <stdexcept>

namespace {
using namespace circuit::contracts;
using circuit::test::require;
}

CIRCUIT_TEST("pending command predicates visit remaining admissions in drain order without consuming them") {
    CommandQueue queue(4, 31);
    const auto& view = queue;
    require(view.all_pending([](auto, const auto&, auto) { return false; }), "no calls on an empty queue");
    require(queue.admit(SetDayTime{3}) == 31 && queue.admit(SetDayTime{6}) == 32 &&
            queue.admit(SetDayTime{7}, DimensionId::the_nether) == 33 &&
            queue.admit(SetDayTime{4}, DimensionId::the_end) == 34 && queue.cancel(32), "create a gap");
    const std::vector<Command> expected{{31, SetDayTime{3}, DimensionId::overworld},
                                        {33, SetDayTime{7}, DimensionId::the_nether},
                                        {34, SetDayTime{4}, DimensionId::the_end}};
    std::vector<Command> visited;
    const auto record = [&](std::uint64_t id, const CommandBody& body, DimensionId dimension) {
        visited.push_back({id, body, dimension});
        return true;
    };
    require(view.all_pending(record) && visited == expected, "retain IDs, bodies and their original dimensions");
    require(view.size() == 3 && view.can_admit(1) && !view.can_admit(2) && view.next_admission() == 35,
            "observation releases no quota and does not reserve an ID");
    require(queue.drain() == expected && view.all_pending(record) && visited == expected, "the original drain remains intact");
}

CIRCUIT_TEST("a pending predicate may stop or throw without cancelling or renumbering later commands") {
    CommandQueue queue(3, 47);
    for (const auto id : {47, 48, 49})
        require(queue.admit(SetDayTime{id}) == static_cast<std::uint64_t>(id), "ordered inputs");
    unsigned calls = 0;
    require(!queue.all_pending([&](auto id, const auto&, auto) {
                ++calls;
                return id != 48;
            }) && calls == 2, "stop on the first rejection");
    bool interrupted = false;
    try {
        (void)queue.all_pending([](auto id, const auto&, auto) {
            if (id == 48) throw std::runtime_error("interrupt projection");
            return true;
        });
    } catch (const std::runtime_error&) {
        interrupted = true;
    }
    require(interrupted && !queue.can_admit(1) && queue.cancel(48) && queue.admit(SetDayTime{50}) == 50,
            "failed inspection is not a cancellation");
    const auto batch = queue.drain();
    require(batch.size() == 3 && batch[0].admission == 47 && batch[1].admission == 49 &&
            batch[2].admission == 50 && queue.next_admission() == 51, "later cancellation and admission still apply");
}
