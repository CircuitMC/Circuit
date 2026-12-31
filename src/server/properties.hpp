// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// The operator's server.properties, in the format that both releases read and
// write. Every value is normalized while reading, as the official servers do,
// so the text written back shows the values in force.
namespace circuit::server {

class Properties {
public:
    static constexpr std::size_t max_bytes = 1 << 20;

    // The defaults of an official server without a file.
    Properties();
    // Never rejects a value. Throws only for a file that is too large or has
    // an escape no reader accepts.
    [[nodiscard]] static Properties parse(std::string_view bytes);

    // Known keys only, already normalized.
    [[nodiscard]] const std::string& text(std::string_view key) const;
    [[nodiscard]] bool flag(std::string_view key) const;
    [[nodiscard]] std::int64_t number(std::string_view key) const;
    [[nodiscard]] bool is_default(std::string_view key) const;
    // An explicit setting can have the same value as the default.
    [[nodiscard]] bool specified(std::string_view key) const;
    void set(std::string_view key, std::string value);

    // All known keys and the unknown ones of the file, in alphabetical order.
    [[nodiscard]] std::string write(std::chrono::sys_seconds now) const;
    [[nodiscard]] const std::vector<std::string>& warnings() const { return warnings_; }

private:
    struct Value {
        std::string text;
        bool specified{};
    };
    std::map<std::string, Value, std::less<>> values_;
    std::vector<std::string> warnings_;
};

} // namespace circuit::server
