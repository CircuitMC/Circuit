// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/command_block.hpp>
#include <circuit/contracts/animal.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/score.hpp>
#include <circuit/contracts/slot_read.hpp>
#include <circuit/contracts/world_operation.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace circuit::contracts {

// These codes match the six numeric NBT tag types. Keep paths owned by
// the replay record. No command text or live selector is needed on apply.
enum class StoreNumber : std::uint8_t { byte_ = 1, short_, int_, long_, float_, double_ };

// One nameless NBT value. Unlike a whole storage record this may be a
// scalar, array or list. Validate the complete tree once on construction.
class StorageLiteral {
public:
    [[nodiscard]] static std::optional<StorageLiteral> read(std::span<const std::byte>);
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept {
        return data_ ? std::span<const std::byte>(*data_) : std::span<const std::byte>{};
    }
    bool operator==(const StorageLiteral& other) const noexcept {
        return data_ == other.data_ || (data_ && other.data_ && *data_ == *other.data_);
    }
private:
    std::shared_ptr<const std::vector<std::byte>> data_;
};

struct StoreEdit {
    enum class Kind : std::uint8_t { set = 1, merge, insert, remove };
    Kind kind{};
    std::int32_t index{};
    StorageLiteral literal{};

    [[nodiscard]] bool valid() const noexcept {
        if (kind < Kind::set || kind > Kind::remove || (index && kind != Kind::insert)) return false;
        const auto bytes = literal.bytes();
        if (kind == Kind::remove) return bytes.empty();
        return !bytes.empty() && (kind != Kind::merge || bytes.front() == std::byte{10});
    }
    bool operator==(const StoreEdit&) const noexcept = default;
};

struct StorePath {
    static constexpr std::size_t max_bytes = 1024;
    std::string id, path;
    StoreNumber type{};
    double scale{};
    std::optional<StoreEdit> edit{};

    [[nodiscard]] bool valid() const noexcept {
        if (!valid_storage_id(id) || path.size() > max_bytes ||
            path.find_first_of("\r\n\0", 0, 3) != path.npos || !utf16_length(path)) return false;
        if (edit) return type == StoreNumber{} && !std::bit_cast<std::uint64_t>(scale) && edit->valid() &&
                         (!path.empty() || edit->kind == StoreEdit::Kind::merge);
        return !path.empty() && type >= StoreNumber::byte_ && type <= StoreNumber::double_ && std::isfinite(scale);
    }
    bool operator==(const StorePath& other) const noexcept {
        return id == other.id && path == other.path && type == other.type && edit == other.edit &&
               std::bit_cast<std::uint64_t>(scale) == std::bit_cast<std::uint64_t>(other.scale);
    }
};

// Ordinary stores receive the real count or success. A conditional
// destination receives a resolved constant only on its selected branch.
// A literal storage edit has no numeric input.
enum class StoreWhen : std::uint8_t { always, changed, unchanged };

// Bind the physical target before forking or running a command.
// A cell removed and recreated during the leaf has a different order.
struct StoreBlock {
    enum class Field : std::uint8_t {
        success_count = 1, last_execution, track_output, update_last, automatic, powered, condition, output_signal
    };
    BlockPos pos{};
    std::uint64_t order{};
    Field field{};
    StoreNumber type{};
    double scale{};
    [[nodiscard]] bool valid() const noexcept {
        return within_border(pos) && pos.y >= -4096 && pos.y < 4096 && order != UINT64_MAX &&
            field >= Field::success_count && field <= Field::output_signal &&
            type >= StoreNumber::byte_ && type <= StoreNumber::double_ && std::isfinite(scale);
    }
    bool operator==(const StoreBlock& other) const noexcept {
        return pos == other.pos && order == other.order && field == other.field && type == other.type &&
            std::bit_cast<std::uint64_t>(scale) == std::bit_cast<std::uint64_t>(other.scale);
    }
};

struct StoreDestination {
    bool success{};
    std::variant<std::vector<ScoreKey>, StorePath, StoreBlock> target;
    StoreWhen when{};
    std::int32_t constant{};
    [[nodiscard]] bool active(std::int32_t count) const noexcept {
        return when == StoreWhen::always || (when == StoreWhen::changed) == (count != 0);
    }
    [[nodiscard]] std::int32_t value(std::int32_t count, bool ok) const noexcept {
        if (when != StoreWhen::always) return constant;
        return success ? std::int32_t(ok) : count;
    }
    [[nodiscard]] std::int32_t value(std::int32_t count) const noexcept { return value(count, count != 0); }
    bool operator==(const StoreDestination&) const = default;
};

