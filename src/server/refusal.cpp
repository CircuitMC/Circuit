// SPDX-License-Identifier: AGPL-3.0-only
#include "refusal.hpp"
#include "wire.hpp"
#include <format>
#include <utility>

namespace circuit::server::refusal {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
constexpr char separator = '\x1f';
constexpr std::string_view decoder = "io.netty.handler.codec.DecoderException: ";

struct Parts {
    std::string_view key, argument;
};

std::optional<Parts> split(std::string_view reason) {
    if (!reason.starts_with("translate:")) return {};
    reason.remove_prefix(10);
    const auto at = reason.find(separator);
    if (at == reason.npos) return Parts{reason, {}};
    return Parts{reason.substr(0, at), reason.substr(at + 1)};
}

// The prefix keeps an operator's own words from naming a key.
std::string_view words(std::string_view reason) {
    if (reason.starts_with("text:")) reason.remove_prefix(5);
    return reason;
}
} // namespace

std::string undecodable(std::string_view packet) {
    return std::format("{}Failed to decode packet 'serverbound/minecraft:{}'", decoder, packet);
}

std::string oversized(std::string_view state, std::string_view packet, std::size_t extra) {
    return std::format("{}java.io.IOException: Packet {}/serverbound/minecraft:{} was larger than I expected, found {} bytes "
                       "extra whilst reading packet serverbound/minecraft:{}", decoder, state, packet, extra, packet);
}

std::string unknown(std::int32_t id) { return std::format("{}Received unknown packet id {}", decoder, id); }

std::string generic(std::string_view detail) {
    return std::format("translate:disconnect.genericReason{}Internal Exception: {}", separator, detail);
}

Tag component(std::string_view reason) {
    const auto parts = split(reason);
    if (!parts) return protocol::nbt::text(std::string(words(reason)));
    auto result = Tag::compound();
    if (!parts->argument.empty()) {
        auto with = Tag::list(TagType::string);
        with.push(Tag::string(std::string(parts->argument)));
        result.set("with", std::move(with));
    }
    result.set("translate", Tag::string(std::string(parts->key)));
    return result;
}

std::string json(std::string_view reason) {
    const auto parts = split(reason);
    if (!parts) return std::format(R"({{"text":"{}"}})", json_escape(words(reason)));
    if (parts->argument.empty()) return std::format(R"({{"translate":"{}"}})", json_escape(parts->key));
    return std::format(R"({{"translate":"{}","with":["{}"]}})", json_escape(parts->key), json_escape(parts->argument));
}
} // namespace circuit::server::refusal
