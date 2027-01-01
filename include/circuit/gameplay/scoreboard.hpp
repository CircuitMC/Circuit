// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/score.hpp>
#include <circuit/entity/uuid.hpp>
#include <circuit/gameplay/shared_snapshot.hpp>
#include <array>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <set>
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

// Scores are stored even when zero or when the holder
// starts with '#'. Sidebar visibility is decided by the client.
class Scoreboard {
public:
    struct RowStyle {
        bool enabled{}; // Only an unlocked trigger can be consumed.
        std::optional<contracts::BossTitle> display{};
        contracts::ScoreFormat format{};
        contracts::PlayerKey profile{};
        bool operator==(const RowStyle&) const = default;
    };
    struct Settings {
        std::string criterion{"dummy"};
        contracts::BossTitle style{};
        bool automatic{};
        contracts::ScoreFormat format{};
        std::map<std::string, RowStyle, std::less<>> rows{};
        [[nodiscard]] bool extended() const noexcept {
            return criterion != "dummy" || style != contracts::BossTitle{} || automatic ||
                   format != contracts::ScoreFormat{} || !rows.empty();
        }
        bool operator==(const Settings&) const = default;
    };

    struct Objective {
        std::string display;
        bool hearts{};
        std::map<std::string, std::int32_t, std::less<>> scores{};
        Settings settings{};
        bool operator==(const Objective&) const = default;
    };

    // Local budgets across all slots, including objectives without a display.
    static constexpr std::size_t max_objectives = 128;
    static constexpr std::size_t max_scores = 65536;
    static constexpr std::size_t max_name_bytes = contracts::max_score_name_bytes;
    static constexpr std::size_t max_display_bytes = contracts::max_score_display_bytes;
    static constexpr std::size_t slot_count = contracts::score_slot_count;

    struct Team {
        contracts::BossTitle display{}, prefix{}, suffix{};
        std::uint8_t color{16}, visibility{}, deaths{}, collision{};
        bool friendly_fire{true}, see_invisible{true};
        std::set<std::string, std::less<>> members{};
        [[nodiscard]] bool valid() const noexcept;
        bool operator==(const Team&) const = default;
    };
    using Teams = std::map<std::string, Team, std::less<>>;
    [[nodiscard]] const Teams& teams() const noexcept { return teams_; }
    [[nodiscard]] std::size_t member_count() const noexcept { return membership_.size(); }
    [[nodiscard]] std::string_view membership(std::string_view holder) const noexcept;
    [[nodiscard]] const Team* team_for(std::string_view holder) const noexcept {
        const auto id = membership(holder);
        if (id.empty()) return nullptr;
        const auto it = teams_.find(id);
        return it == teams_.end() ? nullptr : &it->second;
    }
    [[nodiscard]] bool can_attack(std::string_view attacker, std::string_view victim) const noexcept {
        const auto* team = team_for(attacker);
        return !team || team->friendly_fire || !team->members.contains(victim);
    }
    [[nodiscard]] bool death_visible(std::string_view victim, std::string_view audience) const noexcept {
        const auto* team = team_for(victim);
        if (!team || !team->deaths) return true;
        if (team->deaths == 1 || victim == audience) return false;
        return team->members.contains(audience) == (team->deaths == 2);
    }

    // A complete, ordered image. Occupied table positions matter for future
    // joins and mutations. Definition indices start at zero and increase by
    // objective ID. Sparse vectors have strictly increasing keys.
    struct Image {
        struct Definition {
            std::string name, display;
            bool hearts{};
            Settings settings{};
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
        Teams teams{};
        [[nodiscard]] bool extended() const noexcept {
            return std::ranges::any_of(objectives, [](const Definition& def) { return def.settings.extended(); });
        }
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

    [[nodiscard]] ScoreResult create(std::string_view name, std::optional<std::string_view> display = {},
                                     std::string_view criterion = "dummy", const contracts::BossTitle& style = {});
    [[nodiscard]] ScoreResult control(const contracts::ScoreControl&);
    [[nodiscard]] bool writable(std::string_view name) const noexcept;
    [[nodiscard]] bool enabled(ScoreRef ref) const noexcept;
    [[nodiscard]] bool bind_display(ScoreRef ref, contracts::PlayerKey identity);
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
    // Entity destruction removes every objective for its canonical UUID.
    // A dormant or transferred entity still owns its scores.
    [[nodiscard]] bool forget_entity(entity::Uuid uuid);
    bool operator==(const Scoreboard&) const = default;

private:
    Teams teams_;
    std::map<std::string, std::string, std::less<>> membership_;
    bool leave_team(std::string_view);
    bool restore_teams(const Teams&);
    ScoreResult change_team(const contracts::TeamWrite&);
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
