// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/command_storage.hpp>
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/time.hpp>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace circuit::contracts {

// The saved item and an unopened table are alternatives. Only native
// checkpoints retain a player's partial excavation and its two deadlines.
struct Excavation {
    ItemStack item{};
    std::string table{};
    std::int64_t seed{};
    std::uint8_t strokes{};
    std::optional<Direction> face{};
    Tick ready{}, decay{};

    [[nodiscard]] bool valid(std::int32_t protocol = 0) const noexcept {
        if (!table.empty() && (!valid_storage_id(table) || item != ItemStack{} || strokes)) return false;
        if (table.empty() && seed) return false;
        if (item.empty()) {
            if (item != ItemStack{}) return false;
        } else if (item.count > max_stack_size ||
                   (protocol && !item.components.empty() && item.components.protocol() != protocol)) return false;
        if (!strokes) return !face && !ready && !decay;
        return strokes < 10 && face && *face <= Direction::east && ready && ready <= decay;
    }
    [[nodiscard]] std::uint8_t dust() const noexcept {
        return strokes >= 6 ? 3 : strokes >= 3 ? 2 : strokes ? 1 : 0;
    }
    bool operator==(const Excavation&) const = default;
};

class Brushable {
    std::shared_ptr<const Excavation> data_{};
public:
    Brushable() = default;
    explicit Brushable(Excavation e) : data_(std::make_shared<const Excavation>(std::move(e))) {}
    explicit operator bool() const noexcept { return bool(data_); }
    const Excavation& operator*() const noexcept { return *data_; }
    const Excavation* operator->() const noexcept { return data_.get(); }
    bool operator==(const Brushable& b) const {
        return data_ == b.data_ || (data_ && b.data_ && *data_ == *b.data_);
    }
};

} // namespace circuit::contracts
