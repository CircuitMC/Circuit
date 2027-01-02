// SPDX-License-Identifier: AGPL-3.0-only
#include "checkpoint_format.hpp"
#include "columns.hpp"
#include <algorithm>
#include <circuit/storage/live_writer.hpp>
#include <cstring>
#include <exception>
#include <format>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
#include <zlib.h>
#ifdef __linux__
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace circuit::storage {
namespace {
constexpr std::string_view manifest_file = "manifest";
// How long the end of a directory object waits for the removal of old files.
constexpr std::chrono::seconds cleanup_patience{10};
// Log segments: "CIRCWAL" and a format byte. 17: closed windows that name
// their block (tag 35); 16 (read only): window buttons of creative players
// (tag 34); 15 (read only): names typed into anvils and experience
// changes (tags 32-33); 14 (read only): summoned experience orbs
// with their value, count and age (tag 31); 13 (read only): slots enabled and disabled
// (tag 30); 12 (read only): window buttons (tag 29); 11 (read only): closed
// windows whose items drop (tag 28); 10 (read only): the world's difficulty (tag 27); 9 (read only): summoned entities (tag 23), player uses with
// where they clicked and items used along the view (tags 24-26); 8 (read only): spawned items may carry a pickup delay and an age (tag
// 22); 7 (read only): positions and velocities
// are doubles; 6 (read only): weather; 5 (read only): day time; 4 (read
// only): game rule changes; 3 (read only): typed tickets, presences; 2 (read
// only): commands name their level; 1 (read only): overworld commands, stacks
// with data components; 0 (read only): stacks without components. The record
// encoding of formats 2 to 6 is the same; a format 2 record holds no command
// of tags 16-21, a format 3 record none of tags 19-21, a format 4 record none
// of tags 20-21, a format 5 record none of tags 21-22, a format 6 or 7
// record none of tag 22, a format 8 record none of tag 23, a format 9 record
// none of tag 27, a format 10 record none of tag 28, a format 11 record none
// of tag 29, a format 12 record none of tag 30, a format 13 record none of
// tag 31, a format 14 record none of tags 32-33, a format 15 record none of
// tag 34, a format 16 record none of tag 35. Formats 7 to 17 write
// positions and velocities as doubles instead of 1/4096 block units.
constexpr std::string_view segment_prefix{"CIRCWAL", 7};
constexpr char segment_format = 18; // v14 player inputs 49 through 58, extensions beginning at tag 59
// Different magic prevents a flipped format bit (19 -> 18) from
// exposing durable prefixes to legacy checksum-based tail recovery.
constexpr std::string_view prefix_magic{"CIRCPFX", 7};
constexpr char prefix_segment_format = 19;
constexpr std::size_t tick_header = 8 + 4; // tick plus command count
constexpr std::byte whole_kind{0}, prefix_kind{1}, tail_kind{2};
// One kind, a segment-local ordinal, namespace, base tick and generation.
// Admissions can have gaps after cancellation. Frame ordinals never do.
constexpr std::size_t frame_identity = 1 + 5 * 8;
constexpr char original_segment_format = 17;
constexpr std::size_t segment_magic_size = 8;
constexpr std::size_t framed_header_size = 52;
constexpr contracts::ReplayLimits wal_limits{.max_bytes = 64u << 20, .max_commands_per_tick = 1u << 20};

std::uint32_t crc32_of(std::span<const std::byte> data) {
    return static_cast<std::uint32_t>(::crc32(0L, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size())));
}
void put32(std::vector<std::byte>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xFF));
}
void put64(std::vector<std::byte>& out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xFF));
}
std::uint64_t get(std::span<const std::byte> in, std::size_t at, int n) {
    std::uint64_t v = 0;
    for (int i = 0; i < n; ++i) v |= static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(in[at + static_cast<std::size_t>(i)])) << (8 * i);
    return v;
}
std::span<const std::byte> bytes_of(std::string_view s) { return std::as_bytes(std::span(s.data(), s.size())); }

bool prefix_signature(std::span<const std::byte> bytes) {
    return bytes.size() >= segment_magic_size &&
           !std::memcmp(bytes.data(), prefix_magic.data(), prefix_magic.size()) &&
           std::to_integer<char>(bytes[prefix_magic.size()]) == prefix_segment_format;
}

// Look only at an unconsumed ordinary record boundary. A complete frame
// has two independent checks and a different layout from old CRC tails.
bool misplaced_prefix(std::span<const std::byte> tail) {
    if (prefix_signature(tail)) return true;
    if (tail.size() < 12 + frame_identity + tick_header) return false;
    const auto size = static_cast<std::size_t>(get(tail, 0, 4));
    return size >= frame_identity + tick_header && size <= wal_limits.max_bytes + frame_identity &&
           size <= tail.size() - 12 && (size ^ get(tail, 4, 4)) == UINT32_MAX &&
           crc32_of(tail.subspan(12, size)) == get(tail, 8, 4);
}

// Whether power loss can explain unreadable bytes in [from, to) of an
// append-only file: a sector was never written, so all of it that could have
// been appended with or after these bytes reads as zeros.
bool lost_sector(std::span<const std::byte> in, std::size_t from, std::size_t to) {
    constexpr std::size_t sector = 512;
    while (from < std::min(to, in.size())) {
        const auto end = std::min(in.size(), (from / sector + 1) * sector);
        if (std::ranges::all_of(in.subspan(from, end - from), [](std::byte b) { return b == std::byte{}; })) return true;
        from = end;
    }
    return false;
}

struct FrameOrigin {
    entity::Uuid world;
    std::uint64_t ordinal{}, base{}, generation{};
};
struct LaterRecord {
    std::size_t at{}, end{};
    std::uint64_t tick{}, ordinal{};
    std::byte kind{};
};
// Intact records behind an unreadable one at `at`, which would have held
// tick `next`. Lengths there cannot be trusted, so try every offset. The
// smallest record bounds the ticks that fit before one.
std::vector<LaterRecord> later_records(std::span<const std::byte> in, std::size_t at, std::uint64_t next,
                                       const std::optional<FrameOrigin>& frames) {
    const std::size_t header = frames ? 12 : 8, identity = frames ? frame_identity : 0;
    const auto least = identity + tick_header;
    std::vector<LaterRecord> found;
    for (auto o = at + 1; o < in.size() && in.size() - o >= header + least; ++o) {
        const auto length = static_cast<std::size_t>(get(in, o, 4));
        if (length < least || length > in.size() - o - header || length > wal_limits.max_bytes + identity) continue;
        if (frames && (length ^ get(in, o + 4, 4)) != UINT32_MAX) continue;
        const auto payload = in.subspan(o + header, length);
        const auto tick = get(payload, identity, 8);
        if (tick < next || tick - next > (o - at) / (header + least)) continue;
        if (frames && (get(payload, 1, 8) <= frames->ordinal || get(payload, 9, 8) != frames->world.high ||
                       get(payload, 17, 8) != frames->world.low || get(payload, 25, 8) != frames->base ||
                       get(payload, 33, 8) != frames->generation)) continue;
        if (crc32_of(payload) != get(in, o + header - 4, 4)) continue;
        found.push_back({o, o + header + length, tick, frames ? get(payload, 1, 8) : 0, frames ? payload.front() : whole_kind});
        o += header + length - 1;
    }
    return found;
}

std::vector<std::byte> segment_header(std::uint64_t tick, bool players = false, WalMode mode = WalMode::ordinary) {
    std::vector<std::byte> header(segment_magic_size);
    const auto magic = mode == WalMode::prefixes ? prefix_magic : segment_prefix;
    std::memcpy(header.data(), magic.data(), magic.size());
    const auto format = mode == WalMode::prefixes ? prefix_segment_format :
                        players ? segment_format : original_segment_format;
    header[magic.size()] = static_cast<std::byte>(format);
    put64(header, tick);
    return header;
}

