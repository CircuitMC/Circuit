// SPDX-License-Identifier: AGPL-3.0-only
#include "listener.hpp"
#include "inbox.hpp"
#include "login.hpp"
#include "outbox.hpp"
#include "../server/refusal.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/protocol/packets.hpp>
#include <pace/runtime/operation.hpp>
#include <arpa/inet.h>
#include <array>
#include <cmath>
#include <format>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace circuit::net {
namespace {
using protocol::Bound;
using protocol::State;
using protocol::Writer;
using namespace std::chrono_literals;

// The simulation chooses the sample. Both releases show at most twelve
// profiles. Omit the whole field if the published selection is invalid.
std::string status_sample(const PlayerListing& listing) {
    if (listing.sample.empty() || listing.sample.size() > listing.online || listing.sample.size() > 12) return {};
    std::string sample;
    for (const auto& player : listing.sample) {
        if (!sample.empty()) sample += ',';
        if (!player) {
            sample += R"({"id":"00000000-0000-0000-0000-000000000000","name":"Anonymous Player"})";
            continue;
        }
        // A login name has at most 16 UTF-16 units. Bound the input before
        // scanning UTF-8, even when the source is supplied by an embedder.
        if (player->uuid == protocol::Uuid{} || player->name.empty() || player->name.size() > 3 * 16) return {};
        const auto units = protocol::utf16_units(player->name);
        if (!units || *units > 16) return {};
        sample += std::format(R"({{"id":"{}","name":"{}"}})", player->uuid.text(), server::json_escape(player->name));
    }
    return R"(,"sample":[)" + std::move(sample) + ']';
}

pace::task<void> wait_for_drain() {
    co_await pace::this_context().sleep_for(std::chrono::steady_clock::duration::max());
}

// The drain notification interrupts only this sleep. Stop and errors
// still unwind the enclosing read, including an already cancelled wait.
pace::task<void> pause_reader(pace::cancellation_token drained) {
    try {
        co_await pace::with_cancellation(drained, wait_for_drain());
    } catch (const std::system_error& error) {
        if (error.code() != std::errc::operation_canceled || !drained.cancelled()) throw;
    }
    (co_await pace::this_task::cancellation()).throw_if_cancelled();
}
} // namespace

// Linux reports a queued client's network error at accept, and which ones
// depends on the network, a firewall or a security module. Resource pressure
// is temporary as well. Only an unusable listener ends the loop.
bool ends_accepting(const std::error_code& code) {
    using enum std::errc;
    return code == bad_file_descriptor || code == not_a_socket || code == invalid_argument || code == bad_address;
}

std::string address_group(const std::string& address) {
    in6_addr six{};
    if (inet_pton(AF_INET6, address.c_str(), &six) != 1) return address;
    const auto* bytes = reinterpret_cast<const char*>(&six);
    if (IN6_IS_ADDR_V4MAPPED(&six)) {
        char four[INET_ADDRSTRLEN]{};
        return inet_ntop(AF_INET, bytes + 12, four, sizeof four);
    }
    return std::string(bytes, 8);
}

// Reserve on the owning reactor before spawning, including tasks that
// have yet to run. Play may move to a new coroutine after a read batch.
struct Listener::Permit {
    explicit Permit(std::size_t& available) : remaining(&available) { --available; }
    Permit(Permit&& other) noexcept : remaining(std::exchange(other.remaining, nullptr)) {}
    ~Permit() { release(); }

    void release() {
        if (auto* count = std::exchange(remaining, nullptr)) ++*count;
    }
    std::size_t* remaining;
};

// Counts a connection of an address group from accept until it joins or ends.
struct Listener::Waiting {
    Waiting() = default;
    Waiting(std::map<std::string, std::size_t>& groups, std::string group)
        : groups(&groups), group(std::move(group)) { ++groups[this->group]; }
    Waiting(Waiting&& other) noexcept : groups(std::exchange(other.groups, nullptr)), group(std::move(other.group)) {}
    Waiting& operator=(Waiting&& other) noexcept {
        std::swap(groups, other.groups);
        std::swap(group, other.group);
        return *this;
    }
    ~Waiting() { release(); }

