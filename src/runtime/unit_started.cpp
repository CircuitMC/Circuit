// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/runtime/fault.hpp>

// In a file of its own, so that a test program can wrap the symbol.
extern "C" void circuit_unit_started(const circuit::runtime::FaultUnit&) {}
