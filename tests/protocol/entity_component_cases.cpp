// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;

CIRCUIT_TEST("entity data uses a string id while bucket data accepts a compound without an id in either release") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const int first = version == 769 ? 47 : 49;
        require(codec.type_id("entity_data") == first && codec.type_id("bucket_entity_data") == first + 1 &&
                codec.type_id("block_entity_data") == first + 2, "versioned ids used by the gameplay checks");
        for (auto key : {"entity_data", "bucket_entity_data", "block_entity_data"}) {
            const auto type = codec.type_id(key).value();
            const bool bucket = codec.type_name(type) == "bucket_entity_data";
            const auto check = [&](const Tag& value, bool valid) {
                Writer raw;
                nbt::write_network(raw, value);
                const auto bytes = codec.from_save(type, value, {});
                const auto canonical = codec.canonical_value(type, raw.bytes(), {});
                require(bytes.has_value() == valid && canonical.has_value() == valid &&
                        codec.to_save(type, raw.bytes(), {}).has_value() == valid, key);
                if (valid)
                    require(*bytes == *canonical && codec.to_save(type, *bytes, {}).value() == nbt::canonical(value),
                            "exact stored values survive canonical network ordering");
            };
            check(Tag::string("{id:cow}"), false);
            check(Tag::int_(0), false);
            check(Tag::list(nbt::TagType::end), false);
            auto tag = Tag::compound();
            check(tag, bucket);
            tag.set("Age", Tag::int_(-100));
            tag.set("id", Tag::byte(2));
            check(tag, bucket);
            for (auto name : {"", "Bad name", "foo:unknown", "cow", "minecraft:sheep"}) {
                tag.set("id", Tag::string(name));
                check(tag, true);
            }
        }
    }
}
} // namespace
} // namespace circuit::test
