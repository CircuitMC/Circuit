// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/entity_data.hpp"
#include "../../src/server/entity_defaults.hpp"
#include "../../src/server/snbt.hpp"
#include <circuit/server/anvil.hpp>
#include <chrono>
#include <format>
#include <iostream>

namespace {
using namespace circuit::test;
namespace host = circuit::server;
using circuit::protocol::nbt::Tag;
using circuit::protocol::nbt::TagType;

Tag complete(std::string_view kind, std::string_view data, int protocol) {
    auto tag = host::saved_entity(kind, host::snbt::read(data, 0, protocol == 772).value().tag, protocol).value();
    auto pos = Tag::list(TagType::double_);
    for (const double v : {8.5, 80., 8.5}) pos.push(Tag::double_(v));
    tag.set("Pos", std::move(pos));
    tag.set("UUID", Tag::int_array({1, 2, 3, 4}));
    return tag;
}

CIRCUIT_TEST("measure entity data") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        std::string_view all = bundle.protocol == 772 ? host::saved_772 : host::saved_769;
        const auto from = std::chrono::steady_clock::now();
        int n = 0, good = 0;
        while (!all.empty()) {
            const auto line = all.substr(0, all.find('\n'));
            all.remove_prefix(line.size() + 1);
            if (line.starts_with('=')) continue;
            const auto kind = line.substr(0, line.find(' '));
            const auto tag = complete(kind, "{Tags:[\"x\"]}", bundle.protocol);
            const auto body = host::anvil::read_entity(bundle, {}, DimensionId::overworld, tag);
            ++n;
            if (!body) { std::cout << "DEF " << version << " " << kind << ": " << body.error() << "\n";
                for (const auto& skip : tag.keys()) {
                    auto less = Tag::compound();
                    for (std::size_t i = 0; i < tag.keys().size(); ++i) if (tag.keys()[i] != skip) less.set(tag.keys()[i], tag.items()[i]);
                    if (host::anvil::read_entity(bundle, {}, DimensionId::overworld, less)) std::cout << "  without " << skip << "\n";
                }
                continue;
            }
            const auto back = host::anvil::write_entity(bundle, {}, DimensionId::overworld, {&*body});
            if (!back) { std::cout << "OUT " << version << " " << kind << ": " << back.error() << "\n"; continue; }
            ++good;
            for (const auto& key : tag.keys()) if (const auto* got = back->find(key); !got || !(*got == *tag.find(key)))
                std::cout << "DIFF " << version << " " << kind << " " << key << (got ? "" : " absent") << "\n";
        }
        std::cout << "SUM " << version << " " << good << "/" << n << " in "
                  << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count() << " ms\n";
    }
}
} // namespace
