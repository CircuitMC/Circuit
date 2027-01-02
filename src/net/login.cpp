// SPDX-License-Identifier: AGPL-3.0-only
#include "login.hpp"
#include "../server/access.hpp"
#include "../server/common_payload.hpp"
#include "../server/refusal.hpp"
#include "../server/server_data.hpp"
#include "../server/dialog_pack.hpp"
#include <circuit/auth.hpp>
#include <algorithm>
#include <charconv>
#include <expected>
#include <format>
#include <ranges>
#include <stdexcept>
#include <utility>

namespace circuit::net {
namespace {
using protocol::State;
using protocol::Writer;

constexpr unsigned key_bits = 1024;

std::optional<protocol::Uuid> wire_uuid(const std::string& text) {
    if (text.size() != 36) return std::nullopt;
    std::string compact = text;
    std::erase(compact, '-');
    if (compact.size() != 32) return std::nullopt;
    protocol::Uuid uuid;
    const char* p = compact.data();
    const auto high = std::from_chars(p, p + 16, uuid.high, 16);
    const auto low = std::from_chars(p + 16, p + 32, uuid.low, 16);
    if (high.ec != std::errc{} || low.ec != std::errc{} || high.ptr != p + 16 || low.ptr != p + 32 ||
        uuid == protocol::Uuid{} || uuid.text() != text) return std::nullopt;
    return uuid;
}

// A client of another release may send a different hello. Refuse it by its
// handshake alone. The bound between the two texts is the recorded one.
std::string version_refusal(std::int32_t client_protocol, std::string_view release) {
    return std::format(R"({{"translate":"multiplayer.disconnect.{}","with":["{}"]}})",
                       client_protocol < 754 ? "outdated_client" : "incompatible", release);
}

// The first packet of a login has to be the name. Each other one has its own
// answer, and so has a name that cannot be used. The error is a kick reason.
std::expected<std::string, std::string> claimed_name(const server::Wire& wire, const Bytes& hello) {
    namespace refusal = server::refusal;
    auto view = protocol::open_packet(hello);
    if (!view) return std::unexpected(refusal::generic(refusal::undecodable("hello")));
    const auto packet = wire.ids().name(State::login, protocol::Bound::serverbound, view->id);
    if (!packet) return std::unexpected(refusal::generic(refusal::unknown(view->id)));
    if (*packet == "custom_query_answer" || *packet == "cookie_response")
        return std::unexpected("translate:multiplayer.disconnect.unexpected_query_response");
    constexpr std::string_view state = "java.lang.IllegalStateException: ";
    if (*packet != "hello")
        return std::unexpected(refusal::generic(std::string(state) + (*packet == "key" ? "Unexpected key packet" :
                                                                      "Unexpected login acknowledgement packet")));
    auto name = view->fields.string(16);
    if (!name || !view->fields.uuid()) return std::unexpected(refusal::generic(refusal::undecodable("hello")));
    if (view->fields.remaining())
        return std::unexpected(refusal::generic(refusal::oversized("login", "hello", view->fields.remaining())));
    if (!auth::valid_player_name(*name))
        return std::unexpected(refusal::generic(std::string(state) + "Invalid characters in username"));
    return std::move(*name);
}

std::optional<Bytes> shared_secret(const server::Wire& wire, const auth::RsaKeyPair& keys, const Bytes& challenge,
                                   const Bytes& packet) {
    auto view = protocol::open_packet(packet);
    if (!view || view->id != wire.serverbound(State::login, "key")) return std::nullopt;
    constexpr auto size = key_bits / 8;
    const auto secret = view->fields.prefixed_bytes(size);
    const auto token = view->fields.prefixed_bytes(size);
    if (!secret || !token || secret->size() != size || token->size() != size || view->fields.remaining())
        return std::nullopt;
    auto key = keys.decrypt(*secret);
    const auto echo = keys.decrypt(*token);
    if (!key || key->size() != 16 || !echo || *echo != challenge) return std::nullopt;
    return std::move(*key);
}

std::optional<Bytes> success_frame(const server::Wire& wire, const Identity& identity, std::int32_t threshold) {
    const auto uuid = wire_uuid(identity.uuid);
    if (!uuid || !auth::valid_player_name(identity.name)) return std::nullopt;
    std::vector<server::ProfileProperty> properties;
    for (const auto& p : identity.properties) properties.push_back({p.name, p.value, p.signature});
    try {
        return protocol::encode_frame(wire.login_success(*uuid, identity.name, properties), threshold);
    } catch (const std::length_error&) {
        // A provider's profile may contain strings outside the wire limits.
        return std::nullopt;
    }
}

std::optional<bool> shares_packs(protocol::Reader& r, std::string_view release, std::string_view experiment) {
    const auto count = r.length(64, 3);
    if (!count) return std::nullopt;
    // Only the complete offered list selects shared definitions. Still
    // parse every entry so a malformed alternative cannot select fallback.
    const auto selected = data::split_experiments(experiment);
    bool exact = *count == selected.size() + 1;
    for (std::size_t i = 0; i < *count; ++i) {
        const auto ns = r.string(), pack = r.string(), version = r.string();
        if (!ns || !pack || !version) return std::nullopt;
        if (*ns != "minecraft" || (exact && *pack != (i == 0 ? "core" : selected[i - 1])) || *version != release) exact = false;
    }
    return exact;
}

Bytes resource_offer(const server::Wire& wire, const ResourcePackOffer& pack) {
    Writer w;
    w.varint(wire.ids().id(State::configuration, protocol::Bound::clientbound, "resource_pack_push"))
     .uuid(pack.id).string(pack.url).string(pack.sha1, 40).boolean(pack.required).boolean(pack.prompt || pack.component);
    if (pack.component) protocol::nbt::write_network(w, *pack.component);
    else if (pack.prompt) protocol::nbt::write_network(w, protocol::nbt::text(*pack.prompt));
    return w.take();
}

Bytes resource_declined(const server::Wire& wire) {
    Writer w;
    w.varint(wire.ids().id(State::configuration, protocol::Bound::clientbound, "disconnect"));
    auto reason = protocol::nbt::Tag::compound();
    reason.set("translate", protocol::nbt::text("multiplayer.requiredTexturePrompt.disconnect"));
    protocol::nbt::write_network(w, reason);
    return w.take();
}

enum class PackReply { wait, decline, finish };

std::optional<PackReply> resource_reply(protocol::Reader& r) {
    // Both releases use the response on this connection even for a different
    // UUID. There is a single outstanding pack, never a cross-peer lookup.
    if (!r.uuid()) return std::nullopt;
    const auto status = r.varint();
    if (!status) return std::nullopt;
    switch (*status) {
    case 3: case 4: return PackReply::wait; // Accepted or downloaded.
    case 1: return PackReply::decline;
    case 0: case 2: case 5: case 6: case 7: return PackReply::finish;
    default: return std::nullopt;
    }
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
        !filtering || !listings || !particles || *particles < 0 || *particles > 2) return false;
    join.locale = std::move(*locale);
    join.view_distance = static_cast<std::uint8_t>(std::max<int>(2, *distance));
    join.skin_parts = *parts;
    join.main_hand = static_cast<std::uint8_t>(*hand);
    join.allow_server_listings = *listings;
    join.chat_visibility = static_cast<std::uint8_t>(*chat);
    return true;
}

pace::task<void> refuse(PacketStream& stream, const Bytes& frame) {
    co_await stream.write(frame);
    // As for play kicks, drain a bounded tail so pipelined input cannot
    // reset the socket before the peer reads the disconnect.
    co_await stream.socket().close_gracefully();
}
} // namespace

