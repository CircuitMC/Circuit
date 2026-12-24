// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// The saved fields of the blocks that operators edit in a window of the
// client: structure blocks and jigsaw blocks. The mode of a structure block
// is also a property of its block state; the two are kept equal.
namespace circuit::contracts::editor {

inline constexpr std::size_t max_text = 32767;
inline constexpr std::int32_t max_offset = 48, max_side = 48;

enum class Mode : std::uint8_t { save, load, corner, data };
enum class Mirror : std::uint8_t { none, left_right, front_back };
enum class Rotation : std::uint8_t { none, clockwise_90, clockwise_180, counterclockwise_90 };

struct Structure {
    std::string name, author, metadata;
    BlockPos offset{0, 1, 0};
    // A detected size may exceed the 48 blocks that an edit can give.
    BlockPos size{};
    Mode mode{Mode::load};
    Mirror mirror{};
    Rotation rotation{};
    float integrity{1};
    std::int64_t seed{};
    bool ignore_entities{true}, powered{}, show_air{}, show_box{true};
    bool strict{}; // 1.21.8

    [[nodiscard]] bool valid() const noexcept;
    // A client can store an integrity that is not a number.
    bool operator==(const Structure&) const noexcept;
};

struct Jigsaw {
    std::string name{"minecraft:empty"}, target{"minecraft:empty"}, pool{"minecraft:empty"};
    std::string final_state{"minecraft:air"}; // kept as given, even when no block has this notation
    std::int32_t selection{}, placement{};
    bool rollable{true};

    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const Jigsaw&) const = default;
};

class Record {
    using Data = std::variant<Structure, Jigsaw>;
    std::shared_ptr<const Data> data_{};
public:
    Record() = default;
    explicit Record(Structure value) : data_(std::make_shared<const Data>(std::move(value))) {}
    explicit Record(Jigsaw value) : data_(std::make_shared<const Data>(std::move(value))) {}
    explicit operator bool() const noexcept { return bool(data_); }
    [[nodiscard]] const Structure* structure() const noexcept { return std::get_if<Structure>(data_.get()); }
    [[nodiscard]] const Jigsaw* jigsaw() const noexcept { return std::get_if<Jigsaw>(data_.get()); }
    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const Record& other) const {
        return data_ == other.data_ || (data_ && other.data_ && *data_ == *other.data_);
    }
};

// One form for journals, checkpoints and digests. Scalars are little endian.
[[nodiscard]] std::vector<std::byte> encode(const Record&);
[[nodiscard]] std::optional<Record> decode(std::span<const std::byte>);

// The full form of a resource name, with the namespace "minecraft" when none
// is given. No value: the text is not a name.
[[nodiscard]] std::optional<std::string> resource_name(std::string_view);
// Whether a name can be a file below a directory: no part of its path is
// empty, "." or "..".
[[nodiscard]] bool file_name(std::string_view) noexcept;
// Whether file systems also accept its length: 255 bytes for each part, of
// which the last ends in ".nbt".
[[nodiscard]] bool short_name(std::string_view) noexcept;

// What an operator asks for in the window of such a block. The first four are
// the buttons of a structure block in the order of its packet.
enum class Action : std::uint8_t { update, save, load, scan, generate };

// What a structure block tells the player who pressed a button.
enum class Answer : std::uint8_t {
    none, invalid_name, save_success, save_failure, load_success, load_prepare, load_missing, scan_success, scan_failure,
};
} // namespace circuit::contracts::editor