    void release() {
        if (auto* all = std::exchange(groups, nullptr))
            if (const auto it = all->find(group); !--it->second) all->erase(it);
    }
    std::map<std::string, std::size_t>* groups{};
    std::string group;
};

struct Listener::Session {
    Session(Permit permit, PacketStream stream, std::shared_ptr<ConnectionPeer> peer, pace::cancellation_token stop)
        : permit(std::move(permit)), stream(std::move(stream)), peer(std::move(peer)) { closing.link(stop); }

    Permit permit;
    PacketStream stream;
    std::shared_ptr<ConnectionPeer> peer;
    pace::cancellation_source closing;
    bool kicked{};
    PacketRate rate{};
};

Listener::Listener(pace::io_context& io, pace::tcp::endpoint endpoint, PlayHost& host, const ListenerConfig& config)
    // One exclusive kernel listener per endpoint, even across processes.
    : ids_(config.reactor), listener_(io, std::move(endpoint), {.reuse_port = false}),
      host_(host), inbox_(dynamic_cast<BoundedInbox*>(&host)), capacity_(config.max_connections),
      available_(capacity_), waiting_limit_(config.max_waiting_per_address), timeout_(config.timeout), status_(config.status), rate_limit_(config.rate_limit) {
    const auto bundle = contracts::BundleRegistry::find(config.version);
    const auto* ids = bundle ? protocol::PacketIds::for_protocol((*bundle)->protocol) : nullptr;
    if (!ids) throw std::invalid_argument("no packet table for " + config.version);
    if (!available_) throw std::invalid_argument("connection limit must be positive");
    if (timeout_.count() <= 0) throw std::invalid_argument("connection timeout must be positive");
    if (!config.max_queued_bytes || !config.max_staged_bytes || config.write_timeout.count() <= 0)
        throw std::invalid_argument("play output limits must be positive");
    if (config.offline_login && config.verify_session) throw std::invalid_argument("conflicting login modes");
    if (config.secure_chat && !config.verify_session) throw std::invalid_argument("secure chat requires online login");
    if (config.offline_login || config.verify_session) login_ = std::make_unique<Login>(**bundle, config);
    if (login_ && config.play_input) output_ = std::make_shared<Output>(io, ids->protocol(), config);
    intention_ = ids->id(State::handshaking, Bound::serverbound, "intention");
    request_ = ids->id(State::status, Bound::serverbound, "status_request");
    ping_ = ids->id(State::status, Bound::serverbound, "ping_request");
    pong_ = ids->id(State::status, Bound::clientbound, "pong_response");
    response_id_ = ids->id(State::status, Bound::clientbound, "status_response");
    online_players_ = config.online_players;
    game_version_ = (*bundle)->game_version;
    motd_ = config.motd;
    max_players_ = config.max_players;
    player_listing_ = config.player_listing;
    before_online_ = std::format(
        R"({{"version":{{"name":"{}","protocol":{}}},{}"description":"{}","players":{{"max":{},"online":)",
        (*bundle)->game_version, ids->protocol(),
        config.favicon.empty() ? "" : std::format(R"("favicon":"{}",)", server::json_escape(config.favicon)),
        server::json_escape(config.motd), config.max_players);
    // Preserve the fixed empty array for count-only embedders.
    if (!player_listing_) after_online_ = R"(,"sample":[])";
    after_online_ += config.secure_chat ? R"(},"enforcesSecureChat":true})" : "}}";
    // Validate the escaped text before accepting any connections. An
    // initially empty server must also fit the widest count it can publish.
    const auto widest = online_players_ || player_listing_ ? std::to_string(UINT32_MAX) : "0";
    Writer().string(before_online_ + widest + after_online_);
}