// "<prefix><tick:20>-<generation:10><suffix>"
struct FileName {
    std::uint64_t tick{}, generation{};
};
std::optional<FileName> parse_name(std::string_view name, std::string_view prefix, std::string_view suffix) {
    if (name.size() != prefix.size() + 31 + suffix.size() || !name.starts_with(prefix) || !name.ends_with(suffix)) return std::nullopt;
    const auto body = name.substr(prefix.size(), 31);
    if (body[20] != '-') return std::nullopt;
    FileName f;
    for (std::size_t i = 0; i < 31; ++i) {
        if (i == 20) continue;
        if (body[i] < '0' || body[i] > '9') return std::nullopt;
        auto& v = i < 20 ? f.tick : f.generation;
        if (v > (std::numeric_limits<std::uint64_t>::max() - 9) / 10) return std::nullopt;
        v = v * 10 + static_cast<std::uint64_t>(body[i] - '0');
    }
    return f;
}
std::optional<FileName> parse_checkpoint(std::string_view name) { return parse_name(name, name.starts_with("gen-") ? "gen-" : "ckpt-", ".bin"); }
std::optional<FileName> parse_segment(std::string_view name) { return parse_name(name, "wal-", ".log"); }
// The generation that an unreadable-*.txt names.
std::optional<std::string_view> unreadable_subject(std::string_view name) {
    constexpr std::string_view prefix = "unreadable-", suffix = ".txt";
    if (!name.starts_with(prefix) || !name.ends_with(suffix) || name.size() <= prefix.size() + suffix.size()) return std::nullopt;
    name.remove_prefix(prefix.size());
    name.remove_suffix(suffix.size());
    return parse_checkpoint(name) ? std::optional(name) : std::nullopt;
}
bool valid_sha(std::string_view s) {
    return s.size() == 64 && std::ranges::all_of(s, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
} // namespace

std::string checkpoint_name(std::uint64_t tick, std::uint64_t generation) {
    return std::format("ckpt-{:020}-{:010}.bin", tick, generation);
}
std::string unreadable_name(std::string_view generation) { return std::format("unreadable-{}.txt", generation); }
std::string segment_name(std::uint64_t tick, std::uint64_t generation) {
    return std::format("wal-{:020}-{:010}.log", tick, generation);
}

WorldDirectory::WorldDirectory(Filesystem& fs, Path root, std::string bundle_id, std::string rules_id,
                               std::optional<entity::Uuid> expected_namespace, WalMode mode)
    : fs_(fs), root_(std::move(root)), bundle_id_(std::move(bundle_id)), rules_id_(std::move(rules_id)),
      expected_namespace_(expected_namespace), mode_(mode) {}

Status WorldDirectory::acquire() {
    if (lock_) return {};
    if (mode_ != WalMode::ordinary && (mode_ != WalMode::prefixes || !contracts::has_player_rules(rules_id_)))
        return std::unexpected("prefix logs require player rules");
    if (contracts::persistent_rules(rules_id_) != expected_namespace_.has_value() || expected_namespace_ == entity::Uuid{})
        return std::unexpected("world namespace does not match the requested rules");
    if (auto ok = fs_.create_directories(root_); !ok) return ok;
    auto held = fs_.lock(root_ / lock_file_name);
    if (!held) return std::unexpected(std::format("the world {} is in use: {}", root_.string(), held.error()));
    lock_ = std::move(*held);
    return {};
}

Status WorldDirectory::write_manifest(const Manifest& m, const LiveWriter* live) const {
    std::string text = std::format("circuit-world {}\nbundle {}\nrules {}\ncheckpoint {} {}\n",
                                   m.checkpoint.starts_with("gen-") ? 2 : 1, bundle_id_, rules_id_, m.checkpoint, m.checkpoint_sha);
    if (!m.previous.empty()) text += std::format("previous {} {}\n", m.previous, m.previous_sha);
    for (const auto& s : m.segments) {
        if (!m.prefix_from) {
            text += std::format("wal {}\n", s);
            continue;
        }
        const auto generation = parse_segment(s)->generation;
        if (generation < *m.prefix_from) text += std::format("wal {}\n", s);
        else if (generation == *m.prefix_from && m.has_activation) text += std::format("wal19 {} first\n", s);
        else text += std::format("wal19 {}\n", s);
    }
    const auto tmp = root_ / "manifest.tmp";
    if (auto ok = fs_.write_file(tmp, bytes_of(text)); !ok) return ok;
    // The temporary file's sync can take long enough for a mirrored
    // append or a background log sync to have failed in the meantime.
    if (live && live->log_failed_) return std::unexpected("log failed while saving");
    if (auto ok = fs_.rename(tmp, root_ / manifest_file); !ok) return ok;
    return fs_.sync_directory(root_);
}

std::expected<std::optional<WorldDirectory::Identity>, std::string> WorldDirectory::identity(const Filesystem& fs, const Path& root) {
    if (!fs.exists(root / manifest_file)) return std::optional<Identity>{};
    const auto data = fs.read_file(root / manifest_file);
    if (!data) return std::unexpected(data.error());
    std::istringstream in(std::string(reinterpret_cast<const char*>(data->data()), data->size()));
    std::string line;
    Identity id;
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::string key, value;
        words >> key >> value;
        if (key == "bundle") id.bundle_id = value;
        else if (key == "rules") id.rules_id = value;
    }
    if (id.bundle_id.empty() || id.rules_id.empty()) return std::unexpected("incomplete manifest");
    return std::optional<Identity>{std::move(id)};
}

std::expected<std::optional<WorldDirectory::Manifest>, std::string> WorldDirectory::read_manifest() const {
    if (!fs_.exists(root_ / manifest_file)) return std::optional<Manifest>{};
    const auto data = fs_.read_file(root_ / manifest_file);
    if (!data) return std::unexpected(data.error());
    std::istringstream in(std::string(reinterpret_cast<const char*>(data->data()), data->size()));
    std::string line;
    Manifest m;
    bool header = false, columns = false, bundle = false, rules = false;
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::string key, a, b;
        words >> key >> a >> b;
        if (key == "circuit-world") {
            if (header || (a != "1" && a != "2")) return std::unexpected("unsupported manifest version");
            columns = a == "2";
            header = true;
        } else if (key == "bundle") {
            if (std::exchange(bundle, true)) return std::unexpected("duplicate bundle");
            if (a != bundle_id_) return std::unexpected(std::format("the world belongs to bundle {}, not {}", a, bundle_id_));
        } else if (key == "rules") {
            if (std::exchange(rules, true)) return std::unexpected("duplicate rules");
            if (a != rules_id_) return std::unexpected(std::format("the world was saved under {}, not {}", a, rules_id_));
        } else if (key == "checkpoint" || key == "previous") {
            auto& slot = key == "checkpoint" ? m.checkpoint : m.previous;
            if (!slot.empty() || !parse_checkpoint(a) || !valid_sha(b))
                return std::unexpected(std::format("invalid manifest line `{}`", line));
            slot = a;
            (key == "checkpoint" ? m.checkpoint_sha : m.previous_sha) = b;
        } else if (key == "wal" || key == "wal19") {
            const auto log = parse_segment(a);
            if (!log) return std::unexpected(std::format("invalid manifest line `{}`", line));
            if (key == "wal19") {
                if (mode_ != WalMode::prefixes)
                    return std::unexpected("WAL version 19 requires prefix mode");
                std::string extra;
                if ((!b.empty() && b != "first") || (words >> extra))
                    return std::unexpected("invalid WAL version 19 declaration");
                if (!m.prefix_from) {
                    m.prefix_from = log->generation;
                    m.has_activation = b == "first";
                    if (!m.segments.empty() && !m.has_activation)
                        return std::unexpected("missing WAL version 19 activation");
                } else if (!b.empty()) return std::unexpected("unexpected second WAL activation");
            } else if (m.prefix_from) return std::unexpected("ordinary log after WAL version 19");
            m.segments.push_back(a);
        } else if (!key.empty()) {
            return std::unexpected(std::format("unknown manifest line `{}`", line));
        }
    }
    if (!header || !bundle || !rules || m.checkpoint.empty() || columns != m.checkpoint.starts_with("gen-") ||
        (!columns && m.previous.starts_with("gen-"))) return std::unexpected("incomplete manifest");
    if (m.prefix_from && (!columns || !m.previous.starts_with("gen-")))
        return std::unexpected("WAL version 19 requires a column generation");
    if (columns) {
        const auto current = *parse_checkpoint(m.checkpoint);
        if (m.segments.empty() || m.segments.back() != segment_name(current.tick, current.generation))
            return std::unexpected("generation does not own its log");
        if (m.previous.empty()) {
            if (m.segments.size() != 1) return std::unexpected("extra log without a fallback");
        } else {
            const auto previous = *parse_checkpoint(m.previous);
            if (previous.tick > current.tick || previous.generation >= current.generation ||
                m.segments.front() != segment_name(previous.tick, previous.generation))
                return std::unexpected("invalid fallback order");
            auto last = previous;
            for (std::size_t i = 1; i < m.segments.size(); ++i) {
                const auto log = *parse_segment(m.segments[i]);
                if (log.generation <= last.generation) return std::unexpected("invalid log order");
                last = log;
            }
        }
    }
    return std::optional<Manifest>{std::move(m)};
}

std::expected<Checkpoint, std::string> WorldDirectory::load(const std::string& name, const std::string& sha, bool& unsupported,
                                                           detail::ColumnIndex& columns, std::set<std::string>& damaged,
                                                           const TerrainLoader& terrain,
                                                           const StructureLoader& structures,
                                                           const std::atomic<bool>* stop) const {
    columns.clear();
    const auto data = fs_.read_file(root_ / name);
    if (!data) return std::unexpected(data.error());
    if (sha256_hex(*data) != sha) return std::unexpected(std::format("{} does not match the manifest", name));
    const bool indexed = name.starts_with("gen-");
    const auto format = detail::checkpoint_format(*data);
    const auto expected = contracts::has_player_rules(rules_id_) ? detail::player_format : detail::identity_format;
    if (!indexed && ((format.extended() && !format.valid()) ||
                     (expected_namespace_ ? format.base != expected : format.base > detail::legacy_format))) {
        unsupported = true;
        return std::unexpected(expected_namespace_ ? "checkpoint identity format does not match this world" :
                                                  "world directory cannot use newer checkpoint formats");
    }
    const auto file = *parse_checkpoint(name);
    auto c = indexed ? detail::load_columns(fs_, root_, file.generation, *data, expected_namespace_ ? expected : detail::legacy_format,
                                             columns, unsupported, damaged, terrain, structures, stop)
                     : detail::decode_header(*data, {}, true, &unsupported);
    if (c && c->state.entity_namespace != expected_namespace_) {
        unsupported = true;
        return std::unexpected("checkpoint namespace does not match this world");
    }
    if (!c) return std::unexpected(std::format("{}: {}", name, c.error()));
    if (c->state.time != file.tick) return std::unexpected("checkpoint tick does not match its name");
    if (c->bundle_id != bundle_id_ || c->rules_id != rules_id_) return std::unexpected(std::format("{}: other bundle or rules", name));
    return c;
}

