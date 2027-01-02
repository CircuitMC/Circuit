// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <cstddef>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::server::function_macro {

// A source line owns its text. Placeholders record offsets into it so a
// copied function index cannot retain views of an old data pack.
struct Line {
    struct Slot { std::size_t start, end; };
    std::string text;
    std::vector<Slot> slots;
    [[nodiscard]] std::string_view name(Slot slot) const noexcept {
        return std::string_view(text).substr(slot.start + 2, slot.end - slot.start - 3);
    }
};
constexpr std::size_t max_source = 2000000;
[[nodiscard]] std::optional<Line> compile(std::string_view text);
[[nodiscard]] bool valid_parameter(std::string_view name);

// Shared by all forks and nested calls of one admitted command.
struct Budget {
    static constexpr std::size_t max_line = 65535;
    std::size_t bytes{1u << 20}, slots{65536}, bindings{65536}, lines{4096};
};

struct Error {
    enum Kind { missing, invalid, limit } kind;
    std::string name{};
};

// Bindings and their lazy string cache live only while preparing one
// function. Arguments must outlive the object.
class Bindings {
public:
    explicit Bindings(Budget& budget, bool modern) : budget_(budget), modern_(modern) {}
    [[nodiscard]] bool bind(const protocol::nbt::Tag& arguments);
    [[nodiscard]] std::expected<std::string, Error> expand(const Line& line);
private:
    struct Entry {
        const protocol::nbt::Tag* value;
        std::optional<std::string> rendered{};
    };
    Budget& budget_;
    bool modern_;
    std::map<std::string_view, Entry, std::less<>> values_;
};

} // namespace circuit::server::function_macro
