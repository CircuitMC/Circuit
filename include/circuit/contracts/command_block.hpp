// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/components.hpp>
#include <circuit/contracts/text.hpp>
#include <memory>
#include <string>
#include <utility>

namespace circuit::contracts {

// The three block modes share one block entity. The mode, facing and
// conditional bit belong to the block state, not to this record.
enum class CommandBlockMode : std::uint8_t { sequence, automatic, redstone };

struct CommandMemory {
    static constexpr std::size_t max_command = 32767;
    static constexpr std::size_t max_component = 262144;
    std::string command;
    std::int32_t success{};
    std::int64_t last{-1};
    // Text components in the owning version's network NBT, without a
    // root name. No clock or console handle is kept in the world.
    Blob name{}, output{};
    bool track{true}, remember{true}, automatic{}, powered{}, condition{};

    [[nodiscard]] bool valid() const noexcept {
        return last >= -1 && (remember || last == -1) && (track || output.empty()) &&
            name.bytes().size() <= max_component && output.bytes().size() <= max_component &&
            utf16_length(command, max_command).has_value();
    }
    bool operator==(const CommandMemory&) const = default;
};

class CommandRecord {
public:
    CommandRecord() = default;
    explicit CommandRecord(CommandMemory value) : data_(std::make_shared<const CommandMemory>(std::move(value))) {}
    explicit operator bool() const noexcept { return bool(data_); }
    const CommandMemory& operator*() const noexcept { return *data_; }
    const CommandMemory* operator->() const noexcept { return data_.get(); }
    bool operator==(const CommandRecord& other) const noexcept {
        return data_ == other.data_ || (data_ && other.data_ && *data_ == *other.data_);
    }
private:
    std::shared_ptr<const CommandMemory> data_;
};
} // namespace circuit::contracts
