// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>

namespace circuit::contracts {

enum class BundleUse : std::uint8_t { insert = 1, failed, extract, drop };

[[nodiscard]] constexpr std::optional<BundleUse> bundle_use_data(const TraceRecord& event) noexcept {
    if (event.kind != TraceKind::bundle_use || event.c < static_cast<unsigned>(BundleUse::insert) ||
        event.c > static_cast<unsigned>(BundleUse::drop)) return {};
    return static_cast<BundleUse>(event.c);
}

} // namespace circuit::contracts