void PacketStream::enable_encryption(std::span<const std::byte> secret) {
    in_.emplace(secret, auth::Cfb8::Direction::decrypt);
    out_.emplace(secret, auth::Cfb8::Direction::encrypt);
    decoder.transform_unread([this](auto tail) { in_->apply(tail); });
}

pace::task<void> PacketStream::write(const Bytes& frames) {
    if (!out_) {
        co_await socket_.write_all(frames);
    } else {
        // Precomputed frames are shared by every connection.
        auto encrypted = frames;
        out_->apply(encrypted);
        co_await socket_.write_all(encrypted);
    }
}

Login::Login(const contracts::VersionBundle& bundle, const ListenerConfig& config)
    : verify_(config.verify_session), wire_(bundle.protocol), release_(bundle.game_version),
      threshold_(config.compression_threshold), online_(config.online_players), capacity_(config.max_players),
      question_interval_(std::max(config.timeout / 2, std::chrono::milliseconds(1))),
      accepts_transfers_(config.accepts_transfers), local_operators_(config.local_operators), access_(config.access) {
    if (config.resource_pack) validate_resource_pack_offer(*config.resource_pack);
    auto tables = config.data;
    if (online_) {
        const auto id = wire_.ids().id(State::login, protocol::Bound::clientbound, "login_disconnect");
        const auto reply = Writer().varint(id).string(R"({"translate":"multiplayer.disconnect.server_full"})").take();
        full_ = protocol::encode_frame(reply);
    }
    if (verify_) keys_.emplace(auth::RsaKeyPair::generate(key_bits));
    if (!tables) {
        auto loaded = server::load_server_data(bundle, {});
        if (!loaded) throw std::invalid_argument(loaded.error());
        tables = std::make_shared<const server::ServerData>(std::move(*loaded));
    } else {
        if (const auto protocol = tables->experiment_protocol(); protocol && *protocol != bundle.protocol)
            throw std::invalid_argument("experimental data does not match " + std::string(bundle.id));
        // The enchantment packet sits between base registries. Data packs
        // can also append registries, without renumbering any base entry.
        const auto* base = server::synced_registries(bundle.schema.registries);
        const auto same = [](const auto& a, const auto& b) { return a.registry == b.registry && a.entries == b.entries; };
        auto fixed = tables->registries | std::views::filter([](const auto& r) { return r.registry != "minecraft:enchantment"; });
        // A pack's entries follow the game's own.
        const auto extends = [&](const auto& a, const auto& b) {
            return tables->pack_registries ? a.registry == b.registry && std::ranges::mismatch(a.entries, b.entries).in1 == a.entries.end() : same(a, b);
        };
        if (!base || std::ranges::mismatch(*base, fixed, extends).in1 != base->end())
            throw std::invalid_argument("configured registries do not match " + std::string(bundle.id));
    }
    const auto* own = tables->pack_registries.get();
    const auto definitions = tables->registry_packets();
    if (threshold_ >= 0) compression_ = protocol::encode_frame(wire_.set_compression(threshold_));

    Writer offer, shared, data;
    const auto add = [this](Writer& out, const Bytes& packet) { out.raw(protocol::encode_frame(packet, threshold_)); };
    add(offer, wire_.config_plugin_message("minecraft:brand", Writer().string("circuit").bytes()));
    if (!config.bug_report_link.empty()) {
        const server::Wire::Link link{config.bug_report_link};
        add(offer, wire_.server_links(State::configuration, std::span(&link, 1)));
    }
    experiment_ = tables->experiment();
    const auto features = data::feature_flags(experiment_);
    add(offer, wire_.feature_flags({features.begin(), features.end()}));
    add(offer, wire_.known_packs(release_, experiment_));
    // Only a matching, unchanged dialog registry can be resolved from
    // the client's core pack. A custom entry needs its definition on
    // both paths. Keep the other registries' negotiated layouts intact.
    const auto* dialogs = tables->dialogs.get();
    if (dialogs && bundle.protocol != 772) throw std::invalid_argument("unsupported dialog registry");
    if (own) for (const auto& packet : own->shared) add(shared, packet);
    else for (const auto& r : tables->registries) {
        if (dialogs && dialogs->extended && r.registry == "minecraft:dialog") add(shared, dialogs->packet);
        else add(shared, wire_.registry_data(r.registry, r.entries));
    }
    if (definitions.empty()) {
        const auto* fallback = server::registries_with_data(bundle.schema.registries);
        if (!fallback) throw std::invalid_argument("no fallback registries");
        for (const auto& r : *fallback) add(data, wire_.registry_data(r.registry, r.entries));
        if (dialogs) {
            add(data, dialogs->packet);
            if (dialogs->group) add(data, wire_.update_tags({*dialogs->group}));
        }
        with_data_.layout = RegistryLayout::minimal;
    } else {
        for (const auto& packet : definitions) add(data, packet);
    }
    if (!tables->tags.empty()) {
        const auto tags = protocol::encode_frame(wire_.update_tags(tables->tags), threshold_);
        shared.raw(tags);
        if (!definitions.empty()) data.raw(tags);
    }
    auto last = protocol::encode_frame(wire_.finish_configuration(), threshold_);
    if (const auto& pack = config.resource_pack) {
        resource_finish_ = std::move(last);
        last = protocol::encode_frame(resource_offer(wire_, *pack), threshold_);
        if (pack->required) resource_declined_ = protocol::encode_frame(resource_declined(wire_), threshold_);
    }
    shared.raw(last);
    data.raw(last);
    offer_ = offer.take();
    shared_core_.frames = shared.take();
    with_data_.frames = data.take();
}

