// SPDX-License-Identifier: AGPL-3.0-only
// Where the last exception was thrown. The linker sends every throw of the
// program through __wrap___cxa_throw (xmake.lua).
#include "place.hpp"
#include <array>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <execinfo.h>
#include <format>
#include <map>
#include <typeinfo>
#include <unistd.h>

namespace {
thread_local std::array<void*, 48> frames{};
thread_local int depth{};
}

extern "C" {
[[noreturn]] void __real___cxa_throw(void* object, std::type_info* type, void (*destroy)(void*));
[[noreturn]] void __wrap___cxa_throw(void* object, std::type_info* type, void (*destroy)(void*)) {
    depth = ::backtrace(frames.data(), static_cast<int>(frames.size()));
    __real___cxa_throw(object, type, destroy);
}
}

namespace circuit::test::soak {
void forget_place() { depth = 0; }
Place last_place() { return {std::vector<void*>(frames.begin(), frames.begin() + depth)}; }

// Lines of addr2line about Circuit's own functions, innermost first.
std::string describe(const Place& place) {
    if (place.frames.empty()) return {};
    static std::map<std::vector<void*>, std::string> known;
    const auto [entry, added] = known.try_emplace(place.frames);
    auto& out = entry->second;
    if (!added) return out;
    std::string command = "addr2line -Cfpe /proc/" + std::to_string(::getpid()) + "/exe";
    // Position independent programs need the offset from the load address.
    extern const char base asm("__executable_start");
    for (std::size_t i = 1; i < place.frames.size(); ++i) {
        const auto at = reinterpret_cast<std::uintptr_t>(place.frames[i]) - 1;
        command += std::format(" {:#x}", at - reinterpret_cast<std::uintptr_t>(&base));
    }
    command += " 2>/dev/null";
    if (auto* pipe = ::popen(command.c_str(), "r")) {
        std::array<char, 4096> line{};
        int shown = 0;
        while (std::fgets(line.data(), line.size(), pipe)) {
            std::string text(line.data());
            if (text.find("circuit::") == text.npos || text.find("circuit::test") != text.npos || shown >= 8) continue;
            for (const std::string hidden = "(anonymous namespace)::"; text.find(hidden) != text.npos;) text.erase(text.find(hidden), hidden.size());
            if (const auto at = text.rfind(" at "); at != text.npos) {
                auto name = text.substr(0, at);
                if (const auto end = name.find('('); end != name.npos) name.resize(end);
                auto file = text.substr(at + 4);
                for (const char* top : {"/src/", "/app/", "/include/circuit/", "/tests/"})
                    if (const auto root = file.find(top); root != file.npos) { file = file.substr(root + 1); break; }
                if (name.starts_with("auto") || name.starts_with("void ")) name.erase(0, name.find("circuit::"));
                text = name + (file.find('?') == file.npos ? " at " + file : "\n"); // no lines in a release build
            }
            out += "    " + text;
            ++shown;
        }
        ::pclose(pipe);
    }
    return out;
}
} // namespace circuit::test::soak
