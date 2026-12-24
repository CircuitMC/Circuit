// SPDX-License-Identifier: AGPL-3.0-only
#include "../server/wire.hpp"
#include <circuit/protocol/statistics.hpp>
#include <stdexcept>

namespace circuit::server {

Bytes Wire::statistics(const contracts::Statistics& current, const contracts::Statistics& sent) const {
    const auto* tables = protocol::ContentTables::for_protocol(protocol_);
    if (!tables) throw std::invalid_argument("unsupported statistics protocol");

    protocol::Writer entries;
    std::int32_t count{};
    for (std::size_t i = 0; i < contracts::Statistics::groups; ++i) {
        const auto kind = static_cast<contracts::StatisticKind>(i);
        const auto& now = current.group(kind);
        const auto& prior = sent.group(kind);
        if (&now == &prior) continue;
        for (const auto& [name, value] : now) {
            if (const auto found = prior.find(name); found != prior.end() && found->second == value) continue;
            const auto id = protocol::statistic_id(*tables, kind, name);
            if (!id) throw std::invalid_argument("unknown award_stats registry value");
            entries.varint(static_cast<std::int32_t>(i)).varint(*id).varint(value);
            ++count;
        }
    }
    protocol::Writer fields;
    fields.varint(count).raw(entries.bytes());
    return packet(ids().id(protocol::State::play, protocol::Bound::clientbound, "award_stats"), fields);
}

} // namespace circuit::server
