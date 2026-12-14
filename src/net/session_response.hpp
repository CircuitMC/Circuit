// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth.hpp>
#include <circuit/net/link.hpp>
#include <pace/tls.hpp>
#include <expected>
#include <string_view>

namespace circuit::net::session {

using Result = std::expected<Identity, auth::error>;
pace::task<Result> read_response(pace::tls::stream& stream, std::string_view name);

} // namespace circuit::net::session
