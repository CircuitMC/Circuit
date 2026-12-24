// SPDX-License-Identifier: AGPL-3.0-only
#include "bundle.hpp"
#include "internal.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <algorithm>
#include <array>
#include <numeric>

namespace circuit::gameplay::detail::bundle {
namespace {

// One unit of capacity holds a full stack. All legal denominators are
// between 1 and 99, whose least common multiple needs 136 bits. Use that
// scale for exact comparisons even with several custom stack limits.
struct Space {
    std::array<std::uint32_t, 5> words{}; // most significant word first
    auto operator<=>(const Space&) const = default;

    constexpr unsigned divide(unsigned n) {
        std::uint64_t rest = 0;
        for (auto& word : words) {
            rest = (rest << 32) | word;
            word = static_cast<std::uint32_t>(rest / n);
            rest %= n;
        }
        return static_cast<unsigned>(rest);
    }
    constexpr void add(const Space& cost, unsigned count) {
        std::uint64_t carry = 0;
        for (auto i = words.size(); i-- > 0;) {
            carry += words[i] + std::uint64_t{cost.words[i]} * count;
            words[i] = static_cast<std::uint32_t>(carry);
            carry >>= 32;
        }
    }
};

constexpr auto portions = [] {
    static_assert(contracts::max_stack_size == 99);
    std::array<Space, contracts::max_stack_size + 1> table{};
    Space whole;
    whole.words.back() = 1;
    for (unsigned d = 2; d < table.size(); ++d) {
        const auto remainder = Space(whole).divide(d);
        whole.add(Space(whole), d / std::gcd(d, remainder) - 1);
    }
    for (unsigned d = 1; d < table.size(); ++d) {
        table[d] = whole;
        table[d].divide(d);
    }
    return table;
}();

// Each nested bag costs 1/16 in addition to everything inside. Descend
// only through actual contents. A disabled bag weighs like a regular item.
std::optional<Space> weight(const GameData& data, const ItemStack& stack, unsigned depth = 0) {
    const auto limit = items::max_stack(stack);
    if (depth > 16 || !limit || limit >= portions.size()) return {};
    const auto& patch = stack.components;
    bool nested = gameplay::bundles::enabled(stack);
    for (const auto& entry : patch.added()) {
        if (entry.type == (patch.protocol() == 769 ? 40 : 41)) nested = true;
        if (entry.type == (patch.protocol() == 769 ? 64 : 68) && !entry.value.empty() && entry.value.front() != std::byte{})
            return portions[1];
    }
    if (!nested) return portions[limit];
    const auto stored = data.bundle_of(patch);
    if (!stored) return {};
    auto total = portions[16];
    for (const auto& child : *stored) {
        const auto item = weight(data, child, depth + 1);
        if (!item || child.empty()) return {};
        total.add(*item, child.count);
        if (total > portions[1]) return total;
    }
    return total;
}

unsigned fitting(const GameData& data, const std::vector<ItemStack>& contents, const ItemStack& other) {
    if (is_shulker_box_item(other.item)) return 0;
    auto cost = weight(data, other);
    if (!cost || *cost > portions[1]) return 0;
    Space used;
    for (const auto& stack : contents) {
        const auto part = weight(data, stack);
        if (!part || *part > portions[1]) return 0;
        used.add(*part, stack.count);
        if (used >= portions[1]) return 0;
    }
    unsigned count = 0;
    for (; count < other.count; ++count) {
        used.add(*cost, 1);
        if (used > portions[1]) break;
    }
    return count;
}

} // namespace

std::optional<Change> edit(RuleContext& ctx, const ItemStack& bag, const ItemStack& other, std::int32_t index) {
    const auto* data = ctx.data();
    if (!data || !data->bundle_of || !data->with_bundle || !gameplay::bundles::enabled(bag) || bag.count != 1) return {};
    auto contents = data->bundle_of(bag.components);
    if (!contents) return {};
    Change result{bag, other, BundleUse::extract};
    if (other.empty()) {
        const auto selected = index == -1 ? 0u : static_cast<unsigned>(index);
        if (selected >= contents->size()) return {};
        result.other = (*contents)[selected];
        contents->erase(contents->begin() + selected);
    } else {
        const auto n = fitting(*data, *contents, other);
        if (!n) return Change{bag, other, BundleUse::failed};
        auto entry = other;
        entry.count = static_cast<std::uint8_t>(n);
        const auto same = std::ranges::find_if(*contents, [&](const ItemStack& s) { return s.same_kind(other); });
        if (same != contents->end() && items::max_stack(other) > 1) {
            if (same->count + n > items::max_stack(other)) return {};
            entry.count = static_cast<std::uint8_t>(same->count + n);
            contents->erase(same);
        }
        contents->insert(contents->begin(), entry);
        result.other.count = static_cast<std::uint8_t>(other.count - n);
        if (!result.other.count) result.other = {};
        result.action = BundleUse::insert;
    }
    auto updated = data->with_bundle(bag.components, *contents);
    if (!updated) return {};
    result.bag.components = std::move(*updated);
    return result;
}

void feedback(RuleContext& ctx, contracts::PlayerKey who, BundleUse action) {
    const auto present = ctx.presence_of(who);
    if (present) ctx.record(TraceKind::bundle_use, contracts::block_of(present->position), who.hi, who.lo,
                            static_cast<unsigned>(action));
}

contracts::Result<std::function<void()>> drop(RuleContext& ctx, const contracts::DropItem& c, const PlayerInventory& inv) {
    const auto pose = ctx.presence_of(c.player);
    if (!inv.avatar || !pose || pose->spectator || !ctx.final_ids() || !ctx.can_spawn_linked(1))
        return std::unexpected(contracts::ErrorCode::not_usable);
    const auto& a = *inv.avatar;
    if (a.game_mode > 2 || a.living.dead || a.living.health <= 0 || a.sleeping_at || a.awaiting_credits ||
        a.dimension != ctx.dimension() || a.position != pose->position || a.held > 8 || a.held != pose->held ||
        (c.slot != contracts::offhand_slot && c.slot != contracts::hotbar_first + a.held))
        return std::unexpected(contracts::ErrorCode::not_usable);
    auto change = edit(ctx, inv.slots[c.slot], {}, c.bundle_index);
    if (!change) return std::unexpected(contracts::ErrorCode::not_usable);
    return [&ctx, c, result = std::move(*change)] {
        auto& player = ctx.player(c.player);
        player.slots[c.slot] = result.bag;
        feedback(ctx, c.player, BundleUse::drop);
        spawn_dropped(ctx, contracts::block_of(c.position), c.position, c.velocity, result.other, 40, c.player);
        record_slot(ctx, player, c.slot);
    };
}

} // namespace circuit::gameplay::detail::bundle

namespace circuit::gameplay::bundles {

std::vector<contracts::ItemStack> filled(const GameData& data, std::span<const contracts::ItemStack> stacks) {
    std::vector<contracts::ItemStack> contents;
    for (auto entry : stacks) {
        const auto n = entry.empty() ? 0 : detail::bundle::fitting(data, contents, entry);
        if (!n) continue;
        const auto same = std::ranges::find_if(contents, [&](const auto& s) { return s.same_kind(entry); });
        entry.count = static_cast<std::uint8_t>(n);
        if (same != contents.end() && items::max_stack(entry) > 1) {
            entry.count = static_cast<std::uint8_t>(same->count + n);
            contents.erase(same);
        }
        contents.insert(contents.begin(), entry);
    }
    return contents;
}

} // namespace circuit::gameplay::bundles
