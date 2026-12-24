// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/codec.hpp>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// The boundary between the network layer (net lane: sockets, framing,
// encryption, login, on PACE) and the game side (view lane: what players see
// and do). Nothing here names PACE, sockets or threads of the network side.
//
// Threads: the network side runs its own threads (reactors). A Peer is used
// by one simulation thread at a time, the one that owns the player (one
// island; with one simulation thread, that thread), concurrently with the
// network side. An Outbox is used by one producing thread and hands its
// contents to the network side at flush(). All reactors publish to the same
// PlayHost. The simulation thread takes one batch from its Inbox per service
// loop, even when the world clock is paused.
namespace circuit::net {

using protocol::Bytes;

// One connection, as long as it lasts; the generation tells a reused slot
// apart.
struct ConnId {
    std::uint16_t reactor{};
    std::uint32_t slot{};
    std::uint32_t generation{};
    bool operator==(const ConnId&) const = default;
    auto operator<=>(const ConnId&) const = default;
};

// One or more complete wire frames (length-prefixed, compressed at the
// server's threshold), before encryption: the same bytes for every
// recipient. Immutable once made.
using Frame = std::shared_ptr<const Bytes>;

// The game side's handle of one connection in play.
class Peer {
public:
    virtual ~Peer() = default;
    [[nodiscard]] virtual ConnId id() const = 0;
    // The protocol number the client speaks (772: 1.21.8, 769: 1.21.4).
    [[nodiscard]] virtual std::int32_t protocol() const = 0;
    // Transport state only. The game processes a leave at its position in
    // the inbox, even if the connection has already closed while reading a
    // previous batch.
    [[nodiscard]] virtual bool closed() const = 0;
    // Bytes given to the network side for this connection and not yet
    // written: the back-pressure gauge. Above a soft mark the game sends only
    // what the player needs (no new chunks).
    [[nodiscard]] virtual std::size_t queued_bytes() const = 0;
};

// Outgoing packets of one producing thread. For one connection, what one
// outbox sends is written in the order it was sent; packets of several
// outboxes for one connection are ordered by their flushes. A kick is the
// last item of its connection: what is sent to it afterwards is dropped.
// Sending never fails for lack of space. An outbox may hand its contents over
// before flush(), and closes a connection that cannot receive a packet.
class Outbox {
public:
    virtual ~Outbox() = default;
    // One packet (VarInt id followed by its fields) to one connection; the
    // outbox frames and compresses it.
    virtual void send(ConnId to, std::span<const std::byte> packet) = 0;
    // Pre-encoded frames to one connection, or to several.
    virtual void send(ConnId to, const Frame& frames) = 0;
    virtual void send(std::span<const ConnId> to, const Frame& frames) = 0;
    // Frames one packet once, for sending to many connections (a chunk to
    // every viewer). A packet too large for any frame yields an opaque frame
    // that closes every connection it is sent to.
    [[nodiscard]] virtual Frame share(std::span<const std::byte> packet) = 0;
    // Sends the disconnect packet with `reason` (text) and closes the
    // connection after it is written.
    virtual void kick(ConnId to, std::string_view reason) = 0;
    // Hands everything sent since the last flush to the network side.
    virtual void flush() = 0;
};

struct ProfileProperty {
    std::string name;
    std::string value;
    std::optional<std::string> signature;
    bool operator==(const ProfileProperty&) const = default;
};

// Who a completed login is.
struct Identity {
    std::string uuid;       // canonical form with dashes
    std::string name;
    bool verified{};        // confirmed by the session service (online mode); otherwise an offline identity
    std::vector<ProfileProperty> properties;
};

// Only a player who permits server listings may supply a public profile.
struct ListedPlayer {
    protocol::Uuid uuid;
    std::string name;
};

// The online count and the selected sample come from one simulation batch.
// Each nullopt represents one anonymous player and carries no identity.
struct PlayerListing {
    std::uint32_t online{};
    std::vector<std::optional<ListedPlayer>> sample;
    std::vector<std::string> query_names{}; // Only players who allow public listing.
};

// The registry IDs in play must refer to the tables sent to this connection.
// Minimal tables assign local IDs to the entries sent with their data.
enum class RegistryLayout : std::uint8_t { standard, minimal };

// A connection that finished login and configuration and enters play.
struct JoinRequest {
    std::shared_ptr<Peer> peer;
    Identity identity;
    std::string locale;            // as the client's information gave it
    std::uint8_t view_distance{8}; // the client's own setting, before the server's limit
    std::uint8_t skin_parts{};     // cape through hat, bits 0 through 6
    std::uint8_t main_hand{1};     // 0 left, 1 right
    bool allow_server_listings{};  // explicit consent to show this profile in server status
    RegistryLayout registry_layout{RegistryLayout::standard};
    std::uint8_t chat_visibility{}; // 0 full, 1 commands only, 2 hidden
    std::string remote_address{}; // transport address from the accepted TCP socket
};

// Producers publish one join, zero or more raw play packets and one leave
// for each admitted connection. A failed login produces no events. The full
// ConnId identifies every operation, so late input or closure of a reused
// slot cannot affect its new generation.
class PlayHost {
public:
    virtual ~PlayHost() = default;
    virtual void admit(JoinRequest request) = 0;
    // Decrypted and inflated, with the VarInt packet id followed by the fields.
    // The network side bounds queued input per connection and applies TCP
    // back pressure when the consumer falls behind.
    virtual void receive(ConnId from, Bytes packet) = 0;
    virtual void leave(ConnId from) = 0;
};

struct Leave {};

struct InboundEvent {
    std::uint64_t arrival{};
    ConnId from;
    std::variant<JoinRequest, Bytes, Leave> payload;
};

struct InboundBatch {
    std::uint64_t cutoff{}; // last published arrival, unchanged for an empty batch
    std::vector<InboundEvent> events;
};

// The consumer side of the same inbox. Publication assigns consecutive
// arrival numbers starting at 1 across all connections and event kinds.
// Each take atomically detaches the complete prefix (previous cutoff, cutoff]
// in publication order. A reserved but unpublished number cannot advance the
// cutoff. Events published while processing the returned batch wait for the
// next take. A close never retracts input that was already published.
class Inbox {
public:
    virtual ~Inbox() = default;
    [[nodiscard]] virtual InboundBatch take_batch() = 0;
};

} // namespace circuit::net
