// SPDX-License-Identifier: AGPL-3.0-only
#include "resources.hpp"
#include <fstream>
#include <new>
#include <sstream>
#include <stdexcept>
#include <string>

namespace circuit::bench {
thread_local Resources* Resources::active = nullptr;

void Resources::request(contracts::ChunkKey key, std::size_t& counter) {
    ++counter;
    // Exclude allocations by the observer itself. If insertion throws, the
    // measurement fails and the enclosing Collect scope unwinds.
    active = nullptr;
    columns.insert(key);
    active = this;
}

void Resources::visit(contracts::ChunkKey key) {
    active = nullptr;
    storage.insert(key);
    active = this;
}

std::size_t peak_rss_kib() {
    // ru_maxrss can include the launcher footprint from before exec.
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);) {
        if (!line.starts_with("VmHWM:")) continue;
        std::istringstream fields(line.substr(6));
        std::size_t value;
        std::string unit;
        if (fields >> value >> unit && value && unit == "kB") return value;
        break;
    }
    throw std::runtime_error("process peak RSS unavailable");
}
} // namespace circuit::bench

// The Linux benchmark target wraps these three operator new symbols at
// link time. Count successful calls from the binary and its static libraries.
extern "C" void* __real__Znwm(std::size_t);
extern "C" void* __real__Znam(std::size_t);
extern "C" void* __real__ZnwmRKSt9nothrow_t(std::size_t, const std::nothrow_t&) noexcept;

namespace {
void* account(void* memory, std::size_t bytes) noexcept {
    if (auto* sample = circuit::bench::Resources::active; sample && memory) {
        ++sample->allocations;
        sample->allocated_bytes += bytes;
    }
    return memory;
}
} // namespace

extern "C" void* __wrap__Znwm(std::size_t bytes) { return account(__real__Znwm(bytes), bytes); }
extern "C" void* __wrap__Znam(std::size_t bytes) { return account(__real__Znam(bytes), bytes); }
extern "C" void* __wrap__ZnwmRKSt9nothrow_t(std::size_t bytes, const std::nothrow_t& tag) noexcept {
    return account(__real__ZnwmRKSt9nothrow_t(bytes, tag), bytes);
}
