// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/tool_use.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("tool transformations keep the actual hand and reject unrelated or malformed payloads") {
    static_assert(static_cast<unsigned>(TraceKind::tool_use) == 78);
    for (auto action : {ToolUse::strip, ToolUse::scrape, ToolUse::wax_off, ToolUse::wax_on,
                        ToolUse::till, ToolUse::flatten, ToolUse::extinguish}) {
        for (std::uint8_t slot = hotbar_first; slot <= offhand_slot; ++slot) {
            const ToolUseEvent used{action, slot};
            TraceRecord record{{17, Phase::commands, 2, 3}, TraceKind::tool_use, {-1, 60, -7}, 11, 42, used.payload()};
            require(tool_use_data(record) == used && describe(record).find("tool_use") != std::string::npos, "event");
            record.c |= std::uint64_t{1} << 16;
            require(tool_use_data(record) == ToolUseEvent{action, slot, true}, "broken tool");
            record.c |= std::uint64_t{1} << 17;
            require(!tool_use_data(record), "unknown extension");
            record.c = used.payload();
            record.kind = TraceKind::block_changed;
            require(!tool_use_data(record), "different event");
        }
    }
    for (auto payload : {0x2400, 0x2408, 0x2301, 0x2e01}) {
        TraceRecord record{};
        record.kind = TraceKind::tool_use;
        record.c = payload;
        require(!tool_use_data(record), "action or hand out of range");
    }
}
} // namespace
