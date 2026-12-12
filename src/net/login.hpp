// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "listener.hpp"
#include "../server/wire.hpp"
#include <circuit/contracts/version.hpp>
#include <string_view>

namespace circuit::net {

// Immutable for one listener. Each negotiation has its own decoder and
// identity. Public-table configuration frames are shared across connections.
class OfflineLogin {
public:
    OfflineLogin(const contracts::VersionBundle& bundle, std::int32_t threshold);
    [[nodiscard]] std::int32_t protocol_number() const { return wire_.protocol(); }
    pace::task<std::optional<JoinRequest>> run(pace::tcp::stream& socket, protocol::FrameDecoder& handshake,
                                               std::int32_t client_protocol) const;

private:
    server::Wire wire_;
    std::string_view release_;
    std::int32_t threshold_;
    Bytes compression_, offer_, shared_core_, with_data_;
};

} // namespace circuit::net