// A fragmented tick is limited exactly like one ordinary TickInput.
// Count its fixed header once. The last admission survives a closed tick.
contracts::ReplayLimits WorldDirectory::Progress::remaining() const {
    auto limits = wal_limits;
    limits.max_bytes -= bytes;
    limits.max_commands_per_tick -= commands;
    return limits;
}

Status WorldDirectory::Progress::consume(const contracts::TickInput& input, std::size_t encoded_size, bool prefix) {
    if (input.tick == 0 || (prefix && input.commands.empty()))
        return std::unexpected("invalid tick or empty prefix");
    if (encoded_size < tick_header || encoded_size > remaining().max_bytes ||
        input.commands.size() > remaining().max_commands_per_tick)
        return std::unexpected("fragmented tick exceeds log limits");
    for (const auto& cmd : input.commands) {
        if (cmd.admission <= admission || cmd.admission >= INT64_MAX)
            return std::unexpected("invalid admission in prefix log");
        // The application synthesizes the net spawn ticket at the end
        // of an ordinary tick. A recovered prefix has no such tail.
        if (const auto* rule = contracts::get_if<contracts::SetGameRule>(&cmd.body);
            prefix && rule && rule->name == "spawnChunkRadius")
            return std::unexpected("spawn ticket changes require a complete tick");
        admission = cmd.admission;
    }
    commands = prefix ? commands + input.commands.size() : 0;
    bytes = prefix ? bytes + encoded_size - tick_header : 0;
    return {};
}

Status WorldDirectory::read_segment(const std::string& name, std::uint64_t& tick, Recovery& recovery, std::set<std::string>& damaged,
                                    SegmentKind kind, Progress& progress, std::optional<std::uint64_t> cut, std::uint64_t sync_interval) const {
    auto& out = recovery.inputs;
    auto& notes = recovery.notes;
    const auto data = fs_.read_file(root_ / name);
    if (!data) return std::unexpected(std::format("cannot read {}: {}", name, data.error()));
    const std::span<const std::byte> in(*data);
    const bool framed = kind != SegmentKind::ordinary;
    std::size_t at = framed ? framed_header_size : segment_magic_size + 8;
    if (in.size() < at) {
        if (framed || prefix_signature(in)) return std::unexpected("incomplete WAL version 19 header");
        notes.push_back(std::format("{} has an incomplete header", name));
        damaged.insert(name);
        return {};
    }
    const auto format = std::to_integer<char>(in[segment_prefix.size()]);
    if (framed != (format == prefix_segment_format))
        return std::unexpected("log header does not match the manifest format");
    const auto magic = framed ? prefix_magic : segment_prefix;
    if (!std::equal(magic.begin(), magic.end(), reinterpret_cast<const char*>(in.data())) ||
        format < 0 || format > prefix_segment_format || get(in, segment_magic_size, 8) != tick)
        return std::unexpected(std::format("{} has an invalid header at tick {}", name, tick));
    if ((format >= segment_format) != (contracts::has_player_rules(rules_id_)))
        return std::unexpected("segment belongs to other player rules");
    if (framed) {
        const auto generation = parse_segment(name)->generation;
        if (get(in, 48, 4) != crc32_of(in.first(48)) || get(in, 16, 8) != generation ||
            get(in, 24, 8) != expected_namespace_->high || get(in, 32, 8) != expected_namespace_->low)
            return std::unexpected(std::format("{}: invalid WAL version 19 identity or checksum", name));
        // A selected activation can know more than its retained ordinary
        // predecessor. A second framed segment must agree exactly, even if
        // the intervening segment contained only a header.
        const auto logged = get(in, 40, 8);
        if (logged >= INT64_MAX || (kind != SegmentKind::activation && !logged) ||
            logged < progress.admission || (progress.generation && logged != progress.admission))
            return std::unexpected(std::format("{}: inconsistent WAL admission", name));
        progress.admission = logged;
        progress.ordinal = 0;
        progress.base = tick;
        progress.generation = generation;
    }
    // A frame has a redundant header and a checksum. Accept a damaged one as
    // torn only if a lost sector explains it. The first prefix of an
    // activation is older than the manifest that names it.
    const auto torn_frame = [&](std::size_t size) {
        return (kind != SegmentKind::activation || progress.ordinal) && lost_sector(in, at, at + size);
    };
    while (at < in.size()) {
        // The next segment's base ends this one, even for prefix admission
        // and torn-tail checks. During publication both logs get the same
        // ticks. A failed append can also leave a complete record, and an
        // abandoned input stays here: the manifest has decided.
        if (cut && tick == *cut) {
            at = in.size();
            break;
        }
        const auto available = in.size() - at;
        if (available < 8) break;
        const auto length = static_cast<std::size_t>(get(in, at, 4));
        const std::size_t header = framed ? 12 : 8;
        if (framed && ((length ^ get(in, at + 4, 4)) != UINT32_MAX ||
                       length < tick_header + frame_identity || length > progress.remaining().max_bytes + frame_identity)) {
            if (torn_frame(header)) break;
            return std::unexpected(std::format("{}: invalid frame length after tick {}", name, tick));
        }
        if (available < header || available - header < length) break;
        if (!framed && length > wal_limits.max_bytes) return std::unexpected(std::format("{}: oversized record after tick {}", name, tick));
        // Zeros carry the checksum of an empty record. No record is empty.
        if (!length) break;
        const auto crc = static_cast<std::uint32_t>(get(in, at + header - 4, 4));
        auto payload = in.subspan(at + header, length);
        if (crc32_of(payload) != crc) {
            if (framed && !torn_frame(header + length))
                return std::unexpected(std::format("{}: invalid frame checksum after tick {}", name, tick));
            break;
        }
        const bool prefix = framed && payload.front() == prefix_kind;
        if (framed) {
            if (kind == SegmentKind::activation && !progress.ordinal && !prefix)
                return std::unexpected("WAL activation must begin with a command prefix");
            const auto closing = progress.commands ? tail_kind : whole_kind;
            if (!prefix && payload.front() != closing) return std::unexpected("unexpected WAL frame kind");
            if (get(payload, 1, 8) != progress.ordinal ||
                get(payload, 9, 8) != expected_namespace_->high || get(payload, 17, 8) != expected_namespace_->low ||
                get(payload, 25, 8) != progress.base || get(payload, 33, 8) != progress.generation)
                return std::unexpected(std::format("{}: misplaced WAL frame {}", name, progress.ordinal));
            ++progress.ordinal;
            payload = payload.subspan(frame_identity);
        }
        // A record with a valid checksum is not a torn write.
        auto input = contracts::decode_tick_input(payload, framed ? progress.remaining() : wal_limits,
                                                  format >= 1, format >= 2, format >= 7, format >= segment_format);
        if (!input) return std::unexpected(std::format("{}: undecodable record after tick {}: {}", name, tick, contracts::error_name(input.error())));
        if (!contracts::supports_extensions(input->commands, rules_id_, bundle_id_))
            return std::unexpected(std::format("{}: unsupported command after tick {}", name, tick));
        if (input->tick != tick + 1)
            return std::unexpected(std::format("{}: record for tick {} after tick {}", name, input->tick, tick));
        const bool continuation = progress.commands != 0;
        if (framed) {
            if (auto ok = progress.consume(*input, payload.size(), prefix); !ok) return ok;
        } else if (mode_ == WalMode::prefixes) {
            for (const auto& cmd : input->commands)
                progress.admission = std::max(progress.admission, cmd.admission);
        }
        if (!prefix) tick = input->tick;
        if (continuation) {
            auto& commands = out.back().commands;
            recovery.prefixes.push_back(commands.size());
            commands.insert(commands.end(), std::make_move_iterator(input->commands.begin()),
                            std::make_move_iterator(input->commands.end()));
        } else {
            out.push_back(std::move(*input));
            recovery.prefixes.clear();
        }
        at += header + length;
    }
    // Tick t can be written while the sync that will let it run is still
    // pending. But t-1 already ran, so t-interval must be durable.
    std::uint64_t discarded_through = 0;
    if (!cut && at < in.size()) {
        std::optional<FrameOrigin> frames;
        if (framed) frames = {*expected_namespace_, progress.ordinal, progress.base, progress.generation};
        if (const auto later = later_records(in, at, tick + 1, frames); !later.empty()) {
            // A hole further down the file cannot explain a bad checksum
            // here. Unless the length itself lost a sector, it also bounds
            // the search for zeros and cannot overlap the next good record.
            const auto length = get(in, at, 4);
            const auto end = at + (framed ? 12 : 8) + length;
            const bool unexplained = !lost_sector(in, at, at + 4) &&
                                     (end > later.front().at || !lost_sector(in, at, end));

            // A prefix and its closing tail each wait for a sync before
            // any further append. More frames than ticks also prove that
            // a prefix was written, even if it too is missing.
            bool barrier = progress.commands != 0;
            auto previous = tick + 1;
            for (const auto& record : later) {
                if (record.tick <= previous || (record.kind == prefix_kind && record.end != later.back().end)) barrier = true;
                if (framed && (record.ordinal - progress.ordinal != record.tick - (tick + 1) ||
                               (record.kind != whole_kind && record.kind != prefix_kind))) barrier = true;
                previous = record.tick;
            }
            const auto& last = later.back();
            discarded_through = last.tick;
            const bool more = std::ranges::any_of(in.subspan(last.end), [](std::byte b) { return b != std::byte{}; });
            if (last.kind == prefix_kind && more) barrier = true;
            const auto span = discarded_through - tick;
            const bool scheduled = sync_interval && (span > sync_interval || (span == sync_interval && more));
            if (unexplained || barrier || scheduled)
                return std::unexpected(std::format(
                    "{}: damaged record after tick {}, but intact records follow up to tick {}. Restore a backup{}",
                    name, tick, discarded_through,
                    unexplained || barrier ? "" :
                        std::format(" (or, if the log was synced less often than every {} ticks, the former interval)", sync_interval)));
        }
    }
    if (kind == SegmentKind::activation && !progress.ordinal)
        return std::unexpected("missing durable first prefix");
    // A crash can leave the last durable frame open. No writer may
    // rotate with an open tick. Replay the accumulated input once, even
    // if a later fallback must cross this same recovery boundary again.
    if (progress.commands) {
        tick = out.back().tick;
        notes.push_back(std::format("{}: closed interrupted prefix at tick {} ({} commands)", name, tick, progress.commands));
        progress.commands = progress.bytes = 0;
    }
    if (at < in.size()) {
        if (!framed && misplaced_prefix(in.subspan(at)))
            return std::unexpected("WAL version 19 data inside an ordinary log");
        notes.push_back(std::format("{}: discarded {} bytes of an incomplete or damaged tail after tick {}{}", name, in.size() - at, tick,
                                    discarded_through ? std::format(", including intact records up to tick {}", discarded_through) : ""));
        damaged.insert(name);
    }
    return {};
}

