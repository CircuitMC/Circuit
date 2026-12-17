// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <expected>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::data { class DataPacks; }

namespace circuit::server {

// Direct local commands and data-pack functions share placement parsing,
// version-specific defaults, box traversal and the ordinary admission path.
std::vector<std::string_view> command_words(std::string_view text);
bool enqueue_placement(std::span<const std::string_view> args, contracts::BlockPos origin,
                       const contracts::VersionBundle& bundle, contracts::CommandQueue& queue);

class Functions {
public:
    static Functions compile(const contracts::VersionBundle& bundle, const data::DataPacks& packs);
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] std::span<const std::string> notes() const noexcept;

    // Only for an authorized local command. Validate and enqueue the entire
    // call in source order. Actual block effects are decided in the tick.
    [[nodiscard]] std::expected<std::size_t, std::string> enqueue(
        std::string_view name, contracts::BlockPos origin, const contracts::VersionBundle& bundle,
        std::string_view fingerprint, const std::map<std::string, std::int32_t>& rules,
        contracts::CommandQueue& queue) const;

private:
    struct Index;
    std::shared_ptr<const Index> index_;
};

} // namespace circuit::server