pace::task<std::optional<Identity>> Login::verify_online(PacketStream& stream, const std::string& name) const {
    const auto challenge = auth::random_bytes(4);
    const auto& der = keys_->public_der();
    const auto request = protocol::encode_frame(wire_.encryption_request(der, challenge, true));
    co_await stream.write(request);
    const auto response = co_await stream.read();
    if (!response) co_return std::nullopt;
    const auto secret = shared_secret(wire_, *keys_, challenge, *response);
    if (!secret) {
        const auto failure = protocol::encode_frame(wire_.login_disconnect("Invalid encryption response"));
        co_await refuse(stream, failure);
        co_return std::nullopt;
    }

    // Even a verification failure after a valid key exchange is encrypted.
    stream.enable_encryption(*secret);
    const auth::login_request login{name, auth::login_hash("", *secret, der), der};
    auto profile = co_await verify_(login);
    if (!profile || !profile->verified) {
        const bool unavailable = !profile && profile.error() != auth::error::rejected;
        const auto reason = unavailable ? "Authentication servers are unavailable" : "Failed to verify username";
        const auto failure = protocol::encode_frame(wire_.login_disconnect(reason));
        co_await refuse(stream, failure);
        co_return std::nullopt;
    }
    co_return std::move(*profile);
}

pace::task<std::optional<JoinRequest>> Login::run(PacketStream& stream, protocol::FrameDecoder& handshake,
                                                std::int32_t client_protocol, bool transfer) const {
    // This is a login intent. It conveys no account identity or permission.
    if (transfer && !accepts_transfers_) {
        const auto refusal = protocol::encode_frame(wire_.transfers_disabled());
        co_await refuse(stream, refusal);
        co_return std::nullopt;
    }
    if (client_protocol != wire_.protocol()) {
        const auto refusal = protocol::encode_frame(wire_.login_refused(version_refusal(client_protocol, release_)));
        co_await refuse(stream, refusal);
        co_return std::nullopt;
    }
    // Lift the handshake-specific size limit without losing pipelined input.
    bool copied = false;
    handshake.transform_unread([&](auto tail) { copied = stream.decoder.feed(tail).has_value(); });
    if (!copied) co_return std::nullopt;
    const auto hello = co_await stream.read();
    if (!hello) co_return std::nullopt;
    const auto name = claimed_name(wire_, *hello);
    if (!name) {
        const auto disconnect = protocol::encode_frame(wire_.login_disconnect(name.error()));
        co_await refuse(stream, disconnect);
        co_return std::nullopt;
    }

    JoinRequest join;
    if (verify_) {
        auto identity = co_await verify_online(stream, *name);
        if (!identity) co_return std::nullopt;
        join.identity = std::move(*identity);
    } else {
        auto offline = auth::offline_authenticator{}.authenticate({*name, {}, {}}, std::chrono::steady_clock::now());
        if (!offline) co_return std::nullopt;
        join.identity = {std::move(offline->uuid), std::move(offline->name), false, {}};
    }

    const auto frame = success_frame(wire_, join.identity, threshold_);
    if (!frame) {
        const auto disconnect = protocol::encode_frame(wire_.login_disconnect("Authentication returned an invalid profile"));
        co_await refuse(stream, disconnect);
        co_return std::nullopt;
    }
    // This snapshot does not reserve a slot. Sessions also checks capacity
    // when several players finish configuration in the same tick.
    const bool full = online_ && online_->load(std::memory_order_relaxed) >= capacity_;
    if (access_) {
        join.remote_address = stream.socket().remote_endpoint().address;
        const auto uuid = server::access::uuid(join.identity.uuid);
        if (!uuid) co_return std::nullopt;
        const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
        const bool allow_operator = join.identity.verified || local_operators_;
        if (const auto why = access_->refusal(*uuid, join.remote_address, full, now, allow_operator)) {
            const auto refusal = protocol::encode_frame(wire_.login_refused(why->json()));
            co_await refuse(stream, refusal);
            co_return std::nullopt;
        }
    } else if (full) {
        co_await refuse(stream, full_);
        co_return std::nullopt;
    }
    if (!compression_.empty()) {
        co_await stream.write(compression_);
        stream.decoder.set_compression(threshold_);
    }
    co_await stream.write(*frame);
    const auto ack = co_await stream.read();
    if (!ack) co_return std::nullopt;
    const auto acknowledged = protocol::open_packet(*ack);
    if (!acknowledged || acknowledged->id != wire_.serverbound(State::login, "login_acknowledged") ||
        acknowledged->fields.remaining()) {
        // The client already left the login behind and would not know the text.
        co_return std::nullopt;
    }
    co_return join;
}