std::expected<std::optional<Recovery>, std::string> WorldDirectory::recover(
    const TerrainLoader& terrain, std::uint64_t sync_interval, const StructureLoader& structures, std::string_view refused) {
    std::lock_guard lock(mutex_);
    return recover_locked(terrain, sync_interval, structures, refused);
}

std::expected<std::optional<Recovery>, std::string> WorldDirectory::recover_locked(
    const TerrainLoader& terrain, std::uint64_t sync_interval, const StructureLoader& structures, std::string_view refused) {
    const auto warning = finish_preparation();
    cancel_check();
    if (auto ok = acquire(); !ok) return std::unexpected(ok.error());
    // Until recovery succeeds, neither an old writer nor a checkpoint may
    // replace a history whose last durable tick is unknown.
    broken_ = true;
    progress_ = {};
    segment_.clear();
    pending_ = false;
    tracked_through_.reset();
    dirty_.clear();
    last_flat_.reset();
    pristine_ = std::make_shared<detail::ColumnIndex>();
    auto manifest = read_manifest();
    if (!manifest) return std::unexpected(manifest.error());
    if (!*manifest) {
        broken_ = false;
        generation_ = 0;
        columns_ = std::make_shared<detail::ColumnIndex>();
        trusted_.reset();
        fallback_.reset();
        column_layout_ = false;
        manifest_.reset();
        last_tick_ = 0;
        return std::optional<Recovery>{};
    }
    const auto& m = **manifest;
    Recovery r;
    if (!warning.empty()) r.notes.push_back("column preparation failed: " + warning);
    std::set<std::string> damaged;
    // Never roll an explicitly upgraded world back to a legacy checkpoint.
    // A generation that even its writer could not read is no upgrade.
    bool unsupported = false;
    detail::ColumnIndex columns;
    const auto unreadable = [&](const std::string& name) { return fs_.exists(root_ / unreadable_name(name)); };
    auto base = load(m.checkpoint, m.checkpoint_sha, unsupported, columns, damaged, terrain, structures);
    if (unsupported && !unreadable(m.checkpoint)) return std::unexpected(base.error());
    if (base && !refused.empty()) {
        base = std::unexpected(std::string(refused));
        columns = {};
    }
    bool fallback = false;
    if (!base) {
        r.notes.push_back(std::format("current checkpoint unusable: {}", base.error()));
        damaged.insert(m.checkpoint);
        if (m.previous.empty()) return std::unexpected(std::format("no usable checkpoint: {}", base.error()));
        base = load(m.previous, m.previous_sha, unsupported, columns, damaged, terrain, structures);
        if (!base) return std::unexpected(std::format("no usable checkpoint: {}", base.error()));
        r.notes.push_back(std::format("continuing from the previous checkpoint {}", m.previous));
        fallback = true;
    }
    r.checkpoint = std::move(*base);
    std::uint64_t tick = r.checkpoint.state.time;
    // Two generations can start at the same tick. Begin at the selected
    // generation, then require each segment to continue from the preceding
    // segment's last complete record, including after a torn tail.
    const auto cut = *parse_checkpoint(fallback ? m.previous : m.checkpoint);
    const auto first = std::ranges::find(m.segments, segment_name(cut.tick, cut.generation));
    if (first == m.segments.end()) return std::unexpected("no log for the selected checkpoint");
    const bool columns_current = m.checkpoint.starts_with("gen-");
    for (auto seg = first; seg != m.segments.end(); ++seg) {
        if (parse_segment(*seg)->tick != tick)
            return std::unexpected(std::format("{} does not continue tick {}", *seg, tick));
        const auto generation = parse_segment(*seg)->generation;
        auto kind = SegmentKind::ordinary;
        if (m.prefix_from && generation >= *m.prefix_from)
            kind = m.has_activation && generation == *m.prefix_from ? SegmentKind::activation : SegmentKind::framed;
        const auto after = std::next(seg);
        const bool last = after == m.segments.end();
        std::optional<std::uint64_t> end;
        if (!last) end = parse_segment(*after)->tick;
        if (auto ok = read_segment(*seg, tick, r, damaged, kind, progress_, end, sync_interval); !ok)
            return std::unexpected(ok.error());
        if (last) break;
    }
    broken_ = false;
    damaged_ = std::move(damaged);
    manifest_ = m;
    columns_ = std::make_shared<detail::ColumnIndex>(std::move(columns));
    column_layout_ = columns_current;
    generation_ = parse_checkpoint(m.checkpoint)->generation;
    if (!m.previous.empty()) generation_ = std::max(generation_, parse_checkpoint(m.previous)->generation);
    for (const auto& seg : m.segments) generation_ = std::max(generation_, parse_segment(seg)->generation);
    if (fallback) {
        // Later checkpoints and the fallback refer to the checkpoint that was read.
        manifest_->checkpoint = m.previous;
        manifest_->checkpoint_sha = m.previous_sha;
    }
    trusted_ = fallback_ = Generation{manifest_->checkpoint, manifest_->checkpoint_sha, columns_};
    r.unreadable = unreadable(manifest_->checkpoint);
    last_tick_ = tick;
    return std::optional<Recovery>{std::move(r)};
}

// A failed sync can leave the lost pages marked clean, and a later sync of
// the file then succeeds without them. Never log to this segment again. In
// ordinary mode a checkpoint of the current state replaces it.
Status WorldDirectory::sync_segment() {
    if (segment_.empty()) return {};
    auto ok = fs_.append(root_ / segment_, {}, true);
    if (!ok) {
        segment_.clear();
        if (manifest_ && manifest_->prefix_from) broken_ = true;
    }
    return ok;
}

Status WorldDirectory::set_aside(const Checkpoint& base, const contracts::TickInput& input, std::uint64_t end,
                                 std::string_view reason) {
    std::lock_guard lock(mutex_);
    if (!lock_ || !manifest_ || broken_ || pending_ || !segment_.empty())
        return std::unexpected("only a recovered world can set an input aside");
    const auto time = base.state.time;
    if (time < parse_checkpoint(manifest_->checkpoint)->tick || time + 1 != input.tick || input.tick != last_tick_ ||
        end < time || end > input.tick)
        return std::unexpected("only the last recovered input can be set aside");
    if (base.bundle_id != bundle_id_ || base.rules_id != rules_id_ || base.state.entity_namespace != expected_namespace_)
        return std::unexpected("the set aside state belongs to another world");
    if (const auto format = detail::saving_format(base); !format) return std::unexpected(format.error());
    const auto payload = contracts::encode_tick_input(input, wal_limits);
    if (!payload) return std::unexpected(std::format("cannot encode the rejected input: {}", contracts::error_name(payload.error())));
    auto log = segment_header(time, contracts::has_player_rules(rules_id_));
    put32(log, static_cast<std::uint32_t>(payload->size()));
    put32(log, crc32_of(*payload));
    log.insert(log.end(), payload->begin(), payload->end());
    // A retry after an interruption has the same generation and content.
    const auto name = std::format("rejected-{:020}-{:010}", input.tick, generation_);
    const auto keep = [&](std::string_view suffix, std::span<const std::byte> data) -> Status {
        const auto path = root_ / (name + std::string(suffix)), tmp = root_ / (name + ".tmp");
        if (auto ok = fs_.write_file(tmp, data); !ok) return ok;
        return fs_.rename(tmp, path);
    };
    if (auto ok = keep(".bin", encode_checkpoint(base)); !ok) return ok;
    if (auto ok = keep(".log", log); !ok) return ok;
    if (auto ok = keep(".txt", bytes_of(reason)); !ok) return ok;
    if (auto ok = fs_.sync_directory(root_); !ok) return ok;
    last_tick_ = end;
    return {};
}

