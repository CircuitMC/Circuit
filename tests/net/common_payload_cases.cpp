// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/common_payload.hpp"
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <format>
#include <stdexcept>

namespace circuit::test {
namespace {
using protocol::Writer;
using protocol::Reader;
using protocol::State;
using protocol::Bytes;
using protocol::CodecError;
namespace common = server::common;

CIRCUIT_TEST("common packet limits distinguish missing and empty data and respect the protocol state") {
    const Bytes exact(5120, std::byte{33});
    for (int version : {769, 772}) {
        server::Wire wire(version);
        constexpr auto key = "test:marker";
        for (auto state : {State::login, State::configuration, State::play}) {
            const auto id = state == State::login ? 5 : state == State::configuration ? 0 :
                            version == 769 ? 0x16 : 0x15; // official packets reports
            require(wire.cookie_request(state, key) == Writer().u8(id).string(key).take(), "request state");
            if (state == State::login) {
                bool blocked{};
                try { (void)wire.store_cookie(state, key, exact); }
                catch (const std::invalid_argument&) { blocked = true; }
                require(blocked, "no login store");
                continue;
            }
            const auto store_id = state == State::configuration ? 10 : version == 769 ? 0x72 : 0x71;
            require(wire.store_cookie(state, key, exact) == Writer().u8(store_id).string(key).varint(5120).raw(exact).take(),
                    "inclusive 5 KiB boundary");
            bool blocked{};
            try { (void)wire.store_cookie(state, key, Bytes(5121)); }
            catch (const std::invalid_argument&) { blocked = true; }
            require(blocked, "reject overlong cookie");
        }
        for (int size : {-1, 0, 5120, 5121}) {
            Writer w;
            w.string(key).boolean(size >= 0);
            if (size >= 0) w.prefixed_bytes(Bytes(size));
            Reader reader(w.bytes());
            const auto result = common::cookie(reader);
            if (size > 5120) {
                require(!result && result.error() == CodecError::too_large, "inbound limit");
                continue;
            }
            require(result && result->key == key && result->value.has_value() == (size >= 0) &&
                    (size < 0 || result->value->size() == static_cast<std::size_t>(size)), "optional field");
            Reader again(w.bytes());
            require(!wire.parse_play(wire.serverbound(State::play, "cookie_response"), again),
                    "no pending request in standalone play");
        }
    }
}

CIRCUIT_TEST("opaque payloads and dialog actions stay inside the enclosing packet") {
    for (int version : {769, 772}) {
        server::Wire wire(version);
        const auto parse = [&](std::string_view name, const Writer& w) {
            Reader fields(w.bytes());
            const auto result = wire.parse_play(wire.serverbound(State::play, name), fields);
            return result && !*result && !fields.remaining();
        };
        require(parse("custom_payload", Writer().string("test:mod").raw(Bytes(32767))), "opaque bytes");
        require(!parse("custom_payload", Writer().string("test:mod").raw(Bytes(32768))), "inbound bound");
        require(!parse("custom_payload", Writer().string("BAD")), "resource id");
        require(parse("custom_payload", Writer().string("minecraft:brand").string("test")), "brand");
        require(!parse("custom_payload", Writer().string("minecraft:brand").string("test").u8(0)), "trailing brand");
        if (version != 772) continue;
        Writer fields;
        fields.string("test:event").varint(2);
        protocol::nbt::write_network(fields, protocol::nbt::Tag::compound());
        require(parse("custom_click_action", fields), "a value behind its length");
        require(!parse("custom_click_action", fields.u8(1)), "trailing click bytes");
        require(parse("custom_click_action", Writer().string("test:event").varint(1).u8(0)), "no value");
        require(!parse("custom_click_action", Writer().string("test:event").varint(0)), "no length");
        require(!parse("custom_click_action", Writer().string("test:event").varint(9).u8(10).u8(0)), "missing bytes");
        require(!parse("custom_click_action", Writer().string("test:event").varint(3).u8(10).u8(0).u8(0)), "bytes behind the value");
        // The largest values that tools/probe/topics/join/limits.py found.
        using protocol::nbt::Tag;
        using protocol::nbt::TagType;
        const auto accepts = [&](const Tag& tag) {
            Writer value;
            protocol::nbt::write_network(value, tag);
            return parse("custom_click_action", Writer().string("test:event").varint(static_cast<std::int32_t>(value.bytes().size())).raw(value.bytes()));
        };
        const auto many = [](std::size_t n, const Tag& item) {
            auto list = Tag::list(item.type());
            for (std::size_t i = 0; i < n; ++i) list.push(item);
            return list;
        };
        const auto named = [](std::size_t n) {
            auto fields = Tag::compound();
            for (std::size_t i = 0; i < n; ++i) fields.set(std::format("{:04x}", i), Tag::byte(0));
            return fields;
        };
        const auto nested = [](std::size_t n) {
            auto list = Tag::list(TagType::end);
            for (std::size_t i = 0; i < n; ++i) {
                auto outer = Tag::list(TagType::list);
                outer.push(std::move(list));
                list = std::move(outer);
            }
            return list;
        };
        for (std::size_t more : {0, 1}) {
            const std::string_view what = more ? "one too many" : "as many as allowed";
            require(accepts(Tag::byte_array(std::vector<std::int8_t>(32744 + more))) != (more == 1), what);
            require(accepts(Tag::long_array(std::vector<std::int64_t>(4093 + more))) != (more == 1), what);
            require(accepts(Tag::string(std::string(16366 + more, 'a'))) != (more == 1), what);
            require(accepts(many(2517 + more, Tag::byte(0))) != (more == 1), what);
            require(accepts(many(629 + more, Tag::compound())) != (more == 1), what);
            require(accepts(named(403 + more)) != (more == 1), what);
            require(accepts(nested(15 + more)) != (more == 1), what);
        }
    }
}
} // namespace
} // namespace circuit::test
