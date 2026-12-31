// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../support/check.hpp"
#include <circuit/auth/json.hpp>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <set>

namespace circuit::test {

// One verdict per recorded scene. Keep the recordings untouched. A gap
// that starts matching fails the test just like a new disagreement.
template<class Replay>
void replay_probe(const std::string& name, const std::string& version, Replay replay) {
    const auto id = name + "-" + version;
    std::ifstream file(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/" + id + ".jsonl");
    std::ifstream marks(CIRCUIT_SOURCE_DIR "/tests/view/probe_gaps.txt");
    require(file && marks, "missing fixture or gap list for " + id);
    std::string line, group;
    std::set<std::string> gaps;
    while (std::getline(marks, line)) {
        if (line.empty() || line.front() == '#') continue;
        if (line.starts_with("[") && line.ends_with("]")) group = line.substr(1, line.size() - 2);
        else if (group == id || group == name) require(gaps.insert(line).second, "duplicate gap " + line);
    }
    std::getline(file, line);
    const auto header = auth::Json::parse(line);
    require(header && header->string("probe") && *header->string("probe") == name &&
            header->string("version") && *header->string("version") == version, "wrong recording " + id);
    std::string errors;
    int total{}, different{};
    std::set<std::string> scenes;
    while (std::getline(file, line)) {
        const auto row = auth::Json::parse(line);
        require(row && row->string("case") && row->find("value"), id + " invalid case");
        const auto& scene = *row->string("case");
        require(scenes.insert(scene).second, "duplicate scene " + scene);
        const auto difference = replay(scene, *row->find("value"));
        ++total;
        different += !difference.empty();
        const bool gap = gaps.erase(scene);
        if (gap && !difference.empty() && std::getenv("CIRCUIT_TALK_GAPS"))
            std::cerr << std::format("{} | {} | {}\n", id, scene, difference);
        if (gap == difference.empty())
            errors += std::format("\n{} | {} | {}", id, scene, gap ? "no longer a gap" : difference);
    }
    for (const auto& gap : gaps) errors += "\nmissing case " + gap;
    require(total && errors.empty(), std::format("{}: {} of {} cases differ{}", id, different, total, errors));
}

} // namespace circuit::test
