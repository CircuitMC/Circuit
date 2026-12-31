// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test {
// Require identical state and canonical bytes, and return what the reader made.
storage::Checkpoint round_trip(const storage::Checkpoint& saved);
} // namespace circuit::test
