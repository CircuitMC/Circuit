// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_command_storage.hpp"
#include "anvil_upgrade.hpp"
#include <set>
#include <utility>

namespace circuit::server::anvil::command_data {
namespace fs = std::filesystem;
namespace {
constexpr std::string_view prefix = "command_storage_", suffix = ".dat";

// The saved data header, namespace and resource path all use ASCII. Copy
// each embedded compound as a bounded payload without expanding its arrays.
std::optional<std::string_view> name(protocol::Reader& in) {
    const auto size = in.u16();
    if (!size || *size > contracts::max_storage_id_bytes) return std::nullopt;
    const auto bytes = in.raw(*size);
    if (!bytes) return std::nullopt;
    return std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

bool contents(protocol::Reader& in, const std::string& space, gameplay::CommandStore& store) {
    if (in.u8() != 10 || name(in) != "contents") return false;
    while (const auto type = in.u8()) {
        if (!*type) return in.u8() == 0; // End of contents, then end of data.
        if (*type != 10) return false;
        const auto path = name(in);
        if (!path) return false;
        auto id = space + ":" + std::string(*path);
        if (!contracts::valid_storage_id(id) || !store.get(id).empty()) return false;
        auto payload = in.rest();
        auto value = contracts::StorageValue::read_payload(payload);
        if (!value || value->empty() || !in.raw(in.remaining() - payload.size())) return false;
        if (!store.apply({std::move(id), std::move(*value)})) return false;
    }
    return false;
}

bool record(std::span<const std::byte> raw, std::int32_t version, const std::string& space, gameplay::CommandStore& store) {
    protocol::Reader in(raw);
    if (in.u8() != 10 || in.u16() != 0) return false;
    bool seen_data{}, seen_version{};
    while (const auto type = in.u8()) {
        if (!*type) return seen_data && seen_version && !in.remaining();
        const auto key = name(in);
        if (*type == 3 && key == "DataVersion" && !seen_version) {
            const auto saved = in.i32();
            // The values themselves keep their form between releases.
            if (!saved || (*saved != version && !upgrade::known(*saved, version))) return false;
            seen_version = true;
        } else if (*type == 10 && key == "data" && !seen_data) {
            if (!contents(in, space, store)) return false;
            seen_data = true;
        } else return false;
    }
    return false;
}

void field(protocol::Writer& out, std::uint8_t type, std::string_view key) {
    out.u8(type).u16(static_cast<std::uint16_t>(key.size())).raw(protocol::as_bytes(key));
}
} // namespace

std::expected<gameplay::StorageSnapshot, std::string> load(const fs::path& dir, std::int32_t version, Read read, const Lost& lost) {
    std::error_code ec;
    if (!fs::exists(dir, ec) && !ec) return gameplay::StorageSnapshot{};
    std::set<std::string> files;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto file = it->path().filename().string();
        if (!file.starts_with(prefix) || !file.ends_with(suffix)) continue;
        if (it->is_symlink(ec) || ec || !it->is_regular_file(ec) || ec)
            return std::unexpected("data/" + file + ": expected a regular command storage file");
        if (files.size() == gameplay::CommandStore::max_entries) return std::unexpected("too many command storage files");
        files.insert(file);
    }
    if (ec) return std::unexpected("cannot enumerate command storage: " + ec.message());
    gameplay::CommandStore store;
    for (const auto& file : files) {
        const auto space = file.substr(prefix.size(), file.size() - prefix.size() - suffix.size());
        const auto before = store.image();
        std::string why;
        if (!contracts::valid_storage_id(space + ":x")) why = "invalid namespace";
        else if (const auto raw = read(dir / file); !raw) why = raw.error();
        else if (!record(*raw, version, space, store)) why = "invalid or unsupported command storage";
        if (why.empty()) continue;
        if (!lost) return std::unexpected("data/" + file + ": " + why);
        lost("data/" + file, why);
        // Not half of a namespace.
        gameplay::CommandStore whole;
        for (const auto& entry : before) static_cast<void>(whole.apply(entry));
        store = std::move(whole);
    }
    return gameplay::StorageSnapshot(store.image());
}

std::expected<void, std::string> save(const fs::path& dir, std::int32_t version,
                                      const gameplay::StorageSnapshot& snapshot, Write write) {
    const auto& entries = snapshot.image();
    for (std::size_t i = 0; i < entries.size();) {
        const auto space = entries[i].id.substr(0, entries[i].id.find(':'));
        const auto start = space + ":";
        protocol::Writer out;
        field(out, 10, "");
        field(out, 10, "data");
        field(out, 10, "contents");
        do {
            const auto& [id, value] = entries[i++];
            field(out, 10, std::string_view(id).substr(start.size()));
            out.raw(value.bytes().subspan(1));
        } while (i < entries.size() && entries[i].id.starts_with(start));
        out.u8(0).u8(0);
        field(out, 3, "DataVersion");
        out.i32(version).u8(0);
        const auto file = std::string(prefix) + space + std::string(suffix);
        if (file.size() > 255)
            return std::unexpected("command storage namespace too long for a file name: " + space.substr(0, 32) + "...");
        if (auto ok = write(dir / file, out.bytes()); !ok) return ok;
    }
    return {};
}
} // namespace circuit::server::anvil::command_data