// Table names are part of the replay input. Their definitions and item
// numbers belong to the selected game data, never to a client packet.
struct LootGrant {
    enum class Mode : std::uint8_t { reward, give, spawn, insert, replace_entity = 5 };
    PlayerKey source{};
    std::vector<std::string> tables{};
    Mode mode{};
    std::vector<PlayerKey> recipients{};
    Vec3 destination{};

    // Tag 325 binds the executor separately from the source and targets.
    // A mine reads the cell when it executes, never when the selector runs.
    struct Mine {
        BlockPos pos;
        ItemStack tool;
        bool operator==(const Mine&) const = default;
    };
    struct Slots {
        std::vector<BoundActor> targets;
        std::uint16_t first{};
        std::optional<std::uint32_t> count{};
        bool operator==(const Slots&) const = default;
    };
    std::optional<BoundActor> executor{};
    std::optional<Mine> mine{};
    std::optional<Slots> slots{};
    // A table spelled out in the command instead of a name. Only a line that
    // the world runs itself has one: no log and no save can hold it.
    std::shared_ptr<const void> own{};

    [[nodiscard]] bool extended() const noexcept { return mine || slots; }
    [[nodiscard]] bool valid_request() const noexcept;
    bool operator==(const LootGrant&) const = default;
    [[nodiscard]] bool valid(bool framed = false) const {
        if (extended()) return framed && valid_request();
        if (executor) return false;
        // A framed command has a separate origin, so its executor may
        // be absent. The empty inline table is encoded without a name.
        if ((framed ? (mode == Mode::reward || tables.size() > 1) : (source == PlayerKey{} || tables.empty())) ||
            tables.size() > 1024 ||
            !std::ranges::all_of(tables, valid_storage_id) || mode > Mode::insert ||
            (!framed && mode != Mode::reward && tables.size() != 1)) return false;
        if (mode == Mode::give) {
            if (recipients.empty() || recipients.size() > 1024) return false;
            auto sorted = recipients;
            std::ranges::sort(sorted);
            if (sorted.front() == PlayerKey{} || std::ranges::adjacent_find(sorted) != sorted.end()) return false;
        } else if (!recipients.empty()) return false;
        if (mode == Mode::insert || mode == Mode::spawn)
            return within_border(destination) && destination.y >= -30'000'000 && destination.y < 30'000'000;
        return destination == Vec3{} && !std::signbit(destination.x) &&
               !std::signbit(destination.y) && !std::signbit(destination.z);
    }
};

// One admission owns the entire leaf and its ordered callbacks. Count
// direct placement changes at execution, including failures and zero,
// independently of any other source using the same tick.
struct Command;

// A single typed spawn. Other commands and nested callback lists cannot
// enter this field. Equality compares the request, never its allocation.
class StoredSummon {
public:
    [[nodiscard]] bool assign(Command);
    [[nodiscard]] explicit operator bool() const noexcept { return bool(actor_); }
    [[nodiscard]] bool in(DimensionId level) const noexcept;
    [[nodiscard]] const Command& command() const noexcept { return *actor_; }
    bool operator==(const StoredSummon&) const;
private:
    std::shared_ptr<const Command> actor_;
};

struct ActorEffect {
    static constexpr std::uint8_t clear_all = 255;
    std::uint8_t id{}, amplifier{};
    std::int32_t duration{};
    bool hidden{};
    [[nodiscard]] bool valid() const noexcept {
        if (duration == 0) return (id == clear_all || id < 39) && !amplifier && !hidden;
        const auto limit = id == 5 || id == 6 || id == 22 ? 1'000'000 : 20'000'000;
        return id < 39 && duration >= -1 && duration <= limit;
    }
    bool operator==(const ActorEffect&) const = default;
};

struct StoredPlacement {
    static constexpr std::size_t max_cells = 32768, max_destinations = 16, max_targets = 4096;
    // The game rule bounds the blocks of one command and can be raised.
    // This is what one command can change at most whatever the rule says.
    static constexpr std::size_t max_fill = std::size_t{1} << 22;
    BlockPos from, to;
    std::uint32_t state{};
    bool fill{};
    std::optional<PassiveSpawner> spawner{};
    std::vector<StoreDestination> stores;
    // Explicit function return with no external store. Only tag 124
    // accepts this form. An ordinary empty callback list stays invalid.
    bool return_only{};
    CommandRecord program{};
    // Tag 199 reuses the deferred receipt and ordered destinations.
    // The origin is stored in from, with no state or placement options.
    std::optional<LootGrant> loot{};
    StoredSummon summon{};
    std::vector<BoundActor> actors{};
    std::optional<ActorEffect> effect{};
    // Tag 303. The origin is stored in from, like the other leaves.
    std::optional<WorldOperation> operation{};
    // Tag 317. The player slot that an item given to other entities is a copy of.
    std::optional<SlotRead> read{};
    [[nodiscard]] bool valid_actors() const noexcept;

