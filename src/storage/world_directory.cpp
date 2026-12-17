// SPDX-License-Identifier: AGPL-3.0-only
#include "checkpoint_format.hpp"
#include "columns.hpp"
#include <algorithm>
#include <circuit/storage/world_directory.hpp>
#include <cstring>
#include <exception>
#include <format>
#include <limits>
#include <set>
#include <sstream>
#include <utility>
#include <zlib.h>

namespace circuit::storage {
namespace {
constexpr std::string_view manifest_file = "manifest";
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
constexpr char segment_format = 18; // v14 player inputs 49 through 58, animal, wear, placement and item summon tags 59 through 63
constexpr char original_segment_format = 17;
constexpr std::size_t segment_magic_size = 8;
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

std::vector<std::byte> segment_header(std::uint64_t tick, bool players = false) {
    std::vector<std::byte> header(segment_magic_size);
    std::memcpy(header.data(), segment_prefix.data(), segment_prefix.size());
    header[segment_prefix.size()] = static_cast<std::byte>(players ? segment_format : original_segment_format);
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
bool valid_sha(std::string_view s) {
    return s.size() == 64 && std::ranges::all_of(s, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
} // namespace

std::string checkpoint_name(std::uint64_t tick, std::uint64_t generation) {
    return std::format("ckpt-{:020}-{:010}.bin", tick, generation);
}
std::string segment_name(std::uint64_t tick, std::uint64_t generation) {
    return std::format("wal-{:020}-{:010}.log", tick, generation);
}

WorldDirectory::WorldDirectory(Filesystem& fs, Path root, std::string bundle_id, std::string rules_id,
                               std::optional<entity::Uuid> expected_namespace)
    : fs_(fs), root_(std::move(root)), bundle_id_(std::move(bundle_id)), rules_id_(std::move(rules_id)),
      expected_namespace_(expected_namespace) {}

Status WorldDirectory::acquire() {
    if (lock_) return {};
    if (contracts::persistent_rules(rules_id_) != expected_namespace_.has_value() || expected_namespace_ == entity::Uuid{})
        return std::unexpected("world namespace does not match the requested rules");
    if (auto ok = fs_.create_directories(root_); !ok) return ok;
    auto held = fs_.lock(root_ / lock_file_name);
    if (!held) return std::unexpected(std::format("the world {} is in use: {}", root_.string(), held.error()));
    lock_ = std::move(*held);
    return {};
}

Status WorldDirectory::write_manifest(const Manifest& m) {
    std::string text = std::format("circuit-world {}\nbundle {}\nrules {}\ncheckpoint {} {}\n",
                                   m.checkpoint.starts_with("gen-") ? 2 : 1, bundle_id_, rules_id_, m.checkpoint, m.checkpoint_sha);
    if (!m.previous.empty()) text += std::format("previous {} {}\n", m.previous, m.previous_sha);
    for (const auto& s : m.segments) text += std::format("wal {}\n", s);
    const auto tmp = root_ / "manifest.tmp";
    if (auto ok = fs_.write_file(tmp, bytes_of(text)); !ok) return ok;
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
        } else if (key == "wal") {
            if (!parse_segment(a)) return std::unexpected(std::format("invalid manifest line `{}`", line));
            m.segments.push_back(a);
        } else if (!key.empty()) {
            return std::unexpected(std::format("unknown manifest line `{}`", line));
        }
    }
    if (!header || !bundle || !rules || m.checkpoint.empty() || columns != m.checkpoint.starts_with("gen-") ||
        (!columns && m.previous.starts_with("gen-"))) return std::unexpected("incomplete manifest");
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
                                                           detail::ColumnIndex& columns, std::set<std::string>& damaged) const {
    columns.clear();
    const auto data = fs_.read_file(root_ / name);
    if (!data) return std::unexpected(data.error());
    if (sha256_hex(*data) != sha) return std::unexpected(std::format("{} does not match the manifest", name));
    const bool indexed = name.starts_with("gen-");
    const auto format = detail::checkpoint_format(*data);
    const auto expected = rules_id_ == contracts::player_rules ? detail::player_format : detail::identity_format;
    if (!indexed && ((format.extended() && !format.valid()) ||
                     (expected_namespace_ ? format.base != expected : format.base > detail::legacy_format))) {
        unsupported = true;
        return std::unexpected(expected_namespace_ ? "checkpoint identity format does not match this world" :
                                                  "world directory cannot use newer checkpoint formats");
    }
    const auto file = *parse_checkpoint(name);
    auto c = indexed ? detail::load_columns(fs_, root_, file.generation, *data, expected_namespace_ ? expected : detail::legacy_format,
                                             columns, unsupported, damaged)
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

Status WorldDirectory::read_segment(const std::string& name, std::uint64_t& tick, std::vector<contracts::TickInput>& out,
                                    std::vector<std::string>& notes, std::set<std::string>& damaged) const {
    const auto data = fs_.read_file(root_ / name);
    if (!data) return std::unexpected(std::format("cannot read {}: {}", name, data.error()));
    const std::span<const std::byte> in(*data);
    std::size_t at = segment_magic_size + 8;
    if (in.size() < at) {
        notes.push_back(std::format("{} has an incomplete header", name));
        damaged.insert(name);
        return {};
    }
    const auto format = std::to_integer<char>(in[segment_prefix.size()]);
    if (!std::equal(segment_prefix.begin(), segment_prefix.end(), reinterpret_cast<const char*>(in.data())) ||
        format < 0 || format > segment_format || get(in, segment_magic_size, 8) != tick)
        return std::unexpected(std::format("{} has an invalid header at tick {}", name, tick));
    if ((format == segment_format) != (rules_id_ == contracts::player_rules))
        return std::unexpected("segment belongs to other player rules");
    while (at < in.size()) {
        if (in.size() - at < 8) break;
        const auto length = static_cast<std::size_t>(get(in, at, 4));
        const auto crc = static_cast<std::uint32_t>(get(in, at + 4, 4));
        if (in.size() - at - 8 < length) break;
        if (length > wal_limits.max_bytes) return std::unexpected(std::format("{}: oversized record after tick {}", name, tick));
        const auto payload = in.subspan(at + 8, length);
        if (crc32_of(payload) != crc) break;
        // A record with a valid checksum is not a torn write: one that does not
        // decode or does not continue the history means the log is corrupt.
        auto input = contracts::decode_tick_input(payload, wal_limits, format >= 1, format >= 2, format >= 7, format == segment_format);
        if (!input) return std::unexpected(std::format("{}: undecodable record after tick {}: {}", name, tick, contracts::error_name(input.error())));
        if (!contracts::supports_extensions(input->commands, rules_id_))
            return std::unexpected(std::format("{}: unsupported command after tick {}", name, tick));
        if (input->tick != tick + 1)
            return std::unexpected(std::format("{}: record for tick {} after tick {}", name, input->tick, tick));
        tick = input->tick;
        out.push_back(std::move(*input));
        at += 8 + length;
    }
    if (at < in.size()) {
        notes.push_back(std::format("{}: discarded {} bytes of an incomplete or damaged tail after tick {}", name, in.size() - at, tick));
        damaged.insert(name);
    }
    return {};
}

std::expected<std::optional<Recovery>, std::string> WorldDirectory::recover() {
    std::lock_guard lock(mutex_);
    return recover_locked();
}

std::expected<std::optional<Recovery>, std::string> WorldDirectory::recover_locked() {
    const auto warning = finish_preparation();
    if (auto ok = acquire(); !ok) return std::unexpected(ok.error());
    // Until recovery succeeds, neither an old writer nor a checkpoint may
    // replace a history whose last durable tick is unknown.
    broken_ = true;
    segment_.clear();
    pending_ = false;
    tracked_through_.reset();
    dirty_.clear();
    auto manifest = read_manifest();
    if (!manifest) return std::unexpected(manifest.error());
    if (!*manifest) {
        broken_ = false;
        generation_ = 0;
        columns_.clear();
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
    bool unsupported = false;
    detail::ColumnIndex columns;
    auto base = load(m.checkpoint, m.checkpoint_sha, unsupported, columns, damaged);
    if (unsupported) return std::unexpected(base.error());
    bool fallback = false;
    if (!base) {
        r.notes.push_back(std::format("current checkpoint unusable: {}", base.error()));
        damaged.insert(m.checkpoint);
        if (m.previous.empty()) return std::unexpected(std::format("no usable checkpoint: {}", base.error()));
        base = load(m.previous, m.previous_sha, unsupported, columns, damaged);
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
    for (auto seg = first; seg != m.segments.end(); ++seg) {
        if (parse_segment(*seg)->tick != tick)
            return std::unexpected(std::format("{} does not continue tick {}", *seg, tick));
        if (auto ok = read_segment(*seg, tick, r.inputs, r.notes, damaged); !ok) return std::unexpected(ok.error());
    }
    broken_ = false;
    damaged_ = std::move(damaged);
    manifest_ = m;
    columns_ = std::move(columns);
    column_layout_ = m.checkpoint.starts_with("gen-");
    generation_ = parse_checkpoint(m.checkpoint)->generation;
    if (!m.previous.empty()) generation_ = std::max(generation_, parse_checkpoint(m.previous)->generation);
    for (const auto& seg : m.segments) generation_ = std::max(generation_, parse_segment(seg)->generation);
    if (fallback) {
        // Later checkpoints and the fallback refer to the checkpoint that was read.
        manifest_->checkpoint = m.previous;
        manifest_->checkpoint_sha = m.previous_sha;
    }
    last_tick_ = tick;
    return std::optional<Recovery>{std::move(r)};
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
    if (!segment_.empty())
        if (auto ok = fs_.append(root_ / segment_, {}, true); !ok) return std::unexpected(ok.error());
    // A new generation never reuses a name the durable manifest refers to.
    const auto generation = generation_ + 1;
    const auto header = segment_header(tick, rules_id_ == contracts::player_rules);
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
    }
    remove_unreferenced(next);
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

Status WorldDirectory::prepare_columns(Checkpoint c) {
    std::lock_guard lock(mutex_);
    if (!lock_ || !column_layout_ || !manifest_ || segment_.empty() || pending_ || broken_)
        return std::unexpected("column preparation requires an active column log");
    if (preparation_.valid()) return std::unexpected("a column preparation is already pending");
    if (c.state.time != last_tick_ || c.bundle_id != bundle_id_ || c.rules_id != rules_id_ ||
        c.state.entity_namespace != expected_namespace_ || (!expected_namespace_ && c.state.has_entity_identity()))
        return std::unexpected("column preparation does not match the active world and tick");

    // An interrupted change feed requires full comparison, just as at the
    // real save. Do not consume the live change feed or retain the index.
    const bool tracked = tracked_through_ == last_tick_ && last_tick_ > parse_checkpoint(manifest_->checkpoint)->tick;
    try {
        auto write = [&fs = fs_, root = root_, snapshot = std::move(c),
                      previous = tracked ? columns_ : detail::ColumnIndex{},
                      dirty = tracked ? std::optional{dirty_} : std::nullopt]() mutable {
            return detail::prepare_column_files(fs, root, std::move(snapshot), std::move(previous), std::move(dirty));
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

Status WorldDirectory::checkpoint_columns(Checkpoint c, std::string* preparation_error) {
    std::lock_guard lock(mutex_);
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
    const auto serial = generation_ + 1;
    Manifest next;
    next.checkpoint = std::format("gen-{:020}-{:010}.bin", tick, serial);
    if (manifest_) {
        next.previous = manifest_->checkpoint;
        next.previous_sha = manifest_->checkpoint_sha;
        const auto base = *parse_checkpoint(next.previous);
        for (const auto& s : manifest_->segments)
            if (parse_segment(s)->generation >= base.generation) next.segments.push_back(s);
    }
    // A single cut with the log. A failure before the manifest switch
    // leaves the original segment as the only writable history.
    if (!segment_.empty())
        if (auto ok = fs_.append(root_ / segment_, {}, true); !ok) return ok;
    const bool tracked = tracked_through_ == tick && manifest_ && tick > parse_checkpoint(next.previous)->tick;
    auto staged = detail::stage_columns(fs_, root_, serial, std::move(c), columns_, tracked ? &dirty_ : nullptr, damaged_);
    if (!staged) return std::unexpected(staged.error());
    next.checkpoint_sha = sha256_hex(staged->bytes);
    const auto tmp = root_ / (next.checkpoint + ".tmp");
    if (auto ok = fs_.write_file(tmp, staged->bytes); !ok) return ok;
    if (auto ok = fs_.rename(tmp, root_ / next.checkpoint); !ok) return ok;
    const auto segment = segment_name(tick, serial);
    next.segments.push_back(segment);
    if (auto ok = fs_.write_file(root_ / segment, segment_header(tick, rules_id_ == contracts::player_rules)); !ok) return ok;
    if (auto ok = fs_.sync_directory(root_); !ok) return ok;
    if (auto ok = write_manifest(next); !ok) {
        broken_ = true;
        segment_.clear();
        return ok;
    }

    manifest_ = next;
    column_layout_ = true;
    generation_ = serial;
    segment_ = segment;
    last_tick_ = tick;
    tracked_through_ = tick;
    dirty_.clear();
    // The previous generation is still a complete recovery point. A
    // column may be shared by both indices, even after many checkpoints.
    std::set<std::string> keep;
    for (const auto& [_, hash] : columns_) keep.insert(detail::column_name(hash));
    columns_ = std::move(staged->columns);
    for (const auto& [_, hash] : columns_) keep.insert(detail::column_name(hash));
    remove_unreferenced(next, std::move(keep));
    return {};
}

void WorldDirectory::remove_unreferenced(const Manifest& m, std::set<std::string> keep) {
    keep.insert(std::string(manifest_file));
    keep.insert(m.checkpoint);
    if (!m.previous.empty()) keep.insert(m.previous);
    keep.insert(m.segments.begin(), m.segments.end());
    const auto names = fs_.list(root_);
    if (!names) return;
    for (const auto& n : *names) {
        if (keep.contains(n)) continue;
        std::string_view base = n;
        if (base.ends_with(".tmp")) base.remove_suffix(4);
        const bool column = column_layout_ && base.starts_with("col-") && base.ends_with(".bin") &&
                            base.size() == 72 && valid_sha(base.substr(4, 64));
        if (!column && n != "manifest.tmp" && !parse_checkpoint(base) && !parse_segment(base)) continue;
        // Files recovery found damaged stay for diagnosis under another name.
        if (damaged_.erase(n) > 0) (void)fs_.rename(root_ / n, root_ / ("damaged-" + n));
        else (void)fs_.remove(root_ / n);
    }
}

Status WorldDirectory::append(const contracts::TickInput& input, bool sync) {
    std::lock_guard lock(mutex_);
    if (!lock_) return std::unexpected("the world directory is not owned");
    if (segment_.empty()) return std::unexpected("no checkpoint: the log has no segment");
    if (input.commands.size() > wal_limits.max_commands_per_tick) return std::unexpected("too many commands for a log record");
    for (const auto& cmd : input.commands) {
        if (!contracts::supports_extension(cmd, rules_id_)) return std::unexpected("unsupported command in log input");
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(cmd.dimension)))
            return std::unexpected("command in unknown dimension");
        if (rules_id_ != contracts::player_rules) {
            if (const auto* p = std::get_if<contracts::PlayerPresence>(&cmd.body); p && (p->held > 8 || !contracts::finite(p->position)))
                return std::unexpected("invalid legacy presence");
        }
    }
    if (rules_id_ != contracts::player_rules && std::ranges::any_of(input.commands, [](const auto& cmd) {
            if (const auto* c = std::get_if<contracts::ConsumeItem>(&cmd.body)) return c->with_components;
            return std::holds_alternative<contracts::PlayerMove>(cmd.body) || std::holds_alternative<contracts::PlayerMode>(cmd.body) ||
                   std::holds_alternative<contracts::PlayerHurt>(cmd.body) || std::holds_alternative<contracts::PlayerEffect>(cmd.body) ||
                   std::holds_alternative<contracts::PlayerResume>(cmd.body) || std::holds_alternative<contracts::PlayerRespawn>(cmd.body) ||
                   std::holds_alternative<contracts::PlayerAttack>(cmd.body) || std::holds_alternative<contracts::PlayerSneak>(cmd.body);
        })) return std::unexpected("player command requires a player history");
    if (input.tick != last_tick_ + 1) return std::unexpected(std::format("tick {} does not follow {}", input.tick, last_tick_));
    const auto payload = contracts::encode_tick_input(input, wal_limits);
    if (!payload) return std::unexpected(std::format("cannot encode log record: {}", contracts::error_name(payload.error())));
    std::vector<std::byte> record;
    record.reserve(payload->size() + 8);
    put32(record, static_cast<std::uint32_t>(payload->size()));
    put32(record, crc32_of(*payload));
    record.insert(record.end(), payload->begin(), payload->end());
    if (auto ok = fs_.append(root_ / segment_, record, sync); !ok) {
        // A partly written record would hide every later one: stop logging to
        // this segment. A checkpoint of the state at the last logged tick
        // starts a new one.
        segment_.clear();
        return ok;
    }
    last_tick_ = input.tick;
    return {};
}

} // namespace circuit::storage
