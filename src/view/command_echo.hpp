// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/net/link.hpp>
#include <circuit/protocol/nbt.hpp>
#include <functional>
#include <string_view>
#include <vector>

namespace circuit::view {
// Whether operators other than the caller read this reply. Queries, lists
// and messages stay private. The keys are those official servers broadcast
// for 150 commands of each version (tests/fixtures/commands/echo-*.txt).
[[nodiscard]] bool broadcast_reply(std::string_view key);

// The line the other operators read: "[alice: Set the time to 1000]".
[[nodiscard]] protocol::nbt::Tag operator_line(protocol::nbt::Tag author, protocol::nbt::Tag reply);

// An outbox for the replies of one command. It passes everything on, except
// that sendCommandFeedback=false drops the caller's successful replies, and
// repeats broadcast replies to the listed operators.
class CommandEcho final : public net::Outbox {
public:
    struct Audience {
        std::function<bool()> feedback{}; // asked after the command has run
        std::int32_t system_chat{}; // the packet id
        std::function<std::vector<net::ConnId>()> operators{};
        std::function<net::Bytes(protocol::nbt::Tag reply)> line{}; // a packet
    };
    CommandEcho(net::Outbox& out, net::ConnId caller, Audience audience)
        : out_(out), caller_(caller), audience_(std::move(audience)) {}
    void send(net::ConnId to, std::span<const std::byte> packet) override;
    void send(net::ConnId to, const net::Frame& frames) override { out_.send(to, frames); }
    void send(std::span<const net::ConnId> to, const net::Frame& frames) override { out_.send(to, frames); }
    [[nodiscard]] net::Frame share(std::span<const std::byte> packet) override { return out_.share(packet); }
    void kick(net::ConnId to, std::string_view reason) override { out_.kick(to, reason); }
    void flush() override { out_.flush(); }

private:
    net::Outbox& out_;
    net::ConnId caller_;
    Audience audience_;
};
} // namespace circuit::view