std::expected<PendingCheckpoint, std::string> WorldDirectory::begin_checkpoint(std::uint64_t tick) {
    std::lock_guard lock(mutex_);
    if (auto ok = acquire(); !ok) return std::unexpected(ok.error());
    if (broken_) return std::unexpected("world history is unknown; recover first");
    if (pending_) return std::unexpected("a checkpoint is already in progress");
    if (!manifest_ && fs_.exists(root_ / manifest_file)) {
        // A first checkpoint can be retried after a crash at tick zero.
        // Validate the persisted generation before allocating any names.
        auto prior = recover_locked();
        if (!prior) return std::unexpected(prior.error());
        if (!*prior || last_tick_ != tick) return std::unexpected("recover an existing world before checkpointing");
    }
    if (column_layout_) return std::unexpected("cannot write a single-file checkpoint over a column generation");
    if (manifest_ && tick != last_tick_) {
        // Before logging resumes, a checkpoint may end the history earlier,
        // abandoning logged inputs that the caller could not apply.
        const bool abandons = segment_.empty() && tick < last_tick_ && tick >= parse_checkpoint(manifest_->checkpoint)->tick;
        if (!abandons)
            return std::unexpected(std::format("checkpoint at tick {} does not match the history at tick {}", tick, last_tick_));
    }
    // The fallback replays the current segment, so it must be complete.
    if (auto ok = sync_segment(); !ok) return std::unexpected(ok.error());
    // A new generation never reuses a name the durable manifest refers to.
    const auto generation = generation_ + 1;
    const auto header = segment_header(tick, contracts::has_player_rules(rules_id_));
    const auto seg = segment_name(tick, generation);
    if (auto ok = fs_.write_file(root_ / seg, header); !ok) return std::unexpected(ok.error());
    if (auto ok = fs_.sync_directory(root_); !ok) return std::unexpected(ok.error());
    PendingCheckpoint pending{tick, generation, checkpoint_name(tick, generation), seg, {}, {}};
    if (manifest_) {
        // Until the checkpoint is written, recovery continues from the current
        // checkpoint through the new segment.
        auto next = *manifest_;
        next.segments.push_back(seg);
        segment_.clear();
        if (auto ok = write_manifest(next); !ok) {
            broken_ = true;
            return std::unexpected(ok.error());
        }
        pending.base_checkpoint = manifest_->checkpoint;
        pending.base_sha = manifest_->checkpoint_sha;
        manifest_ = next;
    }
    generation_ = generation;
    segment_ = seg;
    // The v1 API can explicitly abandon a recovered suffix. Do not
    // carry observations from those abandoned commands into a later cut.
    if (tick < last_tick_) progress_ = {};
    last_tick_ = tick;
    pending_ = true;
    return pending;
}

Status WorldDirectory::finish_checkpoint(const PendingCheckpoint& pending, std::span<const std::byte> encoded) {
    {
        std::lock_guard lock(mutex_);
        if (!lock_ || !pending_ || broken_ || pending.generation != generation_ || pending.segment != segment_ ||
            pending.name != checkpoint_name(pending.tick, generation_) || segment_ != segment_name(pending.tick, generation_))
            return std::unexpected("stale checkpoint writer");
    }
    const auto clear = [&] {
        std::lock_guard lock(mutex_);
        pending_ = false;
    };
    const auto format = detail::checkpoint_format(encoded);
    if (!format.valid()) return clear(), std::unexpected("invalid checkpoint version header");
    if (!expected_namespace_ && format.base > detail::legacy_format)
        return clear(), std::unexpected("world directory cannot use newer checkpoint formats");
    // Raw legacy data can include an explicit entity kind from format 13,
    // and sequences without terrain from 24. Validate before publication.
    if (expected_namespace_ || format.extended() || format.base >= detail::first_entity_kind_format) {
        const auto value = decode_checkpoint(encoded, {.expected_entity_namespace = expected_namespace_});
        if (!value) return clear(), std::unexpected("invalid checkpoint for this world: " + value.error());
        if (value->rules_id != rules_id_ || value->bundle_id != bundle_id_ || value->state.time != pending.tick ||
            value->state.entity_namespace != expected_namespace_)
            return clear(), std::unexpected("invalid checkpoint for this world");
    }
    // The data is written without the lock: logging continues meanwhile.
    if (auto ok = fs_.write_file(root_ / (pending.name + ".tmp"), encoded); !ok) return clear(), ok;
    if (auto ok = fs_.rename(root_ / (pending.name + ".tmp"), root_ / pending.name); !ok) return clear(), ok;
    if (auto ok = fs_.sync_directory(root_); !ok) return clear(), ok;
    Manifest next;
    {
        std::lock_guard lock(mutex_);
        // A recovery meanwhile has ended this checkpoint.
        if (!pending_ || pending.generation != generation_) return std::unexpected("stale checkpoint writer");
        pending_ = false;
        if (broken_) return std::unexpected("world history is unknown; recover first");
        next.checkpoint = pending.name;
        next.checkpoint_sha = sha256_hex(encoded);
        if (manifest_) {
            next.previous = pending.base_checkpoint;
            next.previous_sha = pending.base_sha;
            // Segments from the previous checkpoint on, so the fallback can replay to now.
            const auto prev_tick = parse_checkpoint(pending.base_checkpoint)->tick;
            for (const auto& s : manifest_->segments)
                if (parse_segment(s)->tick >= prev_tick) next.segments.push_back(s);
        } else {
            next.segments.push_back(pending.segment);
        }
        // A failure from here on leaves the old or the new manifest durable;
        // either recovers, but this object can no longer tell which.
        if (auto ok = write_manifest(next); !ok) {
            broken_ = true;
            segment_.clear();
            return ok;
        }
        manifest_ = next;
        trusted_ = fallback_ = Generation{next.checkpoint, next.checkpoint_sha, {}};
        // Still under the lock: the next checkpoint must not start a segment
        // that this manifest does not name while the directory is cleaned.
        remove_unreferenced(next);
    }
    return {};
}

Status WorldDirectory::publish_identity(const Upgrade& proof, std::span<const std::byte> replayed,
                                        std::span<const contracts::PlayerKey> reserved_players) {
    std::lock_guard lock(mutex_);
    if (!lock_ || !manifest_ || pending_ || broken_ || !segment_.empty() || expected_namespace_ || column_layout_)
        return std::unexpected("recover and stop the legacy writer before migration");
    const auto& source = proof.source;
    if (source.bundle_id != bundle_id_ || source.rules_id != rules_id_ || source.checkpoint_sha256 != manifest_->checkpoint_sha ||
        last_tick_ != proof.tail.tick || generation_ >= 9999999999ULL)
        return std::unexpected("migration source does not match recovery");
    const auto original = fs_.read_file(root_ / manifest_file);
    const auto base = fs_.read_file(root_ / manifest_->checkpoint);
    if (!original || sha256_hex(*original) != source.manifest_sha256 || !base ||
        detail::checkpoint_format(*base).wire() != detail::legacy_format || sha256_hex(*base) != source.checkpoint_sha256)
        return std::unexpected("legacy source changed");
    auto upgraded = upgrade_format_53(replayed, proof.replayed_sha256, source, proof.tail, proof.world_namespace, reserved_players);
    if (!upgraded) return std::unexpected(upgraded.error());
    upgraded->rules_id = contracts::identity_rules;
    const auto bytes = encode_checkpoint(*upgraded);
    if (sha256_hex(bytes) != proof.target_sha256) return std::unexpected("target differs from the committed upgrade");

    // Both generations use the same lock and directory. Publish one manifest,
    // never a fallback crossing the rule boundary. A retry after interruption
    // may see the new files while the old manifest is still authoritative.
    const auto generation = generation_ + 1;
    const auto next = checkpoint_name(last_tick_, generation);
    const auto segment = segment_name(last_tick_, generation);
    const auto stage = [&](const std::string& name, const std::vector<std::byte>& data) -> Status {
        const auto path = root_ / name;
        if (!fs_.exists(path)) {
            const auto tmp = root_ / (name + ".tmp");
            if (auto ok = fs_.write_file(tmp, data); !ok) return ok;
            if (auto ok = fs_.rename(tmp, path); !ok) return ok;
        }
        const auto read = fs_.read_file(path);
        if (!read || *read != data) return std::unexpected("conflicting migration file: " + name);
        return {};
    };
    if (auto ok = stage(next, bytes); !ok) return ok;
    if (auto ok = stage(segment, segment_header(last_tick_)); !ok) return ok;
    if (auto ok = fs_.sync_directory(root_); !ok) return ok;
    if (fs_.read_file(root_ / manifest_file) != original) return std::unexpected("manifest changed during migration");
    WorldDirectory target(fs_, root_, bundle_id_, upgraded->rules_id, proof.world_namespace);
    broken_ = true; // Even a failed directory sync can leave the new name visible.
    return target.write_manifest({next, proof.target_sha256, {}, {}, {segment}});
}