std::shared_ptr<const Bytes> Listener::status_response() {
    // One load per request. A change of consent need not change the count.
    const auto listing = player_listing_ ? player_listing_->load(std::memory_order_acquire) : nullptr;
    const auto online = listing ? listing->online : (online_players_ ? online_players_->load(std::memory_order_relaxed) : 0u);
    if (!response_ || listing != last_listing_ || online != last_online_) {
        const auto prefix = before_online_ + std::to_string(online);
        auto json = prefix + (listing ? status_sample(*listing) : std::string{}) + after_online_;
        // The base response was checked at startup. An optional profile
        // sample must never push it beyond the codec's UTF-16 limit.
        if (listing && json.size() > protocol::max_string_units) {
            const auto units = protocol::utf16_units(json);
            if (!units || *units > protocol::max_string_units) json = prefix + after_online_;
        }
        response_ = std::make_shared<const Bytes>(protocol::encode_frame(Writer().varint(response_id_).string(json).bytes()));
        last_listing_ = listing;
        last_online_ = online;
    }
    return response_;
}

// The answer to clients older than 1.7. Those before 1.4 get less.
Bytes Listener::legacy_response(bool modern) const {
    const auto listing = player_listing_ ? player_listing_->load(std::memory_order_acquire) : nullptr;
    const auto online = listing ? listing->online : (online_players_ ? online_players_->load(std::memory_order_relaxed) : 0u);
    std::u16string text;
    const auto add = [&](std::string_view part) {
        // Checked as the text of the status at startup.
        for (std::size_t i = 0; i < part.size();) {
            const auto first = static_cast<unsigned char>(part[i]);
            const unsigned size = first < 0x80 ? 1 : first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
            char32_t code = size == 1 ? first : first & (0x7fu >> size);
            for (unsigned k = 1; k < size && i + k < part.size(); ++k) code = code << 6 | (static_cast<unsigned char>(part[i + k]) & 0x3f);
            i += size;
            if (code >= 0x10000) {
                text += static_cast<char16_t>(0xd7c0 + (code >> 10));
                text += static_cast<char16_t>(0xdc00 | (code & 0x3ff));
            } else text += static_cast<char16_t>(code);
        }
    };
    const auto numbers = std::array{std::to_string(online), std::to_string(max_players_)};
    if (modern) {
        // 127 is no protocol that a client of that age could speak.
        add("\u00a71");
        for (const std::string_view part : {std::string_view("127"), std::string_view(game_version_), std::string_view(motd_),
                                            std::string_view(numbers[0]), std::string_view(numbers[1])}) {
            text += u'\0';
            add(part);
        }
    } else {
        add(motd_);
        for (const auto& number : numbers) {
            text += u'\u00a7';
            add(number);
        }
    }
    Writer reply;
    reply.u8(0xff).u16(static_cast<std::uint16_t>(text.size()));
    for (const auto unit : text) reply.u16(unit);
    return reply.take();
}

Listener::~Listener() {
    if (output_) output_->stop();
}

std::unique_ptr<Outbox> Listener::outbox() const {
    if (!output_) throw std::logic_error("play transport is disabled");
    return Output::producer(output_);
}

void Listener::start() {
    if (started_ || accepting_.token().cancelled()) return;
    listener_.context().spawn(accept());
    started_ = true;
}

void Listener::end_accept() {
    retry_.cancel();
    if (accepting_.request_cancellation()) listener_.close();
}

void Listener::stop() {
    end_accept();
    if (output_) output_->stop();
    stopping_.request_cancellation();
}

pace::task<void> Listener::shutdown() {
    end_accept();
    if (output_) output_->disconnect("translate:multiplayer.disconnect.server_shutdown");
    // Bound the final writes even if a client has stopped reading.
    const auto until = std::chrono::steady_clock::now() + 2s;
    while (available_ != capacity_ && std::chrono::steady_clock::now() < until)
        co_await listener_.context().sleep_for(10ms);
    stop();
}

