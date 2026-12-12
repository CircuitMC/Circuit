// SPDX-License-Identifier: AGPL-3.0-only
#include "login.hpp"
#include "../server/server_data.hpp"
#include <circuit/auth.hpp>
#include <algorithm>
#include <charconv>
#include <expected>
#include <format>
#include <stdexcept>
#include <utility>

namespace circuit::net {
namespace {
using protocol::State;
using protocol::Writer;

// offline_authenticator returns a canonical UUID, independent of the UUID
// in the client's Hello.
protocol::Uuid wire_uuid(std::string text) {
    std::erase(text, '-');
    protocol::Uuid uuid;
    if (text.size() != 32) throw std::logic_error("invalid offline UUID");
    const char* p = text.data();
    const auto high = std::from_chars(p, p + 16, uuid.high, 16);
    const auto low = std::from_chars(p + 16, p + 32, uuid.low, 16);
    if (high.ec != std::errc{} || low.ec != std::errc{} || high.ptr != p + 16 || low.ptr != p + 32) throw std::logic_error("invalid offline UUID");
    return uuid;
}

std::expected<auth::authenticated_identity, std::string> authenticate(const server::Wire& wire, const Bytes& hello,
                                                                    std::int32_t client_protocol, std::string_view release) {
    auto view = protocol::open_packet(hello);
    if (!view || view->id != wire.serverbound(State::login, "hello")) return std::unexpected("Unexpected login packet");
    const auto name = view->fields.string(16);
    if (!name || !view->fields.uuid() || view->fields.remaining()) return std::unexpected("Malformed login");
    if (client_protocol != wire.protocol())
        return std::unexpected(std::format("This server runs Java Edition {} (protocol {})", release, wire.protocol()));
    auto identity = auth::offline_authenticator{}.authenticate({*name, {}, {}}, std::chrono::steady_clock::now());
    if (!identity) return std::unexpected("Invalid player name");
    return std::move(*identity);
}

std::optional<bool> shares_core(protocol::Reader& r, std::string_view release) {
    const auto count = r.length(64, 3);
    if (!count) return std::nullopt;
    bool known = false;
    for (std::size_t i = 0; i < *count; ++i) {
        const auto ns = r.string(), pack = r.string(), version = r.string();
        if (!ns || !pack || !version) return std::nullopt;
        if (*ns == "minecraft" && *pack == "core" && *version == release) known = true;
    }
    if (r.remaining()) return std::nullopt;
    return known;
}

bool client_information(protocol::Reader& r, JoinRequest& join) {
    auto locale = r.string(16);
    const auto distance = r.i8();
    const auto chat = r.varint();
    const auto colors = r.boolean();
    const auto parts = r.u8();
    const auto hand = r.varint();
    const auto filtering = r.boolean(), listings = r.boolean();
    const auto particles = r.varint();
    if (!locale || !distance || !chat || *chat < 0 || *chat > 2 || !colors || !parts || !hand || *hand < 0 || *hand > 1 ||
        !filtering || !listings || !particles || *particles < 0 || *particles > 2 || r.remaining()) return false;
    join.locale = std::move(*locale);
    join.view_distance = static_cast<std::uint8_t>(std::max<int>(2, *distance));
    join.skin_parts = *parts;
    join.main_hand = static_cast<std::uint8_t>(*hand);
    return true;
}
} // namespace

OfflineLogin::OfflineLogin(const contracts::VersionBundle& bundle, std::int32_t threshold)
    : wire_(bundle.protocol), release_(bundle.game_version), threshold_(threshold) {
    const auto tables = server::load_server_data(bundle, {});
    if (!tables) throw std::invalid_argument(tables.error());
    const auto* fallback = server::registries_with_data(bundle.schema.registries);
    if (!fallback) throw std::invalid_argument("no fallback registries");
    if (threshold >= 0) compression_ = protocol::encode_frame(wire_.set_compression(threshold));

    Writer offer, shared, data;
    const auto add = [threshold](Writer& out, const Bytes& packet) { out.raw(protocol::encode_frame(packet, threshold)); };
    add(offer, wire_.config_plugin_message("minecraft:brand", Writer().string("circuit").bytes()));
    add(offer, wire_.feature_flags({"minecraft:vanilla"}));
    add(offer, wire_.known_packs(release_));
    for (const auto& r : tables->registries) add(shared, wire_.registry_data(r.registry, r.entries));
    if (!tables->tags.empty()) add(shared, wire_.update_tags(tables->tags));
    for (const auto& r : *fallback) add(data, wire_.registry_data(r.registry, r.entries));
    add(shared, wire_.finish_configuration());
    add(data, wire_.finish_configuration());
    offer_ = offer.take();
    shared_core_ = shared.take();
    with_data_ = data.take();
}

pace::task<std::optional<JoinRequest>> OfflineLogin::run(pace::tcp::stream& socket, protocol::FrameDecoder& handshake,
                                                         std::int32_t client_protocol) const {
    // Lift the handshake-specific size limit without losing pipelined input.
    protocol::FrameDecoder decoder;
    bool copied = false;
    handshake.transform_unread([&](auto tail) { copied = decoder.feed(tail).has_value(); });
    if (!copied) co_return std::nullopt;
    const auto hello = co_await read_packet(socket, decoder);
    if (!hello) co_return std::nullopt;
    auto identity = authenticate(wire_, *hello, client_protocol, release_);
    if (!identity) {
        const auto disconnect = protocol::encode_frame(wire_.login_disconnect(identity.error()));
        co_await socket.write_all(disconnect);
        co_return std::nullopt;
    }
    if (!compression_.empty()) {
        co_await socket.write_all(compression_);
        decoder.set_compression(threshold_);
    }
    const auto success = wire_.login_success(wire_uuid(identity->uuid), identity->name, {});
    const auto frame = protocol::encode_frame(success, threshold_);
    co_await socket.write_all(frame);
    const auto ack = co_await read_packet(socket, decoder);
    if (!ack) co_return std::nullopt;
    const auto acknowledged = protocol::open_packet(*ack);
    if (!acknowledged || acknowledged->id != wire_.serverbound(State::login, "login_acknowledged") ||
        acknowledged->fields.remaining()) {
        const auto disconnect = protocol::encode_frame(wire_.login_disconnect("Unexpected login packet"), threshold_);
        co_await socket.write_all(disconnect);
        co_return std::nullopt;
    }
    co_await socket.write_all(offer_);

    JoinRequest join;
    join.identity = {std::move(identity->uuid), std::move(identity->name), false, {}};
    const Bytes* pending = nullptr;
    bool finish_sent = false;
    // Bound unrelated configuration traffic as well as synchronous completions.
    for (unsigned count = 0; count < 64; ++count) {
        if (count && count % 8 == 0) co_await socket.context().yield();
        std::optional<Bytes> packet;
        if (pending) {
            // Process complete frames already read alongside the selection.
            // Settings and plugin messages are legal here. A Finish here
            // cannot be a reply to a packet we have not yet sent.
            auto ready = decoder.next();
            if (!ready) break;
            packet = std::move(*ready);
            if (!packet) {
                co_await socket.write_all(*pending);
                pending = nullptr;
                finish_sent = true;
            }
        }
        if (!packet) packet = co_await read_packet(socket, decoder);
        if (!packet) co_return std::nullopt;
        auto message = protocol::open_packet(*packet);
        if (!message) break;
        const auto id = message->id;
        auto& fields = message->fields;
        if (id == wire_.serverbound(State::configuration, "select_known_packs")) {
            const auto core = shares_core(fields, release_);
            if (pending || finish_sent || !core) break;
            pending = *core ? &shared_core_ : &with_data_;
        } else if (id == wire_.serverbound(State::configuration, "client_information")) {
            if (!client_information(fields, join)) break;
        } else if (id == wire_.serverbound(State::configuration, "finish_configuration")) {
            if (!finish_sent || fields.remaining()) break;
            co_return join;
        } else if (!wire_.ids().name(State::configuration, protocol::Bound::serverbound, id)) {
            break;
        }
    }
    const auto error = protocol::encode_frame(wire_.config_disconnect("Invalid configuration"), threshold_);
    co_await socket.write_all(error);
    co_return std::nullopt;
}

} // namespace circuit::net
