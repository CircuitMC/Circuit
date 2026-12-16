// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <circuit/storage/filesystem.hpp>

namespace circuit::storage::detail {

// Private to column staging. Never retain an encoded column after stage()
// returns. A successful flush leaves directory durability to the caller.
class ColumnWrites {
public:
    explicit ColumnWrites(Filesystem& fs) : fs_(fs) {}
    ~ColumnWrites();
    ColumnWrites(const ColumnWrites&) = delete;
    ColumnWrites& operator=(const ColumnWrites&) = delete;

    Status stage(const Path& path, std::span<const std::byte> bytes);
    Status flush();

private:
    struct Pending {
        Path tmp, path;
        int fd{-1};
    };
    Filesystem& fs_;
    std::array<Pending, 32> pending_;
    std::size_t count_{}, bytes_{};
};

} // namespace circuit::storage::detail