pace::task<void> Listener::accept() {
    auto& io = listener_.context();
    // Bound synchronous completions on a busy listener. A fresh root
    // gives other ready tasks a turn and bounds stack use on GCC 13.
    for (unsigned i = 0; i < 32 && !accepting_.token().cancelled(); ++i) {
        std::optional<pace::tcp::stream> socket;
        try {
            socket.emplace(co_await listener_.accept());
        } catch (const std::system_error& e) {
            if (accepting_.token().cancelled() || io.stopped()) co_return;
            if (ends_accepting(e.code())) throw;
            retry_ = io.call_after(25ms, [this] {
                if (!accepting_.token().cancelled()) listener_.context().spawn(accept());
            });
            co_return;
        }
        if (!available_) continue; // refuse without reading or allocating a connection task
        Waiting waiting;
        if (waiting_limit_) {
            std::string group;
            try {
                group = address_group(socket->remote_endpoint().address);
            } catch (const std::system_error&) {
                continue; // it has already gone
            }
            // While half the slots are free, a burst from one address is
            // served, such as the players of a proxy after a restart.
            const auto held = waiting_.find(group);
            if (available_ <= capacity_ / 2 && held != waiting_.end() && held->second >= waiting_limit_) continue;
            waiting = Waiting(waiting_, std::move(group));
        }
        io.spawn(connection(Permit(available_), std::move(waiting), std::move(*socket), pace::deadline::after(timeout_)));
    }
    if (!accepting_.token().cancelled()) io.spawn(accept());
}

pace::task<void> Listener::connection(Permit permit, Waiting waiting, pace::tcp::stream socket, pace::deadline deadline) {
    PacketStream stream(std::move(socket));
    std::optional<JoinRequest> request;
    try {
        request = co_await pace::with_options({.cancellation = accepting_.token(), .deadline = deadline}, negotiate(stream));
        if (request) request = co_await pace::with_options({.cancellation = accepting_.token()}, login_->configure(stream, std::move(*request)));
    } catch (const std::exception&) {
        // A read or write failure, the deadline, shutdown or input that could
        // not be processed affects only this client.
        co_return;
    }
    if (!request || accepting_.token().cancelled()) co_return;
    const auto id = ids_.acquire();
    if (!id) co_return;
    auto peer = std::make_shared<ConnectionPeer>(*id, login_->protocol_number());
    request->peer = peer;
    auto session = std::make_shared<Session>(std::move(permit), std::move(stream), peer, stopping_.token());
    if (output_) {
        // Register before publishing the join. A consumer can respond
        // immediately, even before admit() returns to the reactor.
        output_->attach(peer, [this, weak = std::weak_ptr(session)](bool overflow) {
            if (auto live = weak.lock(); live && !live->peer->closed()) {
                if (overflow) finish(*live);
                else live->stream.socket().context().spawn(write(std::move(live)));
            }
        });
    }
    if (inbox_) {
        if (inbox_->try_admit(std::move(*request)) != BoundedInbox::Admission::accepted) {
            if (output_) output_->detach(*id);
            ids_.unpublished(*id);
            co_return;
        }
    } else {
        host_.admit(std::move(*request));
    }
    waiting.release();
    if (output_) co_await play(std::move(session));
    else finish(*session);
}

double Listener::PacketRate::received(std::chrono::steady_clock::time_point now) {
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now - since).count();
    if (seconds > 0) {
        mean = .75 * mean + .25 * count;
        count = 0;
        // Silent seconds only lower the mean. The first one decides.
        const auto peak = mean;
        if (seconds > 1) mean *= std::pow(.75, static_cast<double>(seconds - 1));
        since += std::chrono::seconds(seconds);
        ++count;
        return peak;
    }
    ++count;
    return mean;
}

