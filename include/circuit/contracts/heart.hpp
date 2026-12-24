// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>
#include <memory>

namespace circuit::contracts {

// Only the persistent UUID crosses the region/command boundary. A native
// restart also preserves the comparison strength and the running timers.
struct Heart {
    std::uint64_t high{}, low{};
    std::uint16_t absent{};
    std::uint8_t pulse{}, check{}, power{};

    [[nodiscard]] bool linked() const noexcept { return high || low; }
    [[nodiscard]] bool valid() const noexcept {
        return absent <= 30 && pulse <= 100 && check <= 32 && power <= 15 &&
               (linked() || (!absent && !pulse && !power));
    }
    [[nodiscard]] bool portable() const noexcept { return !absent && !pulse && !check && !power; }
    bool operator==(const Heart&) const = default;
};

class HeartRecord {
    std::shared_ptr<Heart> data_;
public:
    explicit operator bool() const noexcept { return bool(data_); }
    const Heart& operator*() const noexcept { return *data_; }
    const Heart* operator->() const noexcept { return data_.get(); }
    Heart& edit() {
        if (!data_) data_ = std::make_shared<Heart>();
        else if (!data_.unique()) data_ = std::make_shared<Heart>(*data_);
        return *data_;
    }
    bool operator==(const HeartRecord& other) const noexcept {
        return data_ == other.data_ || (data_ && other.data_ && *data_ == *other.data_);
    }
};

} // namespace circuit::contracts
