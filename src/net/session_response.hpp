// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth.hpp>
#include <circuit/net/link.hpp>
#include <pace/tls.hpp>
#include <expected>
#include <string_view>

namespace circuit::net::session {

using Result = std::expected<Identity, auth::error>;
using Body = std::expected<std::string, auth::error>;
pace::task<Body> read_body(pace::tls::stream& stream);
Result session_profile(std::string_view body, std::string_view name);

} // namespace circuit::net::session
