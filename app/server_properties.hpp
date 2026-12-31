// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../src/server/properties.hpp"
#include "config.hpp"
#include <circuit/storage/filesystem.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace circuit::app {

// An official server.properties. Its directory is the server directory: it
// holds the access lists and, under level-name, the world.
class PropertiesFile {
public:
    // A missing file starts from the defaults.
    explicit PropertiesFile(std::filesystem::path path);
    [[nodiscard]] const server::Properties& values() const { return values_; }
    [[nodiscard]] bool existed() const { return existed_; }

    // The settings of a server that has no other configuration.
    [[nodiscard]] Config config();
    // After every other setting is known. Seed, generator and spawning only
    // concern a world that does not exist yet.
    void create_world(Config& config);
    // Problems and settings without effect, for the operator to read.
    [[nodiscard]] const std::vector<std::string>& notes() const { return notes_; }

    // Replaces the file with the values in force and keeps its permissions.
    [[nodiscard]] storage::Status save() const;
    [[nodiscard]] storage::Status save(bool whitelist, std::int32_t idle_minutes);

private:
    void select_generator(Config& config);
    std::filesystem::path path_;
    server::Properties values_;
    std::vector<std::string> notes_;
    bool existed_{};
};

} // namespace circuit::app
