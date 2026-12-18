// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <memory>
#include <type_traits>
#include <utility>

namespace circuit::gameplay {

// Adjacent ticks can share an unchanged image. Only the canonical
// default has no allocation. Validation belongs to the image owner.
template<class Image>
class SharedSnapshot {
public:
    SharedSnapshot() = default;
    explicit SharedSnapshot(Image image) {
        if (image != Image{}) data_ = std::make_shared<const Image>(std::move(image));
    }
    [[nodiscard]] bool empty() const noexcept { return !data_; }
    [[nodiscard]] const Image& image() const noexcept(std::is_nothrow_default_constructible_v<Image>) {
        static const Image empty{};
        return data_ ? *data_ : empty;
    }
    bool operator==(const SharedSnapshot& other) const {
        return data_ == other.data_ || (data_ && other.data_ && *data_ == *other.data_);
    }

private:
    std::shared_ptr<const Image> data_;
};

} // namespace circuit::gameplay
