// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::contracts {

// Resource limits for Circuit's command storage, independent of the rule bundle.
inline constexpr std::size_t max_storage_id_bytes = 256;
[[nodiscard]] bool valid_storage_id(std::string_view id) noexcept;

// A nameless NBT compound. Keep entry order for command feedback and share
// immutable bytes across admission, prefix results and adjacent snapshots.
// The default is the empty compound, which removes a key on assignment.
class StorageValue {
public:
    static constexpr std::size_t max_bytes = 256u << 10;
    static constexpr std::size_t max_depth = 64;
    static constexpr std::size_t max_tags = 4096;
    static constexpr std::size_t max_fields = 512;

    StorageValue() = default;
    [[nodiscard]] static std::optional<StorageValue> read(std::span<const std::byte> bytes);
    // Consume one compound after its type and name in a saved data file.
    // Failure leaves the input span intact.
    [[nodiscard]] static std::optional<StorageValue> read_payload(std::span<const std::byte>& input);
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;
    [[nodiscard]] bool empty() const noexcept { return !data_; }
    bool operator==(const StorageValue& other) const noexcept {
        return data_ == other.data_ || (data_ && other.data_ && *data_ == *other.data_);
    }

private:
    std::shared_ptr<const std::vector<std::byte>> data_;
};

// The command front end resolves the source, path and operation against
// previously admitted writes. A replay needs just the resulting assignment.
struct CommandStorage {
    std::string id;
    StorageValue value;
    [[nodiscard]] bool valid() const noexcept { return valid_storage_id(id); }
    bool operator==(const CommandStorage&) const = default;
};

} // namespace circuit::contracts