pace::task<std::optional<JoinRequest>> Login::configure(PacketStream& stream, JoinRequest join) const {
    using Clock = std::chrono::steady_clock;
    // Each write has to end in the time that a silent client has.
    const auto timely = [this](pace::task<void> work) {
        return pace::with_deadline(pace::deadline::after(2 * question_interval_), std::move(work));
    };
    co_await timely(stream.write(offer_));

    namespace refusal = server::refusal;
    enum class Await { selection, pack, finish };
    auto awaiting = Await::selection;
    const Bytes* pending = nullptr;
    std::string reason;
    const auto fault = [&](std::string detail) { reason = refusal::generic(detail); };
    auto asking = Clock::now() + question_interval_;
    std::optional<std::int64_t> question;
    // A client with many channels may announce each of them, which both
    // official servers accept.
    for (unsigned count = 0; reason.empty(); ++count) {
        if (count && count % 8 == 0) co_await stream.socket().context().yield();
        std::optional<Bytes> packet;
        if (pending) {
            // Drain complete frames read alongside selection or a pack reply.
            // Buffered settings are legal. A peer cannot acknowledge an offer
            // or a finish that has not been sent yet.
            auto ready = stream.decoder.next();
            if (!ready) co_return std::nullopt;
            packet = std::move(*ready);
            if (!packet) {
                co_await timely(stream.write(*pending));
                pending = nullptr;
            }
        }
        while (!packet) {
            bool ended = false;
            // The boundary can report the time after the read has returned,
            // so the packet does not travel through its result.
            const auto read = [&]() -> pace::task<void> {
                packet = co_await stream.read();
                ended = !packet;
            };
            try {
                co_await pace::with_deadline(pace::deadline(asking), read);
            } catch (const std::system_error& error) {
                if (error.code() != std::errc::timed_out) co_return std::nullopt;
            }
            if (packet || (!ended && Clock::now() < asking)) continue;
            if (ended) co_return std::nullopt;
            if (question) {
                reason = "translate:disconnect.timeout";
                break;
            }
            asking += question_interval_;
            question = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
            co_await timely(stream.write(protocol::encode_frame(protocol::Writer().varint(
                wire_.ids().id(State::configuration, protocol::Bound::clientbound, "keep_alive")).i64(*question).take(), threshold_)));
        }
        if (!reason.empty()) break;
        auto message = protocol::open_packet(*packet);
        if (!message) co_return std::nullopt;
        const auto id = message->id;
        auto& fields = message->fields;
        const auto known = wire_.ids().name(State::configuration, protocol::Bound::serverbound, id);
        const auto name = known.value_or("");
        bool readable = true;
        if (!known) {
            fault(refusal::unknown(id));
        } else if (name == "select_known_packs") {
            const auto shared = shares_packs(fields, release_, experiment_);
            if (!shared) readable = false;
            else if (fields.remaining()) {
                // Refused below like every other packet with more in it.
            } else if (awaiting != Await::selection) co_return std::nullopt;
            else {
                const auto& batch = *shared ? shared_core_ : with_data_;
                pending = &batch.frames;
                join.registry_layout = batch.layout;
                awaiting = resource_finish_.empty() ? Await::finish : Await::pack;
            }
        } else if (name == "resource_pack") {
            const auto reply = resource_reply(fields);
            if (!reply) readable = false;
            else if (fields.remaining() || pending || awaiting != Await::pack || *reply == PackReply::wait) {
                // A reply to an offer that is not open changes nothing.
            } else if (*reply == PackReply::decline && !resource_declined_.empty()) {
                co_await timely(refuse(stream, resource_declined_));
                co_return std::nullopt;
            } else {
                pending = &resource_finish_;
                awaiting = Await::finish;
            }
        } else if (name == "client_information") {
            readable = client_information(fields, join);
        } else if (name == "finish_configuration") {
            // Before the server has finished, the acknowledgement is ignored.
            if (!fields.remaining() && !pending && awaiting == Await::finish) co_return join;
        } else if (name == "custom_payload") {
            readable = server::common::payload(fields).has_value();
        } else if (name == "custom_click_action") {
            readable = server::common::click(fields).has_value();
        } else if (name == "cookie_response") {
            readable = server::common::cookie(fields).has_value();
            // This listener has no outstanding cookie request.
            if (readable) reason = "translate:multiplayer.disconnect.unexpected_query_response";
        } else if (name == "keep_alive") {
            const auto answer = fields.i64();
            readable = answer.has_value();
            if (readable && !fields.remaining()) {
                if (question == *answer) question.reset();
                else reason = "translate:disconnect.timeout";
            }
        } else if (name == "pong") {
            readable = fields.i32().has_value();
        }
        if (!readable) fault(refusal::undecodable(name));
        else if (reason.empty() && fields.remaining()) fault(refusal::oversized("configuration", name, fields.remaining()));
    }
    // After the offer to finish, the client reads packets of the next state.
    if (!pending && awaiting == Await::finish) co_return std::nullopt;
    const auto error = protocol::encode_frame(wire_.config_disconnect(reason), threshold_);
    co_await timely(refuse(stream, error));
    co_return std::nullopt;
}

} // namespace circuit::net