pace::task<bool> Listener::read_batch(PacketStream& stream, ConnId id, PacketRate& rate) {
    // Bound each reactor turn by both packet count and decoded bytes.
    // A single legal packet may exceed the turn budget and is delivered whole.
    BoundedInbox::Room room;
    std::size_t bytes = 0;
    for (unsigned i = 0; i < 32 && bytes < 64 * 1024; ++i) {
        if (stopping_.token().cancelled()) co_return false;
        if (inbox_ && (!room.packets || !room.bytes)) {
            // Once either quota is full, stop before decoding or reading
            // another frame. TCP can then apply back pressure to this peer.
            const auto space = inbox_->room_for(id, 1);
            if (!space) co_return false; // it has left
            room = *space;
            if (room.drained.can_be_cancelled()) co_await pause_reader(room.drained);
        }
        auto packet = co_await stream.read();
        if (!packet && output_ && !stream.decoder.fault().empty() && !stopping_.token().cancelled()) {
            // The writer owns the last packet, as below.
            output_->disconnect(id, server::refusal::generic(stream.decoder.fault()));
            co_await wait_for_drain();
        }
        if (!packet || !protocol::open_packet(*packet) || stopping_.token().cancelled()) co_return false;
        if (rate_limit_ && rate.received(std::chrono::steady_clock::now()) > rate_limit_) {
            // The writer owns the final packet. Take no more input meanwhile.
            if (!output_) co_return false;
            output_->disconnect(id, "translate:disconnect.exceeded_packet_rate");
            co_await wait_for_drain();
        }
        if (inbox_) {
            // A packet may fit the limit but exceed the remaining room.
            // Keep only this decoded packet until the current prefix is taken.
            if (packet->size() > room.bytes) {
                if (packet->size() > inbox_->limits_.bytes) co_return false;
                const auto space = inbox_->room_for(id, packet->size());
                if (!space) co_return false;
                room = *space;
                if (room.drained.can_be_cancelled()) co_await pause_reader(room.drained);
            }
            --room.packets;
            room.bytes -= packet->size();
        }
        bytes += packet->size();
        // The host receives the original packet id and fields synchronously.
        // Only the view interprets the version-specific play payload.
        host_.receive(id, std::move(*packet));
    }
    co_return true;
}

pace::task<void> Listener::play(std::shared_ptr<Session> session) {
    // Never move the socket while a write is outstanding. Each direction
    // schedules a fresh root after a bounded amount of synchronous work.
    if (session->peer->closed()) co_return;
    bool more = false;
    try {
        more = co_await pace::with_cancellation(session->closing.token(),
                                                read_batch(session->stream, session->peer->id(), session->rate));
    } catch (const std::exception&) {
        // A cancelled or failed read ends only this connection, and so does a
        // packet that cannot be taken.
    }
    if (session->peer->closed()) co_return;
    auto& io = session->stream.socket().context();
    if (session->kicked && !io.stopped()) {
        // Both socket operations have now ended. Half-close and discard a
        // bounded tail so unread input cannot reset the final disconnect.
        try {
            co_await pace::with_cancellation(stopping_.token(), session->stream.socket().close_gracefully());
        } catch (const std::system_error&) {
            // Shutdown or peer failure still retires this connection once.
        }
    } else if (more && !io.stopped()) {
        io.spawn(play(std::move(session)));
        co_return;
    }
    finish(*session);
}

pace::task<void> Listener::write(std::shared_ptr<Session> session) {
    if (session->peer->closed()) co_return;
    const auto id = session->peer->id();
    decltype(output_->next(id)) batch;
    try {
        batch = output_->next(id);
        if (batch.count == 0) {
            finish(*session);
            co_return;
        }
        Bytes joined;
        if (batch.count > 1) {
            joined.reserve(batch.bytes);
            for (std::size_t i = 0; i < batch.count; ++i) {
                const auto& frame = *batch.frames[i];
                joined.insert(joined.end(), frame.begin(), frame.end());
            }
        }
        const auto& frames = batch.count == 1 ? *batch.frames.front() : joined;
        co_await pace::with_options({.cancellation = session->closing.token(), .deadline = batch.deadline}, session->stream.write(frames));
    } catch (const std::exception&) {
        finish(*session);
        co_return;
    }
    if (session->peer->closed()) co_return;
    const bool more = output_->complete(id, batch);
    auto& io = session->stream.socket().context();
    if (batch.last) {
        // The read task owns graceful close, including when it is paused
        // for inbox capacity. No further write can follow a kick.
        session->kicked = true;
        session->closing.request_cancellation();
    } else if (io.stopped()) finish(*session);
    else if (more) io.spawn(write(std::move(session)));
}