    // Preserve the original diagonal for endpoint loading checks.
    // A failed fill still reports its volume. Bound each factor before
    // multiplication so the count fits the signed command reply.
    [[nodiscard]] std::size_t volume() const noexcept {
        std::size_t cells{1};
        const auto axis = [&](std::int32_t first, std::int32_t last) {
            const auto size = (last >= first ? std::int64_t(last) - first : std::int64_t(first) - last) + 1;
            if (std::uint64_t(size) > std::numeric_limits<std::int32_t>::max() / cells) return false;
            cells *= static_cast<std::size_t>(size);
            return true;
        };
        if (!axis(from.x, to.x) || !axis(from.y, to.y) || !axis(from.z, to.z)) return 0;
        return cells;
    }

    // Oversize requests can only check the endpoints and live fill rule.
    // They never enumerate an interior column or place any blocks.
    [[nodiscard]] std::size_t work() const noexcept {
        if (!actors.empty()) return actors.size();
        if (operation) return operation_work(*operation);
        if (loot && loot->slots)
            return loot->slots->targets.size() * std::max(1u, loot->slots->count.value_or(1));
        const auto size = volume();
        return size > max_fill ? 1 : size;
    }

    [[nodiscard]] bool writes_block_data() const noexcept {
        for (const auto& store : stores)
            if (std::holds_alternative<StoreBlock>(store.target)) return true;
        return false;
    }

    [[nodiscard]] bool conditional() const noexcept {
        if (return_only) return true;
        for (const auto& store : stores)
            if (store.when != StoreWhen::always) return true;
        return false;
    }
    [[nodiscard]] bool valid(DimensionId level) const noexcept {
        if (effect && (!effect->valid() || actors.empty())) return false;
        if (read && (!operation || !std::holds_alternative<SetActorItem>(*operation))) return false;
        if (operation && (!valid_operation(*operation) || !actors.empty() || loot || summon || fill || spawner ||
                          program || state || !within_border(from) || from.y < -30'000'000 || from.y > 30'000'000)) return false;
        if (!actors.empty() && (loot || summon || fill || spawner || program || state || !within_border(from) ||
                              from.y < -4096 || from.y > 4096 || !valid_actors())) return false;
        if (summon && (!summon.in(level) || loot || fill || spawner || program || state ||
                       !within_border(from) || from.y < -4096 || from.y > 4096)) return false;
        if (loot && (fill || spawner || program || state || !within_border(from) ||
                     from.y < -30'000'000 || from.y >= 30'000'000 || !loot->valid(true))) return false;
        if (!valid_dimension(static_cast<std::uint8_t>(level)) || (!fill && from != to) || !volume() ||
            (program && (spawner || !program->valid())) ||
            (spawner && (fill || spawner->extended() || !spawner->valid())) ||
            stores.empty() != return_only || stores.size() > max_destinations) return false;
        std::size_t left{max_targets}, bytes{StorageValue::max_bytes};
        for (const auto& store : stores) {
            if (!left || store.when > StoreWhen::unchanged ||
                (store.when == StoreWhen::always ? store.constant != 0 : store.success)) return false;
            if (const auto* block = std::get_if<StoreBlock>(&store.target)) {
                if (!block->valid()) return false;
                --left;
            } else if (const auto* path = std::get_if<StorePath>(&store.target)) {
                // The fill rule and current storage projections are
                // checked together before any placement can commit.
                if (!path->valid()) return false;
                if (path->edit) {
                    const auto size = path->edit->literal.bytes().size();
                    if (store.when == StoreWhen::always || store.constant || size > bytes) return false;
                    bytes -= size;
                }
                --left;
            } else {
                const auto* keys = std::get_if<std::vector<ScoreKey>>(&store.target);
                if (!keys || keys->empty() || keys->size() > left) return false;
                for (const auto& key : *keys) if (!key.valid()) return false;
                left -= keys->size();
            }
        }
        return true;
    }
    bool operator==(const StoredPlacement&) const = default;
};

} // namespace circuit::contracts
