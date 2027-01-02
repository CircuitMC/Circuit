// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Save forms of the components that hold lists of small records: attribute
// modifiers, custom model data, book contents and player profiles. The shapes
// are those /data shows on both official servers.
namespace circuit::protocol::detail {

// How a release saves a text component inside another component: a string of
// JSON in 1.21.4, the component itself later. Neither accepts every tag.
struct TextForm {
    std::function<std::optional<nbt::Tag>(const nbt::Tag& network)> save;
    std::function<std::optional<nbt::Tag>(const nbt::Tag& saved)> load;
};

[[nodiscard]] bool record_component(std::string_view key) noexcept;
[[nodiscard]] std::optional<nbt::Tag> save_record(std::int32_t protocol, std::string_view key,
                                                  std::span<const std::byte>, const TextForm&);
[[nodiscard]] std::optional<Bytes> load_record(std::int32_t protocol, std::string_view key, const nbt::Tag&,
                                               const TextForm&);

// The records of an attribute_modifiers value, without their displays.
using AttributeRecord = ComponentCodec::AttributeRecord;
[[nodiscard]] std::optional<std::vector<AttributeRecord>> attribute_records(std::int32_t protocol, std::span<const std::byte>);

} // namespace circuit::protocol::detail