void Listener::finish(Session& session) {
    if (session.peer->closed()) return;
    const auto id = session.peer->id();
    session.closing.request_cancellation();
    session.stream.socket().close();
    session.permit.release();
    if (output_) output_->detach(id);
    session.peer->close();
    host_.leave(id);
    ids_.release(id);
}

pace::task<std::optional<Bytes>> read_packet(pace::tcp::stream& socket, protocol::FrameDecoder& decoder, auth::Cfb8* decrypt) {
    std::array<std::byte, 1024> buffer;
    // Every successful read advances by at least one byte. No legal frame
    // needs more reads than its body plus a three-byte length prefix.
    auto next = decoder.next();
    constexpr auto max_reads = protocol::FrameLimits{}.max_frame + 3;
    for (std::size_t reads = 0; next && !*next && reads < max_reads; ++reads) {
        if (reads && reads % 16 == 0) co_await socket.context().yield();
        const auto count = co_await socket.read_some(buffer);
        if (count == 0) co_return std::nullopt;
        const auto input = std::span(buffer).first(count);
        if (decrypt) decrypt->apply(input);
        if (!decoder.feed(input)) co_return std::nullopt;
        next = decoder.next();
    }
    if (!next) co_return std::nullopt;
    co_return std::move(*next);
}

pace::task<std::optional<JoinRequest>> Listener::negotiate(PacketStream& stream) {
    auto& socket = stream.socket();
    // A 255-unit address takes at most 765 bytes. Leave room for the packet
    // id, protocol number, length, port and intention, even if overencoded.
    protocol::FrameDecoder decoder({.max_frame = 1024, .max_buffered = 4096});
    {
        std::array<std::byte, 1024> first;
        const auto count = co_await socket.read_some(first);
        // Two bytes tell the older ping apart from a long first packet, whose
        // number follows its length.
        if (count && first[0] == std::byte{0xfe} && !(count > 2 && first[2] == std::byte{})) {
            if (!status_) co_return std::nullopt;
            co_await socket.write_all(legacy_response(count > 1 && first[1] == std::byte{1}));
            co_await socket.close_gracefully();
            co_return std::nullopt;
        }
        if (!count || !decoder.feed(std::span(first).first(count))) co_return std::nullopt;
    }
    auto hello = co_await read_packet(socket, decoder);
    if (!hello) co_return std::nullopt;
    auto handshake = protocol::open_packet(*hello);
    if (!handshake || handshake->id != intention_) co_return std::nullopt;
    auto& fields = handshake->fields;
    // A status probe can use a different protocol number (including -1).
    const auto version = fields.varint();
    if (!version || !fields.string(255) || !fields.u16()) co_return std::nullopt;
    const auto intent = fields.varint();
    if (!intent || fields.remaining()) co_return std::nullopt;
    if (login_ && (*intent == 2 || *intent == 3))
        co_return co_await login_->run(stream, decoder, *version, *intent == 3);
    if (*intent != 1 || !status_) co_return std::nullopt;

    // One optional status request, then a ping. A ping can also arrive
    // directly after the handshake.
    for (unsigned step = 0; step < 2; ++step) {
        auto packet = co_await read_packet(socket, decoder);
        if (!packet) co_return std::nullopt;
        auto view = protocol::open_packet(*packet);
        if (!view) co_return std::nullopt;
        if (step == 0 && view->id == request_ && !view->fields.remaining()) {
            // Another request may refresh the cache while this write is suspended.
            const auto reply = status_response();
            co_await socket.write_all(*reply);
            continue;
        }
        if (view->id != ping_) co_return std::nullopt;
        const auto value = view->fields.i64();
        if (!value || view->fields.remaining()) co_return std::nullopt;
        const auto reply = protocol::encode_frame(Writer().varint(pong_).i64(*value).bytes());
        co_await socket.write_all(reply);
        co_await socket.close_gracefully();
        co_return std::nullopt;
    }
    co_return std::nullopt;
}

} // namespace circuit::net