Status WorldDirectory::checkpoint(const Checkpoint& c) {
    if (c.bundle_id != bundle_id_ || c.rules_id != rules_id_) return std::unexpected("checkpoint from other bundle or rules");
    if (c.state.entity_namespace != expected_namespace_ || (!expected_namespace_ && c.state.has_entity_identity()))
        return std::unexpected("checkpoint identity does not match this world");
    if (std::ranges::any_of(c.packed, [](const auto& blocks) { return static_cast<bool>(blocks); }))
        return std::unexpected("packed blocks require a file per column");
    if (const auto format = detail::saving_format(c); !format) return std::unexpected(format.error());
    auto pending = begin_checkpoint(c.state.time);
    if (!pending) return std::unexpected(pending.error());
    return finish_checkpoint(*pending, encode_checkpoint(c));
}

void WorldDirectory::mark_dirty(std::uint64_t tick, std::span<const contracts::ChunkKey> columns) {
    std::lock_guard lock(mutex_);
    if (!tracked_through_) return;
    if (segment_.empty() || tick != last_tick_ || tick != *tracked_through_ + 1) {
        tracked_through_.reset();
        dirty_.clear();
        return;
    }
    dirty_.insert(columns.begin(), columns.end());
    tracked_through_ = tick;
}

void WorldDirectory::mark_projected(std::span<const contracts::ChunkKey> columns) {
    std::lock_guard lock(mutex_);
    if (tracked_through_) dirty_.insert(columns.begin(), columns.end());
}

Status WorldDirectory::prepare_columns(Checkpoint c, std::optional<FlatColumns> flat) {
    std::lock_guard lock(mutex_);
    if (c.state.time != last_tick_ || c.bundle_id != bundle_id_ || c.rules_id != rules_id_ ||
        c.state.entity_namespace != expected_namespace_ || (!expected_namespace_ && c.state.has_entity_identity()))
        return std::unexpected("column preparation does not match the active world and tick");

    return prepare_snapshot([c = std::move(c)]() mutable { return std::move(c); }, std::move(flat), false);
}

