// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "../server/command_target.hpp"
#include "../server/server_data.hpp"
#include <circuit/protocol/nbt_list.hpp>
#include <algorithm>

namespace circuit::view {
using namespace command_feedback;

void Sessions::advancement_command(const Player& p, std::string_view text, const std::vector<std::string_view>& words,
                                   net::Outbox& out, std::int32_t* preview) {
    if (permission(p) < 2 || !has_book() || !current_roster(p) || illegal_chat_text(text)) return;
    const auto& book = *config_.data->recipe_book;
    if (!book.journal) return;
    const bool modern = bundle_.protocol == 772;
    const auto fail = [&](CommandError error) {
        if (preview) return;
        const auto reply = diagnostic(text, error, modern);
        out.send(p.id, wire_.system_chat(reply.message));
        if (reply.context) out.send(p.id, wire_.system_chat(*reply.context));
    };
    const auto wrong = [&](std::size_t index) {
        if (index >= words.size()) return fail({translated("command.unknown.command"), text.size()});
        fail({translated("command.unknown.argument"), static_cast<std::size_t>(words[index].data() - text.data())});
    };
    if (words.size() < 2 || (words[1] != "grant" && words[1] != "revoke")) return wrong(1);
    if (words.size() < 4) return wrong(words.size());
    const bool grant = words[1] == "grant";
    const auto how = words[3];
    const bool everything = how == "everything";
    if (!everything && how != "only" && how != "through" && how != "from" && how != "until") return wrong(3);
    if (!everything && words.size() < 5) return wrong(4);
    const std::size_t limit = everything ? 4 : how == "only" ? 6 : 5;
    if (words.size() > limit) return wrong(limit);

    const auto selected = this->audience(p, words[2]);
    if (selected.empty()) return fail({translated("argument.entity.notfound.player")});
    std::size_t root{};
    std::optional<std::size_t> criterion;
    if (!everything) {
        auto key = words[4];
        if (!protocol::valid_identifier(key)) return fail({translated("argument.id.invalid"), words[4].data() - text.data()});
        if (key.starts_with(':')) key.remove_prefix(1);
        const auto id = (key.contains(':') ? "" : "minecraft:") + std::string(key);
        const auto it = book.advancement_ids.find(id);
        if (it == book.advancement_ids.end()) return fail({translated("advancement.advancementNotFound", strings({id}))});
        root = it->second;
        if (words.size() == 6) {
            const auto& entry = book.advancements[root];
            const auto k = std::ranges::find(entry.criteria, words[5], &server::BookCriterion::name);
            if (k == entry.criteria.end()) {
                auto args = protocol::nbt::list_elements({advancement_name(entry), Tag::string(std::string(words[5]))});
                return fail({translated("commands.advancement.criterionNotFound", std::move(args))});
            }
            criterion = static_cast<std::size_t>(k - entry.criteria.begin());
        }
    }
    const auto ids = server::advancement_group(book, how, root);
    struct Change {
        const Player* player;
        server::PlayerBook book;
        server::Unlocks recipes;
    };
    std::vector<Change> changes;
    const Player* first{};
    std::size_t admissions{};
    std::int32_t altered{};
    // Plan each target before the first visible change. A partial
    // multi-player grant cannot be rolled back once packets are sent.
    for (const auto key : selected) {
        const auto& target = players_.at(online_.at({key.hi, key.lo}));
        if (!current_roster(target)) return fail({translated("argument.entity.notfound.player")});
        if (!first) first = &target;
        auto next = books_.at(target.profile.uuid);
        server::Unlocks recipes;
        bool changed = false;
        for (auto i : ids)
            if (server::change_advancement(book, next, grant, i, criterion, recipes)) changed = true, ++altered;
        if (!changed) continue;
        ++admissions;
        for (auto a : next.earned) {
            const auto& award = book.advancements[a];
            if (award.experience > 0) ++admissions;
            if (!award.loot.empty()) ++admissions;
        }
        if (!commands_.can_admit(admissions) || !server::save_book(book, next))
            return fail({Tag::string("Cannot queue all advancement changes.")});
        changes.push_back({&target, std::move(next), std::move(recipes)});
    }
    if (preview) { *preview = altered; return; }
    for (auto& change : changes) {
        books_.at(change.player->profile.uuid) = std::move(change.book);
        unlocks(*change.player, change.recipes, out, !(grant && everything));
    }
    if (!changes.empty() && !gameplay::game_rule_value(bundle_, game_rules_, "sendCommandFeedback")) return;
    const bool single = ids.size() == 1;
    const bool one = selected.size() == 1;
    const auto result = "commands.advancement." + std::string(words[1]) +
        (criterion ? ".criterion" : single ? ".one" : ".many") + (one ? ".to.one." : ".to.many.") +
        (changes.empty() ? "failure" : "success");
    std::vector<Tag> arguments;
    if (criterion) arguments.push_back(Tag::string(std::string(words[5])));
    if (single) arguments.push_back(advancement_name(book.advancements[ids.front()]));
    else arguments.push_back(Tag::int_(static_cast<std::int32_t>(ids.size())));
    if (one) arguments.push_back(display_name(*first, modern));
    else arguments.push_back(Tag::int_(static_cast<std::int32_t>(selected.size())));
    auto with = !modern && !single && !one ?
        Tag::int_array({static_cast<std::int32_t>(ids.size()), static_cast<std::int32_t>(selected.size())}) :
        protocol::nbt::list_elements(std::move(arguments));
    auto message = translated(result, std::move(with));
    if (changes.empty()) return fail({std::move(message)});
    out.send(p.id, wire_.system_chat(message));
}

} // namespace circuit::view
