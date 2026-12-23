// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/vibration.hpp>
#include <circuit/gameplay/catalyst.hpp>
#include <circuit/gameplay/conduit.hpp>
#include <circuit/gameplay/end_gateway.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server {
[[nodiscard]] protocol::nbt::Tag vibration_listener(const std::optional<gameplay::vibration::Pending>&);
[[nodiscard]] bool read_vibration_listener(const protocol::nbt::Tag&, unsigned radius,
                                           std::optional<gameplay::vibration::Pending>&);
[[nodiscard]] protocol::nbt::Tag sensor_data(const gameplay::vibration::Sensor&, int protocol, contracts::BlockPos);
[[nodiscard]] std::optional<gameplay::vibration::SensorRecord> read_sensor_data(
    const protocol::nbt::Tag&, int protocol, bool calibrated);
[[nodiscard]] protocol::nbt::Tag shrieker_data(const gameplay::vibration::Shrieker&, int protocol, contracts::BlockPos);
[[nodiscard]] std::optional<gameplay::vibration::ShriekerRecord> read_shrieker_data(
    const protocol::nbt::Tag&, int protocol);
[[nodiscard]] protocol::nbt::Tag catalyst_data(const gameplay::catalyst::Cursors&, int protocol, contracts::BlockPos);
[[nodiscard]] std::optional<gameplay::catalyst::Record> read_catalyst_data(const protocol::nbt::Tag&, int protocol);
[[nodiscard]] protocol::nbt::Tag conduit_data(const gameplay::conduit::State&, int protocol,
                                              std::optional<contracts::BlockPos> pos = {});
[[nodiscard]] std::optional<gameplay::conduit::State> read_conduit_data(const protocol::nbt::Tag&, int protocol);
[[nodiscard]] protocol::nbt::Tag gateway_data(const gameplay::gateway::State&, int protocol,
                                              std::optional<contracts::BlockPos> pos = {});
[[nodiscard]] std::optional<gameplay::gateway::State> read_gateway_data(const protocol::nbt::Tag&, int protocol);
} // namespace circuit::server
