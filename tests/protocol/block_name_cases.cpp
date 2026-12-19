// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/content.hpp>

namespace circuit::test {
namespace {
CIRCUIT_TEST("block registry ids round trip through the names of the selected content release") {
    for (const int version : {769, 772}) {
        const auto& tables = *protocol::ContentTables::for_protocol(version);
        const auto count = static_cast<std::int32_t>(tables.block_count());
        require(count > 0 && !tables.block_name(-1) && !tables.block_name(count), "outside the block registry");
        for (std::int32_t id = 0; id < count; ++id) {
            const auto name = tables.block_name(id);
            require(name && name->starts_with("minecraft:") && tables.block_id(*name) == id, "wire block id and name");
        }
        require(tables.block_name(version == 769 ? 862 : 869) == "minecraft:composter",
                "observed composter holder on each release");
    }
}
} // namespace
} // namespace circuit::test
