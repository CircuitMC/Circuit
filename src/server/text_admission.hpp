// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>
#include <optional>

namespace circuit::server {

// Checks a text component from a client or a pack with the grammar that the
// official servers apply to a creative slot (recorded in
// tests/fixtures/component_admission). A client that receives other text
// closes its connection, so such text must not enter the world. Returns the
// text to keep, or nothing when the release refuses it.
//
// Three parts are replaced by what a client shows for them, because they are
// not checked here: a selector with options becomes its pattern, and a hover
// or click event is left out when its item components or its dialog cannot be
// verified.
[[nodiscard]] std::optional<protocol::nbt::Tag> admit_text(const protocol::nbt::Tag& text,
                                                           const protocol::ComponentCodec& codec,
                                                           const protocol::ComponentContext& context);

// `context` for components from a client: every NBT value in them is checked
// as above, or against the fields of its component.
[[nodiscard]] protocol::ComponentContext admission_context(const protocol::ComponentCodec& codec,
                                                           protocol::ComponentContext context);

} // namespace circuit::server
