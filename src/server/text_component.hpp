// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <circuit/protocol/nbt.hpp>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::protocol { class ContentTables; }

// Text components of commands: every content type, with the parts that name
// entities, scores and stored data. The expected values are the replies of
// official servers in tests/fixtures/commands/text-*.
namespace circuit::server::text {
using protocol::nbt::Tag;

// The only member of an object that stands for a number of 1.21.8 that was
// written with its type, such as 2b or 1.5f, among the arguments of a
// translation. JSON alone would lose the type.
inline constexpr const char* typed_number = "\x01";

// Check one parsed argument and give it its network form. Selectors, scores
// and data paths keep their fields until resolve() replaces them. An item that
// an event shows may only have components that name no registry entries.
// `fault` receives what is wrong, in the words of the official servers.
// Saved names and prompts are read in part on 1.21.8: an unknown colour is
// left out.
struct Fault {
    std::string style;   // the whole message
    std::string content; // why no kind of text fits, unless just none does
};
[[nodiscard]] std::optional<Tag> read(const auth::Json&, const protocol::ContentTables&, Fault* fault = nullptr, bool partial = false);
// What the official servers say about a text that they refuse. Nothing when
// its words are not known.
[[nodiscard]] std::optional<std::string> refusal(const auth::Json&, const protocol::ContentTables&);
[[nodiscard]] std::optional<std::string> refusal(const Tag&, const protocol::ContentTables&);
// Whether a component still names something of the world.
[[nodiscard]] bool dynamic(const Tag&);
// Whether each receiver sees another text (a score of the holder "*").
[[nodiscard]] bool personal(const Tag&);

// The work that the dynamic parts of one command may cause, for all of its
// receivers together. Official servers have no such limit.
struct Budget {
    std::size_t parts{std::size_t{1} << 16}, bytes{std::size_t{1} << 22};
    // False when nothing is left.
    bool spend(std::size_t more_parts, std::size_t more_bytes) noexcept {
        if (more_parts > parts || more_bytes > bytes) return parts = bytes = 0, false;
        parts -= more_parts;
        bytes -= more_bytes;
        return true;
    }
    bool spend(const Tag&) noexcept;
};

// What the command's source can see. An empty optional means that a value
// cannot be read now, which is never the same as an absent one.
struct Source {
    std::function<std::optional<std::vector<Tag>>(std::string_view selector)> names;
    // The holder's value in the number format of its row or objective, or the
    // translation key of a failure. Nothing when the holder has none.
    using Score = std::expected<std::optional<Tag>, std::string_view>;
    std::function<Score(std::string_view holder, std::string_view objective)> score;
    // Values at a path; kind is "block", "entity" or "storage".
    std::function<std::optional<std::vector<Tag>>(std::string_view kind, std::string_view where, std::string_view path)> values;
    // Copies of a source share it.
    std::shared_ptr<Budget> budget = std::make_shared<Budget>();
};
// The error is a translation key, or empty when something is unavailable.
[[nodiscard]] std::expected<Tag, std::string_view> resolve(const Tag&, const Source&, const protocol::ContentTables&);
} // namespace circuit::server::text
