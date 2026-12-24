// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/sign.hpp>
#include <circuit/protocol/nbt.hpp>
#include <optional>

namespace circuit::server {
// Pass a position for a storage or command record. Trackers only see
// the two faces and wax flag. No representation exposes the editor.
[[nodiscard]] protocol::nbt::Tag sign_data(const gameplay::SignText&, int protocol,
                                            std::optional<contracts::BlockPos> full = {});
[[nodiscard]] std::optional<gameplay::SignRecord> read_sign_data(const protocol::nbt::Tag&, int protocol, bool hanging);
} // namespace circuit::server
