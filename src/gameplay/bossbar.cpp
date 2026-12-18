// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/bossbar.hpp>

namespace circuit::gameplay {

bool BossBar::valid() const noexcept {
    return name.valid() && value >= 0 && maximum > 0 && color <= contracts::BossColor::white &&
           overlay <= contracts::BossOverlay::notched_20 && contracts::valid_boss_players(players);
}

const BossBar* BossBars::find(std::string_view id) const {
    const auto it = entries_.find(id);
    return it == entries_.end() ? nullptr : &it->second;
}

BossResult BossBars::apply(const contracts::BossMutation& command) {
    using Write = contracts::BossMutation;
    if (!command.valid()) return std::unexpected(BossError::invalid_command);
    const auto it = entries_.find(command.id);
    if (const auto* create = std::get_if<Write::Create>(&command.write)) {
        if (it != entries_.end()) return std::unexpected(BossError::duplicate);
        if (entries_.size() >= max_bars) return std::unexpected(BossError::capacity);
        entries_.emplace(command.id, BossBar{create->name});
        return {};
    }
    if (it == entries_.end()) return std::unexpected(BossError::missing);
    auto& bar = it->second;
    if (std::holds_alternative<Write::Remove>(command.write)) {
        memberships_ -= bar.players.size();
        entries_.erase(it);
        return {};
    }
    if (const auto* members = std::get_if<Write::Players>(&command.write)) {
        const auto rest = memberships_ - bar.players.size();
        if (members->members.size() > max_memberships - rest) return std::unexpected(BossError::capacity);
        if (bar.players == members->members) return std::unexpected(BossError::unchanged);
        bar.players = members->members;
        memberships_ = rest + bar.players.size();
        return {};
    }
    const auto set = []<class T>(T& field, const T& value) -> BossResult {
        if (field == value) return std::unexpected(BossError::unchanged);
        // Build a full replacement before touching a multi-field title.
        field = T(value);
        return {};
    };
    if (const auto* name = std::get_if<Write::Rename>(&command.write)) return set(bar.name, name->name);
    if (const auto* value = std::get_if<Write::Value>(&command.write)) return set(bar.value, value->amount);
    if (const auto* max = std::get_if<Write::Maximum>(&command.write)) return set(bar.maximum, max->amount);
    if (const auto* color = std::get_if<Write::Color>(&command.write)) return set(bar.color, color->color);
    if (const auto* style = std::get_if<Write::Overlay>(&command.write)) return set(bar.overlay, style->overlay);
    return set(bar.visible, std::get<Write::Visible>(command.write).visible);
}

BossBars::Image BossBars::image() const {
    Image result;
    result.entries.assign(entries_.begin(), entries_.end());
    return result;
}

BossResult BossBars::restore(const Image& image) {
    if (image.entries.size() > max_bars) return std::unexpected(BossError::capacity);
    std::string_view previous;
    std::size_t count{};
    for (const auto& [id, bar] : image.entries) {
        if (!contracts::valid_boss_id(id) || id <= previous || !bar.valid()) return std::unexpected(BossError::invalid_image);
        if (bar.players.size() > max_memberships - count) return std::unexpected(BossError::capacity);
        count += bar.players.size();
        previous = id;
    }
    decltype(entries_) replacement(image.entries.begin(), image.entries.end());
    entries_.swap(replacement);
    memberships_ = count;
    return {};
}

} // namespace circuit::gameplay
