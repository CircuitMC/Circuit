// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "checkpoint_format.hpp"
#include <atomic>
#include <circuit/storage/checkpoint.hpp>
#include <circuit/storage/filesystem.hpp>
#include <circuit/storage/world_directory.hpp>
#include <optional>
#include <set>

namespace circuit::storage::detail {

using ColumnIndex = std::map<contracts::ChunkKey, std::string>;

// Select the header before splitting out columns, including reused ones.
std::expected<CheckpointFormat, std::string> saving_format(const Checkpoint& checkpoint);
std::vector<std::byte> encode_header(const Checkpoint& checkpoint, CheckpointFormat format, const CheckpointOptions& options = {});

// Header-only levels must survive until their columns are attached.
// Canonicalizing earlier could erase an idle level and its random state.
std::expected<Checkpoint, std::string> decode_header(std::span<const std::byte> bytes, const CheckpointLimits& limits,
                                                      bool complete = false, bool* unsupported = nullptr);
// Check for sequence-only levels only after all columns are present. An
// unmarked one cannot be safely discarded or replaced by an older snapshot.
Status complete_snapshot(Checkpoint& checkpoint, CheckpointFormat format, bool* unsupported);
std::vector<std::byte> encode_column(const gameplay::LevelDump& column, std::int32_t format);
std::expected<gameplay::LevelDump, std::string> decode_column(std::span<const std::byte> bytes, contracts::ChunkKey key,
                                                            std::int32_t format);

struct Generation {
    ColumnIndex columns;
    std::vector<std::byte> bytes;
    ColumnIndex pristine{}; // the digests of columns that equal their terrain and need no file
};

// Stages payloads only. Never publish an index or repair a damaged slot.
// Like `previous`, `pristine` comes from the last save under the same policy.
// Its columns are generated and compared again only if they are dirty.
Status prepare_column_files(Filesystem& fs, const Path& root, Checkpoint checkpoint, ColumnIndex previous,
                            std::optional<std::set<contracts::ChunkKey>> dirty, const std::optional<FlatColumns>& flat = {},
                            const ColumnIndex* pristine = nullptr);

// Stage immutable columns. The caller syncs the new directory entries and
// publishes the index with the next segment in a single manifest switch. With
// repair, a file whose content does not match its name is written again even
// if no recovery or check has found it damaged.
std::expected<Generation, std::string> stage_columns(Filesystem& fs, const Path& root, std::uint64_t generation,
                                                    Checkpoint checkpoint, const ColumnIndex& previous,
                                                    const std::set<contracts::ChunkKey>* dirty, std::set<std::string>& damaged,
                                                    const std::optional<FlatColumns>& flat = {}, bool repair = false,
                                                    const ColumnIndex* pristine = nullptr);
std::expected<Checkpoint, std::string> load_columns(const Filesystem& fs, const Path& root, std::uint64_t generation,
                                                   std::span<const std::byte> bytes, std::int32_t format, ColumnIndex& columns,
                                                   bool& unsupported, std::set<std::string>& damaged,
                                                   const TerrainLoader& terrain = {},
                                                   const StructureLoader& structures = {},
                                                   const std::atomic<bool>* stop = nullptr); // set: fail soon
std::string column_name(std::string_view sha);

} // namespace circuit::storage::detail
