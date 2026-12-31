// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_program.hpp"
#include <circuit/gameplay/loot_choices.hpp>

namespace circuit::server::rewards {

void expand_all(Draw& d, const Entry& e, std::vector<Draft>& out) {
    const auto visit = [&](const auto& self, const Entry& node) -> bool {
        d.spend();
        if (!pass(d, node.tests)) return false;
        using enum Entry::Kind;
        switch (node.kind) {
        case alternatives:
            return std::ranges::any_of(node.children, [&](const Entry& child) { return self(self, child); });
        case group:
            for (const auto& child : node.children) self(self, child);
            return true;
        case sequence:
            return std::ranges::all_of(node.children, [&](const Entry& child) { return self(self, child); });
        default: break;
        }
        static const Modifiers none;
        const Chain chain{node.methods, none, none, nullptr};
        if (node.nested) {
            node.nested->generate(d, out, 1, &chain);
            return true;
        }
        require(out.size() + node.items.size() <= 4096);
        for (auto id : node.items) {
            d.spend();
            out.push_back({ItemStack{id, 1}});
            chain.finish(d, out.back());
        }
        return true;
    };
    visit(visit, e);
}

void Table::generate(Draw& d, std::vector<Draft>& out, int depth, const Chain* outer) const {
    require(depth < 48);
    for (const auto& pool : pools) {
        d.spend();
        if (!pass(d, pool.tests)) continue;
        const auto base = pool.rolls(d, true);
        const auto bonus = pool.bonus ? pool.bonus(d, false) : 0.f;
        const auto rolls = base + std::floor(bonus * d.context.luck);
        require(rolls <= (d.context.block_drop ? 1024.f : 4096.f));
        gameplay::loot::Choices<Entry, Unavailable> choices;
        for (int i = 0; i < rolls; ++i) {
            d.spend();
            const auto* e = choices.pick(pool.entries, d.context.luck, d.random, [&](const Entry& entry) {
                d.spend();
                return pass(d, entry.tests);
            });
            if (!e) continue;
            // Apply enclosing methods immediately, before the next draw
            // in a nested table can advance the shared stream.
            Chain chain{e->methods, pool.methods, methods, outer};
            if (e->nested) e->nested->generate(d, out, depth + 1, &chain);
            else {
                require(out.size() + e->items.size() <= 4096);
                for (auto id : e->items) {
                    d.spend();
                    out.push_back({ItemStack{id, 1}});
                    chain.finish(d, out.back());
                }
            }
        }
    }
}

std::optional<std::vector<ItemStack>> Table::roll(const GameData& data, RewardRandom& rng,
                                                   const RewardContext& context) const {
    try {
        require(context.looting >= 0 && context.looting <= 255);
        require(std::isfinite(context.luck) && std::abs(context.luck) <= 1024);
        Draw d{data, rng, context};
        std::vector<Draft> drafts;
        generate(d, drafts, 0, nullptr);
        std::vector<ItemStack> result;
        std::size_t bytes{};
        for (auto& [stack, count] : drafts) {
            const int limit = gameplay::items::max_stack(stack);
            require(limit > 0 && gameplay::items::valid_damage(stack) &&
                    (!gameplay::items::max_damage(stack) || limit == 1));
            if (count <= 0 && !context.block_drop) continue;
            // A zero count still takes position draws on a block break.
            // A single filled box may already exceed the reward byte limit.
            do {
                bytes += stack.components.value_bytes();
                require(result.size() < 4096 && (bytes <= 2u << 20 ||
                        (context.block_drop && drafts.size() == 1 && result.empty() && count <= limit)));
                stack.count = static_cast<std::uint8_t>(std::clamp(count, 0, limit));
                result.push_back(stack);
                count -= stack.count;
            } while (count > 0);
        }
        rng = d.random;
        return result;
    } catch (const Unavailable&) {
        return {};
    }
}

} // namespace circuit::server::rewards