Status WorldDirectory::prepare_snapshot(std::move_only_function<Checkpoint()> snapshot, std::optional<FlatColumns> flat,
                                        bool hint) {
    if (!lock_ || !column_layout_ || !manifest_ || segment_.empty() || pending_ || broken_ || progress_.commands)
        return std::unexpected("column preparation requires an active column log");
    if (preparation_.valid()) return std::unexpected("a column preparation is already pending");
    if (hint) {
        collect_cleanup(false);
        if (cleanup_) return std::unexpected("cleanup still running");
    }
    // An interrupted change feed requires full comparison, just as at the
    // real save. Do not consume the live change feed or retain the index.
    const bool tracked = flat == last_flat_ && tracked_through_ == last_tick_ &&
                         last_tick_ > parse_checkpoint(manifest_->checkpoint)->tick;
    // It would take the new files for old ones.
    stop_cleanup();
    try {
        auto write = [&fs = fs_, root = root_, snapshot = std::move(snapshot),
                      previous = tracked ? columns_ : std::make_shared<detail::ColumnIndex>(),
                      pristine = pristine_, dirty = tracked ? std::optional{dirty_} : std::nullopt, flat = std::move(flat)]() mutable {
            auto state = snapshot();
            // The result may wait long for the next save, and this with it.
            snapshot = nullptr;
            return detail::prepare_column_files(fs, root, std::move(state), *previous, std::move(dirty), flat, pristine.get());
        };
        if (dynamic_cast<PosixFilesystem*>(&fs_)) {
            preparation_ = std::async(std::launch::async, std::move(write));
        } else {
            // Custom filesystems need no new thread-safety guarantees.
            std::packaged_task<Status()> task(std::move(write));
            auto result = task.get_future();
            task();
            preparation_ = std::move(result);
        }
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
    return {};
}

std::string WorldDirectory::finish_preparation() {
    if (!preparation_.valid()) return {};
    try {
        if (auto ok = preparation_.get(); !ok) return std::move(ok.error());
    } catch (const std::exception& error) {
        return error.what();
    } catch (...) {
        return "unknown column preparation failure";
    }
    return {};
}

Status WorldDirectory::checkpoint_columns(Checkpoint c, std::string* preparation_error, std::optional<FlatColumns> flat) {
    return save_columns(std::move(c), nullptr, preparation_error, std::move(flat));
}

Status WorldDirectory::checkpoint_with_prefix(Checkpoint c, const contracts::TickInput& first,
                                              std::string* preparation_error, std::optional<FlatColumns> flat) {
    return save_columns(std::move(c), &first, preparation_error, std::move(flat));
}

Status WorldDirectory::save_columns(Checkpoint c, const contracts::TickInput* first, std::string* preparation_error,
                                    std::optional<FlatColumns> flat, LiveWriter* live) {
    std::lock_guard lock(mutex_);
    if (first && (mode_ != WalMode::prefixes || !manifest_ || !column_layout_ || segment_.empty() ||
                  manifest_->prefix_from))
        return std::unexpected("prefix activation requires a writable ordinary player column log");
    if (progress_.commands) return std::unexpected("cannot checkpoint an open prefix");
    auto warning = finish_preparation();
    if (preparation_error) *preparation_error = std::move(warning);
    if (c.bundle_id != bundle_id_ || c.rules_id != rules_id_) return std::unexpected("checkpoint from other bundle or rules");
    if (c.state.entity_namespace != expected_namespace_ || (!expected_namespace_ && c.state.has_entity_identity()))
        return std::unexpected("checkpoint identity does not match this world");
    if (auto ok = acquire(); !ok) return ok;
    if (pending_ || broken_) return std::unexpected("checkpoint pending or world history unknown");
    if (!manifest_ && fs_.exists(root_ / manifest_file)) return std::unexpected("recover before saving an existing world");
    const auto tick = c.state.time;
    if (manifest_ && tick != last_tick_) return std::unexpected("column checkpoint does not match history");
    if (generation_ >= 9999999999ULL) return std::unexpected("storage generation exhausted");
    collect_switch(true); // only one writer of the manifest
    collect_check(false);
    collect_switch(true);
    stop_cleanup(); // a new column can have the name of an old file
    const auto serial = generation_ + 1;
    Manifest next;
    next.checkpoint = std::format("gen-{:020}-{:010}.bin", tick, serial);
    if (first) {
        next.prefix_from = serial;
        next.has_activation = true;
    } else if (manifest_) {
        next.prefix_from = manifest_->prefix_from;
        next.has_activation = manifest_->has_activation;
    }
    const bool framed = next.prefix_from.has_value();
    auto header = segment_header(tick, contracts::has_player_rules(rules_id_), WalMode::ordinary);
    auto position = progress_;
    const auto frame = [&](bool first_prefix) -> Status {
        header = segment_header(tick, contracts::has_player_rules(rules_id_), WalMode::prefixes);
        // This is the last logged admission before the new segment.
        // Zero is reserved for activation without a known predecessor.
        if ((!first_prefix && !position.admission) || position.admission >= INT64_MAX)
            return std::unexpected("unrepresentable WAL admission");
        put64(header, serial);
        put64(header, expected_namespace_->high);
        put64(header, expected_namespace_->low);
        put64(header, position.admission);
        put32(header, crc32_of(header));
        position.base = tick;
        position.generation = serial;
        position.ordinal = 0;
        return {};
    };
    if (framed) {
        if (auto ok = frame(first); !ok) return ok;
        // Encode before writing anything. The synced segment, including
        // this first prefix, must precede durable manifest publication.
        if (first) {
            if (auto ok = encode_record(*first, true, true, last_tick_, position, header); !ok) return ok;
        }
    }
    if (manifest_) {
        if (!make_check_) fallback_ = trusted_; // which is the current one then
        // Not always the current checkpoint: that one may be unreadable or
        // still wait for its check. A save alone retires no fallback, because
        // both generations can share a column file that is damaged by now.
        next.previous = fallback_->name;
        next.previous_sha = fallback_->sha;
        if (framed && !next.previous.starts_with("gen-"))
            return std::unexpected("prefix logs need a trusted column generation first");
        const auto base = *parse_checkpoint(next.previous);
        for (const auto& s : manifest_->segments)
            if (parse_segment(s)->generation >= base.generation) next.segments.push_back(s);
    }
    // The live publisher can defer this barrier until it catches up with
    // the log. A scheduled sync may cover the cut during staging.
    if (!live) {
        if (auto ok = sync_segment(); !ok) return ok;
    }
    // A policy change requires a fresh comparison, including previously
    // unmodified columns which may now use a different representation.
    // So does a second save of one tick, which repairs files. The first group
    // of a stopped clock follows a save of its own tick and does not wait.
    const bool tracked = flat == last_flat_ && tracked_through_ == tick && manifest_ &&
                         (first || tick > parse_checkpoint(manifest_->checkpoint)->tick);
    auto staged = detail::stage_columns(fs_, root_, serial, std::move(c), *columns_, tracked ? &dirty_ : nullptr, damaged_, flat,
                                         static_cast<bool>(make_check_), pristine_.get());
    if (!staged) return std::unexpected(staged.error());
    next.checkpoint_sha = sha256_hex(staged->bytes);
    const auto tmp = root_ / (next.checkpoint + ".tmp");
    if (auto ok = fs_.write_file(tmp, staged->bytes); !ok) return ok;
    if (auto ok = fs_.rename(tmp, root_ / next.checkpoint); !ok) return ok;
    const auto segment = segment_name(tick, serial);
    next.segments.push_back(segment);
    // Beside the ticks the first group comes from the log, which has it by now.
    if (live && !framed &&
        live->settle_format(mode_ == WalMode::prefixes && manifest_ && expected_namespace_ && next.previous.starts_with("gen-"))) {
        next.prefix_from = serial;
        next.has_activation = true;
        if (auto ok = frame(true); !ok) return ok;
    }
    if (auto ok = fs_.write_file(root_ / segment, header); !ok) return ok;
    if (live) {
        if (auto ok = live->catch_up(); !ok) return ok;
    }
    if (auto ok = fs_.sync_directory(root_); !ok) return ok;
    // A log that failed since then can lack what the old one still holds.
    if (live && live->log_failed_) return std::unexpected("log failed while saving");
    if (auto ok = write_manifest(next, live); !ok) {
        broken_ = true;
        segment_.clear();
        return ok;
    }

    manifest_ = next;
    column_layout_ = true;
    generation_ = serial;
    progress_ = position;
    segment_ = segment;
    last_tick_ = tick;
    tracked_through_ = tick;
    dirty_.clear();
    columns_ = std::make_shared<detail::ColumnIndex>(std::move(staged->columns));
    pristine_ = std::make_shared<detail::ColumnIndex>(std::move(staged->pristine));
    last_flat_ = std::move(flat);
    Generation written{next.checkpoint, next.checkpoint_sha, columns_};
    if (!fallback_) fallback_ = written;
    if (!make_check_ || !trusted_) trusted_ = written;
    if (make_check_ && !check_) begin_check(written);
    remove_unreferenced(*manifest_);
    return {};
}

// The thread that ticks only decides what stays. Listing the directory and
// removing thousands of files can take long on a busy disk.
void WorldDirectory::remove_unreferenced(const Manifest& m) {
    stop_cleanup();
    // Early column writes are in no index yet. The save that uses them comes
    // back here. So does the end of a switch: until then the next fallback,
    // whose check can be over before its save is, stands in neither manifest_
    // nor fallback_.
    if (preparation_.valid() || switch_) return;
    std::set<std::string> keep{std::string(manifest_file), m.checkpoint};
    if (!m.previous.empty()) keep.insert(m.previous);
    keep.insert(m.segments.begin(), m.segments.end());
    // A column can be shared by all of these, even after many checkpoints. A
    // generation that was replaced while its check ran is not in the manifest.
    // Once trusted it can become the next fallback, so its files stay as well.
    std::vector<Columns> held{columns_};
    for (const auto* generation : {fallback_ ? &*fallback_ : nullptr, trusted_ ? &*trusted_ : nullptr, check_ ? &check_->generation : nullptr}) {
        if (!generation) continue;
        keep.insert(generation->name);
        if (generation->columns) held.push_back(generation->columns);
    }
    auto stop = std::make_shared<std::atomic<bool>>(false);
    auto work = [&fs = fs_, root = root_, keep = std::move(keep), held = std::move(held), damaged = damaged_,
                 columns = column_layout_, stop]() mutable {
        std::set<std::string> moved;
        try {
            for (const auto& index : held)
                for (const auto& [_, hash] : *index) keep.insert(detail::column_name(hash));
            const auto names = fs.list(root);
            if (!names) return moved;
            for (const auto& n : *names) {
                if (*stop) break;
                if (keep.contains(n)) continue;
                std::string_view base = n;
                if (base.ends_with(".tmp")) base.remove_suffix(4);
                const bool column = columns && base.starts_with("col-") && base.ends_with(".bin") &&
                                    base.size() == 72 && valid_sha(base.substr(4, 64));
                const auto subject = unreadable_subject(base);
                if (subject && keep.contains(std::string(*subject))) continue;
                // The helper may replace the manifest or note a refusal now.
                // Only the thread that writes such a file may remove it.
                if (!column && !subject && !parse_checkpoint(base) && !parse_segment(base)) continue;
                // Files recovery found damaged stay for diagnosis under another name.
                if (damaged.contains(n)) {
                    (void)fs.rename(root / n, root / ("damaged-" + n));
                    moved.insert(n);
                } else (void)fs.remove(root / n);
            }
        } catch (const std::exception&) { // out of memory: the next save tries again
        }
        return moved;
    };
    auto result = make_check_ ? launch(std::move(work)) : [&] {
        std::promise<std::set<std::string>> done;
        done.set_value(work());
        return done.get_future();
    }();
    if (result.valid()) cleanup_.emplace(std::move(stop), std::move(result));
    collect_cleanup(false);
}

void WorldDirectory::collect_cleanup(bool wait) {
    if (!cleanup_) return;
    if (!wait && cleanup_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    for (const auto& name : cleanup_->result.get()) damaged_.erase(name);
    cleanup_.reset();
}

void WorldDirectory::stop_cleanup() {
    if (cleanup_) *cleanup_->stop = true;
    collect_cleanup(true);
}

WorldDirectory::~WorldDirectory() { cancel_check(); }

void WorldDirectory::check_generations(MakeGenerationCheck make) {
    std::lock_guard lock(mutex_);
    make_check_ = std::move(make);
}

// Runs on the helper thread. It reads one finished generation and the members
// of this object that never change.
WorldDirectory::CheckResult WorldDirectory::read_back(const Generation& generation, const MakeGenerationCheck& make,
                                                      const std::atomic<bool>& stop) const {
    CheckResult result;
    const auto begin = std::chrono::steady_clock::now();
    bool unsupported = false;
    try {
        const auto check = make();
        if (check.watch) check.watch(stop);
        detail::ColumnIndex columns;
        auto checkpoint = load(generation.name, generation.sha, unsupported, columns, result.damaged, check.terrain,
                               check.structures, &stop);
        if (!checkpoint) {
            result.status = std::unexpected(std::move(checkpoint.error()));
            // A file that cannot be read now may be readable later.
            result.refused = unsupported;
            const auto file = root_ / generation.name;
            const auto data = fs_.read_file(file);
            if (!stop && (data ? sha256_hex(*data) != generation.sha : !fs_.exists(file))) result.damaged.insert(generation.name);
        } else if (stop) {
            result.status = std::unexpected("interrupted");
        } else {
            result.refused = true;
            result.status = check.accept(std::move(*checkpoint));
        }
    } catch (const std::bad_alloc&) {
        result.refused = false;
        result.status = std::unexpected("not enough memory");
    } catch (const std::system_error& error) {
        result.refused = false;
        result.status = std::unexpected(error.what());
    } catch (const std::exception& error) {
        result.refused = !stop;
        result.status = std::unexpected(error.what());
    }
    if (result.status) result.refused = false;
    // Tell a later start that this is no format of a newer program, before
    // anything else can end this one.
    if (result.refused && !stop) {
        const auto path = root_ / unreadable_name(generation.name), tmp = Path(path.string() + ".tmp");
        auto ok = fs_.write_file(tmp, bytes_of(result.status.error() + '\n'));
        if (ok) ok = fs_.rename(tmp, path);
        if (ok) ok = fs_.sync_directory(root_);
        if (!ok) result.status = std::unexpected(std::format("{} (and cannot note it: {})", result.status.error(), ok.error()));
    }
    result.elapsed = std::chrono::steady_clock::now() - begin;
    return result;
}

// Runs the work on a thread of its own with the POSIX backend and at once with
// any other, which needs no thread safety. No future: no thread or memory now.
// The result is ready once the thread has destroyed all that it held. Taking
// it does not join the thread: on a busy machine that would wait until a
// thread of low priority runs again just to end.
template<class Work>
auto WorldDirectory::launch(Work work) -> std::future<decltype(work())> {
    using Result = decltype(work());
    try {
        std::promise<Result> promise;
        auto result = promise.get_future();
        if (!dynamic_cast<PosixFilesystem*>(&fs_)) {
            promise.set_value(work());
            return result;
        }
        std::thread([task = std::optional(std::move(work)), promise = std::move(promise)]() mutable {
#ifdef __linux__
            // Yield to the simulation where they share a processor.
            (void)::setpriority(PRIO_PROCESS, static_cast<id_t>(::gettid()), 10);
#endif
            try {
                auto value = (*task)();
                // Drop every borrow before the direct release to the waiter.
                // Nothing in the thread-exit path needs the directory.
                task.reset();
                promise.set_value(std::move(value));
            } catch (...) {
                task.reset();
                promise.set_exception(std::current_exception());
            }
        }).detach();
        return result;
    } catch (const std::exception&) {
        return {};
    }
}

void WorldDirectory::begin_check(const Generation& generation) {
    auto stop = std::make_shared<std::atomic<bool>>(false);
    // All possibly allocating copies must precede the launch. Once a
    // worker borrows this directory we must retain its future even on OOM.
    auto checking = generation;
    auto result = launch([this, generation, make = make_check_, stop] { return read_back(generation, make, *stop); });
    if (!result.valid()) return; // the next save tries again
    check_.emplace(std::move(checking), std::move(stop), std::move(result));
    collect_check(false);
}

// Under mutex_. Once the current generation was read back, the one trusted
// before it can replace an older fallback.
void WorldDirectory::collect_check(bool wait) {
    collect_switch(wait);
    if (!check_ || switch_) return;
    if (!wait && check_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    auto done = std::move(*check_);
    check_.reset();
    auto result = done.result.get();
    GenerationReport report{done.generation.name, parse_checkpoint(done.generation.name)->tick, result.status.has_value(),
                            result.refused || !result.damaged.empty(), result.status ? "" : result.status.error(), {}, result.elapsed};
    if (result.status) {
        auto before = std::exchange(trusted_, std::move(done.generation));
        if (manifest_ && !broken_ && !pending_ && manifest_->checkpoint == trusted_->name && before->name != fallback_->name &&
            (!manifest_->prefix_from || before->name.starts_with("gen-")))
            begin_switch(std::move(*before));
    }
    if (!result.damaged.empty()) {
        // The live world still holds what the damaged files should. Compare
        // every column at the next save, which repairs them.
        damaged_.merge(result.damaged);
        tracked_through_.reset();
        dirty_.clear();
    }
    report.fallback = manifest_ && !manifest_->previous.empty() ? manifest_->previous : fallback_->name;
    const bool newer = manifest_ && manifest_->checkpoint != report.name;
    reports_.push_back(std::move(report));
    // A generation that was saved meanwhile is the current one, so its files
    // and its index are still at hand.
    if (newer && make_check_ && !broken_ && !pending_ && manifest_->checkpoint.starts_with("gen-"))
        begin_check({manifest_->checkpoint, manifest_->checkpoint_sha, columns_});
    if (wait) collect_check(true);
}

// Names another fallback for the same history. The disk may be slow, so the
// thread that ticks does not write this manifest.
void WorldDirectory::begin_switch(Generation fallback) {
    auto next = *manifest_;
    next.previous = fallback.name;
    next.previous_sha = fallback.sha;
    const auto base = *parse_checkpoint(next.previous);
    std::erase_if(next.segments, [&](const auto& s) { return parse_segment(s)->generation < base.generation; });
    auto result = launch([this, next] { return write_manifest(next); });
    if (!result.valid()) return;
    switch_.emplace(std::move(next), std::move(fallback), std::move(result));
    collect_switch(false);
}

void WorldDirectory::collect_switch(bool wait) {
    if (!switch_) return;
    if (!wait && cleanup_) {
        // Completing the switch starts a fresh cleanup. Polling a report
        // must not join the old one while it is blocked in a removal.
        collect_cleanup(false);
        if (cleanup_) return;
    }
    if (!wait && switch_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    auto done = std::move(*switch_);
    switch_.reset();
    // After a failure either manifest may be visible. Both name this history,
    // and all files of both stay until the next save.
    if (auto status = done.result.get(); !status) {
        switch_error_ = std::move(status.error());
        return;
    }
    manifest_ = std::move(done.manifest);
    fallback_ = std::move(done.fallback);
    remove_unreferenced(*manifest_);
}

// Under mutex_, or in the destructor.
void WorldDirectory::cancel_check() noexcept {
    if (check_) *check_->stop = true;
    if (check_) check_->result.wait();
    if (switch_) switch_->result.wait();
    if (cleanup_) {
        (void)cleanup_->result.wait_for(cleanup_patience);
        *cleanup_->stop = true;
        cleanup_->result.wait();
    }
    check_.reset();
    switch_.reset();
    cleanup_.reset();
}

std::optional<GenerationReport> WorldDirectory::next_report() {
    std::lock_guard lock(mutex_);
    collect_check(false);
    collect_cleanup(false);
    if (reports_.empty()) return std::nullopt;
    auto report = std::move(reports_.front());
    reports_.pop_front();
    return report;
}

std::string WorldDirectory::take_switch_error() {
    std::lock_guard lock(mutex_);
    return std::exchange(switch_error_, {});
}

bool WorldDirectory::settle_fallback(std::optional<std::chrono::nanoseconds> limit) {
    std::lock_guard lock(mutex_);
    const auto start = std::chrono::steady_clock::now();
    while (limit && (check_ || switch_)) {
        const auto left = *limit - (std::chrono::steady_clock::now() - start);
        if (left <= left.zero()) {
            if (check_) *check_->stop = true;
            return false;
        }
        if (switch_ && cleanup_) (void)cleanup_->result.wait_for(left);
        else if (switch_) (void)switch_->result.wait_for(left);
        else (void)check_->result.wait_for(left);
        collect_check(false);
    }
    collect_check(true);
    if (!manifest_ || !trusted_ || trusted_->name != manifest_->checkpoint) return false;
    fallback_ = trusted_;
    return true;
}

void WorldDirectory::finish_check() {
    std::lock_guard lock(mutex_);
    collect_check(true);
    collect_cleanup(true);
}

Status WorldDirectory::append_prefix(const contracts::TickInput& input) {
    return append_record(input, true, true);
}

Status WorldDirectory::append(const contracts::TickInput& input, bool sync) {
    return append_record(input, sync, false);
}

Status WorldDirectory::append_record(const contracts::TickInput& input, bool sync, bool prefix) {
    std::lock_guard lock(mutex_);
    const bool framed = manifest_ && manifest_->prefix_from.has_value();
    if (prefix && !framed) return std::unexpected("append_prefix requires a published WAL version 19");
    if (!lock_) return std::unexpected("the world directory is not owned");
    if (segment_.empty()) return std::unexpected("no checkpoint: the log has no segment");
    auto next = progress_;
    std::vector<std::byte> record;
    if (auto ok = encode_record(input, prefix, framed, last_tick_, next, record); !ok) return ok;
    if (auto ok = fs_.append(root_ / segment_, record, sync); !ok) {
        // A partly written record would hide every later one: stop logging to
        // this segment. An unsignalled write may already be durable.
        // Recover a prefix log before deciding which tick to checkpoint.
        segment_.clear();
        if (framed) broken_ = true;
        return ok;
    }
    if (mode_ == WalMode::prefixes) progress_ = next;
    if (!prefix) last_tick_ = input.tick;
    return {};
}

Status WorldDirectory::encode_record(const contracts::TickInput& input, bool prefix, bool framed, std::uint64_t last_tick,
                                     Progress& next,
                                     std::vector<std::byte>& record) const {
    if (input.commands.size() > wal_limits.max_commands_per_tick) return std::unexpected("too many commands for a log record");
    for (const auto& cmd : input.commands) {
        if (!contracts::supports_extension(cmd, rules_id_, bundle_id_)) return std::unexpected("unsupported command in log input");
        if (!framed && mode_ == WalMode::prefixes) next.admission = std::max(next.admission, cmd.admission);
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(cmd.dimension)))
            return std::unexpected("command in unknown dimension");
        if (!contracts::has_player_rules(rules_id_)) {
            if (const auto* p = contracts::get_if<contracts::PlayerPresence>(&cmd.body); p && (p->held > 8 || !contracts::finite(p->position)))
                return std::unexpected("invalid legacy presence");
        }
    }
    if (!contracts::has_player_rules(rules_id_) && std::ranges::any_of(input.commands, [](const auto& cmd) {
            if (const auto* c = contracts::get_if<contracts::ConsumeItem>(&cmd.body)) return c->with_components;
            return contracts::holds_alternative<contracts::PlayerMove>(cmd.body) || contracts::holds_alternative<contracts::PlayerMode>(cmd.body) ||
                   contracts::holds_alternative<contracts::PlayerHurt>(cmd.body) || contracts::holds_alternative<contracts::PlayerEffect>(cmd.body) ||
                   contracts::holds_alternative<contracts::PlayerResume>(cmd.body) || contracts::holds_alternative<contracts::PlayerRespawn>(cmd.body) ||
                   contracts::holds_alternative<contracts::PlayerAttack>(cmd.body) || contracts::holds_alternative<contracts::PlayerSneak>(cmd.body) ||
                   contracts::holds_alternative<contracts::PlayerWake>(cmd.body);
        })) return std::unexpected("player command requires a player history");
    if (input.tick != last_tick + 1) return std::unexpected(std::format("tick {} does not follow {}", input.tick, last_tick));
    const auto payload = contracts::encode_tick_input(input, framed ? next.remaining() : wal_limits);
    if (!payload) return std::unexpected(std::format("cannot encode log record: {}", contracts::error_name(payload.error())));
    const auto start = record.size();
    const auto before = next;
    const auto length = static_cast<std::uint32_t>(payload->size() + (framed ? frame_identity : 0));
    record.reserve(start + length + (framed ? 12 : 8));
    put32(record, length);
    if (framed) {
        if (auto ok = next.consume(input, payload->size(), prefix); !ok) return ok;
        // An acknowledged prefix must be replayable, even on its own.
        if ((prefix || before.commands) &&
            !contracts::decode_tick_input(*payload, before.remaining(), true, true, true, true))
            return std::unexpected("unreadable WAL frame");
        put32(record, ~length);
        put32(record, 0);
        record.push_back(prefix ? prefix_kind : before.commands ? tail_kind : whole_kind);
        put64(record, next.ordinal++);
        put64(record, expected_namespace_->high);
        put64(record, expected_namespace_->low);
        put64(record, next.base);
        put64(record, next.generation);
    } else {
        put32(record, crc32_of(*payload));
    }
    record.insert(record.end(), payload->begin(), payload->end());
    if (framed) {
        const auto checksum = crc32_of(std::span(record).subspan(start + 12));
        for (unsigned i = 0; i != 4; ++i) record[start + 8 + i] = static_cast<std::byte>(checksum >> (i * 8));
    }
    return {};
}

} // namespace circuit::storage
