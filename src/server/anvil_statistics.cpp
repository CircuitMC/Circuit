// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_statistics.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/protocol/statistics.hpp>
#include <algorithm>
#include <array>
#include <limits>

namespace circuit::server::anvil::players {
namespace {
using auth::Json;
using contracts::StatisticKind;
using contracts::Statistics;

// Bound the number of JSON nodes before materializing them. A non-integral
// literal must not be rounded to a nearby integer by a floating-point parser.
bool bounded(std::string_view text) {
    bool quoted = false, escaped = false;
    std::size_t keys = 0;
    for (char c : text) {
        if (escaped) escaped = false;
        else if (quoted && c == '\\') escaped = true;
        else if (c == '"') quoted = !quoted;
        else if (!quoted) {
            if (c == ':' && ++keys > 2 + Statistics::groups + Statistics::max_entries) return false;
            if (c == '[' || c == '.' || c == 'e' || c == 'E') return false;
        }
    }
    return !quoted;
}
} // namespace

std::expected<Statistics, std::string> read_statistics(std::string_view text, const contracts::VersionBundle& bundle) {
    if (!bounded(text)) return std::unexpected("non-integral or oversized statistics");
    const auto root = Json::parse(text, 4);
    if (!root || root->kind() != Json::Kind::object || root->members().size() != 2)
        return std::unexpected("invalid statistics object");
    const auto* version = root->find("DataVersion");
    const auto* rows = root->find("stats");
    if (!version || version->kind() != Json::Kind::number || version->as_number() != bundle.data_version)
        return std::unexpected("wrong statistics DataVersion");
    if (!rows || rows->kind() != Json::Kind::object || rows->members().size() > Statistics::groups)
        return std::unexpected("invalid statistic categories");
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    if (!tables) return std::unexpected("missing statistic registry");
    const auto categories = contracts::statistic_names(bundle.protocol).kinds;
    Statistics result;
    std::array<bool, Statistics::groups> seen{};
    for (const auto& [name, group] : rows->members()) {
        const auto found = std::ranges::find(categories, name);
        if (found == categories.end()) return std::unexpected("unknown statistic category");
        const auto i = static_cast<unsigned>(found - categories.begin());
        if (seen[i] || group.kind() != Json::Kind::object || group.members().size() > Statistics::max_entries - result.size())
            return std::unexpected("invalid or repeated statistic group " + name);
        seen[i] = true;
        const auto kind = static_cast<StatisticKind>(i);
        for (const auto& [key, count] : group.members()) {
            if (count.kind() != Json::Kind::number || count.as_number() < std::numeric_limits<std::int32_t>::min() ||
                count.as_number() > std::numeric_limits<std::int32_t>::max())
                return std::unexpected("statistic outside signed integer range");
            if (key.size() > Statistics::max_name || result.group(kind).contains(key) ||
                !protocol::statistic_id(*tables, kind, key) ||
                !result.set(bundle.protocol, kind, key, static_cast<std::int32_t>(count.as_number())))
                return std::unexpected("unknown or repeated statistic in " + name);
        }
    }
    return result;
}

std::expected<std::string, std::string> write_statistics(const Statistics& stats, const contracts::VersionBundle& bundle) {
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    if (!tables || !protocol::valid_statistics(*tables, stats))
        return std::unexpected("statistics require the matching version's registries");
    const auto categories = contracts::statistic_names(bundle.protocol).kinds;
    std::string text = "{\"stats\":{";
    bool comma = false;
    for (unsigned i = 0; i < categories.size(); ++i) {
        const auto& values = stats.group(static_cast<StatisticKind>(i));
        if (values.empty()) continue;
        if (comma) text += ',';
        comma = true;
        // Both names come from the verified single-segment registries.
        text += "\"" + std::string(categories[i]) + "\":{";
        bool next = false;
        for (const auto& [name, value] : values) {
            if (next) text += ',';
            next = true;
            text += "\"" + name + "\":" + std::to_string(value);
        }
        text += '}';
    }
    return text + "},\"DataVersion\":" + std::to_string(bundle.data_version) + "}";
}
} // namespace circuit::server::anvil::players
