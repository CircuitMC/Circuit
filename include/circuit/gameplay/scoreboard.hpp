// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/score.hpp>
#include <circuit/gameplay/shared_snapshot.hpp>
#include <array>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace circuit::gameplay {

enum class ScoreError : std::uint8_t {
    denied, syntax, invalid_name, invalid_text, duplicate_objective, unknown_objective, missing_score,
    invalid_slot, unchanged_slot, division_by_zero, capacity, invalid_image
};

using ScoreResult = std::expected<std::int32_t, ScoreError>;
using contracts::ScoreOperation;
struct ScoreRef {
    std::string_view holder;
    std::string_view objective;
};

// Dummy objectives only. Scores are stored even when zero or when the holder
// starts with '#'. Sidebar visibility is decided by the client.
class Scoreboard {
public:
    struct Objective {
        std::string display;
        bool hearts{};
        std::map<std::string, std::int32_t, std::less<>> scores{};
        bool operator==(const Objective&) const = default;
    };

    // Local budgets across all slots, including objectives without a display.
    static constexpr std::size_t max_objectives = 128;
    static constexpr std::size_t max_scores = 65536;
    static constexpr std::size_t max_name_bytes = contracts::max_score_name_bytes;
    static constexpr std::size_t max_display_bytes = contracts::max_score_display_bytes;
    static constexpr std::size_t slot_count = contracts::score_slot_count;

    // A complete, ordered image. Occupied table positions matter for future
    // joins and mutations. Definition indices start at zero and increase by
    // objective ID. Sparse vectors have strictly increasing keys.
    struct Image {
        struct Definition {
            std::string name, display;
            bool hearts{};
            bool operator==(const Definition&) const = default;
        };
        struct Row {
            std::uint32_t position{};
            std::string holder;
            std::vector<std::pair<std::uint8_t, std::int32_t>> scores;
            bool operator==(const Row&) const = default;
        };

        std::vector<Definition> objectives;
        std::vector<std::pair<std::uint8_t, std::uint8_t>> slots;
        std::uint32_t capacity{}; // zero when no scores exist
        std::vector<Row> holders;
        bool operator==(const Image&) const = default;
    };

    [[nodiscard]] Image image() const;
    [[nodiscard]] static std::expected<Scoreboard, ScoreError> restore(const Image&);
    [[nodiscard]] ScoreResult apply(const contracts::ScoreMutation&);

    [[nodiscard]] static bool valid_objective(std::string_view);
    [[nodiscard]] static bool valid_holder(std::string_view);
    [[nodiscard]] static bool valid_display(std::string_view);
    [[nodiscard]] const auto& objectives() const noexcept { return objectives_; }
    [[nodiscard]] const auto& slots() const noexcept { return slots_; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t holder_count() const noexcept { return holder_count_; }
    // One owned name per holder, in the order used by initial displays.
    [[nodiscard]] std::vector<std::string> holders() const;
    [[nodiscard]] ScoreResult get(ScoreRef ref) const;

    [[nodiscard]] ScoreResult create(std::string_view name, std::optional<std::string_view> display = {});
    [[nodiscard]] ScoreResult remove(std::string_view name);
    [[nodiscard]] ScoreResult rename(std::string_view name, std::string_view display);
    [[nodiscard]] ScoreResult render(std::string_view name, bool hearts);
    [[nodiscard]] ScoreResult display(std::size_t slot, std::optional<std::string_view> name);
    [[nodiscard]] ScoreResult set(ScoreRef ref, std::int32_t score);
    [[nodiscard]] ScoreResult add(ScoreRef ref, std::int32_t delta);
    // Valid references acquire records before arithmetic. Division by zero
    // retains new zero records but does not publish a score change.
    [[nodiscard]] ScoreResult operate(ScoreRef target, ScoreOperation op, ScoreRef source);
    [[nodiscard]] ScoreResult reset(std::string_view holder, std::optional<std::string_view> name = {});
    bool operator==(const Scoreboard&) const = default;

private:
    struct Holder {
        std::string name;
        std::uint32_t hash{};
        std::size_t records{};
        bool operator==(const Holder&) const = default;
    };
    static constexpr std::size_t initial_slots = 32;
    std::vector<Holder> holders_;
    std::size_t holder_count_{};

    [[nodiscard]] std::size_t find_holder(std::string_view, std::uint32_t hash) const;
    void resize_holders(std::size_t slots);
    void retain(std::string_view name);
    void release(std::string_view name);

    std::map<std::string, Objective, std::less<>> objectives_;
    std::array<std::string, slot_count> slots_{};
    std::size_t size_{};
};

using ScoreSnapshot = SharedSnapshot<Scoreboard::Image>;
} // namespace circuit::gameplay
