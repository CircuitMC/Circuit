// SPDX-License-Identifier: AGPL-3.0-only
#include "waypoint_targets.hpp"
#include "command_feedback.hpp"
#include "../server/entity_target.hpp"
#include <circuit/contracts/uuid_text.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <format>

namespace circuit::view::waypoint_edit {
using namespace command_feedback;
using namespace contracts;
namespace {
Tag wrap(Tag tag) {
    auto value = Tag::compound();
    value.set("", std::move(tag));
    return value;
}

void pending(Subject& s, const CommandQueue& queue) {
    (void)queue.all_pending([&](auto, const CommandBody& body, DimensionId level) {
        if (const auto* edit = contracts::get_if<WaypointChange>(&body);
            edit && s.level == level && edit->player == s.player && edit->entity == s.actor)
            edit->apply(s.settings);
        return true;
    });
}

std::optional<Subject> player(const runtime::Engine& engine, const server::CommandPlayer& p, const CommandQueue& queue) {
    const auto inventory = engine.player(p.key);
    if (!inventory || !inventory->avatar || inventory->avatar->living.dead || inventory->avatar->awaiting_credits) return {};
    const auto& body = *inventory->avatar;
    Subject subject{p.key, {}, body.dimension, body.position, body.locator.read(), std::string(p.name),
                    wrap(Tag::string(std::string(p.name)))};
    subject.concealed = concealed(*inventory);
    pending(subject, queue);
    return subject;
}

Subject entity_subject(const gameplay::Entity& e, DimensionId level, const CommandQueue& queue) {
    auto type = server::command_entity_type(e, 772);
    if (type.starts_with("minecraft:")) type.remove_prefix(10);
    Subject subject{{}, e.id, level, e.position, e.locator.read(), uuid_text(e.uuid.high, e.uuid.low),
                    translated("entity.minecraft." + std::string(type))};
    const auto hide = gameplay::effects::id("invisibility");
    subject.concealed = std::ranges::any_of(e.animal_effects(), [&](const auto& effect) { return effect.id == hide; });
    pending(subject, queue);
    return subject;
}

Tag entry(const Subject& subject, const gameplay::Scoreboard* scores) {
    const auto point = block_of(subject.position);
    const auto level = dimension_name(subject.level);
    auto click = Tag::compound(), hover = Tag::compound();
    click.set("action", Tag::string("suggest_command"));
    click.set("command", Tag::string(std::format("/execute in {} run tp @s {} {} {}", level, point.x, point.y, point.z)));
    hover.set("action", Tag::string("show_text"));
    hover.set("value", translated("chat.coordinates.tooltip"));
    auto value = Tag::compound();
    value.set("click_event", std::move(click));
    const auto icon = styled(subject.settings, subject.holder, scores);
    value.set("color", Tag::string(std::format("#{:06X}", icon.color.value_or(0xffffff) & 0xffffff)));
    value.set("insertion", Tag::string(subject.holder));
    if (subject.actor.value) value.set("translate", *subject.name.find("translate"));
    else value.set("text", Tag::string(subject.holder));
    value.set("hover_event", std::move(hover));
    return value;
}
} // namespace

bool concealed(const gameplay::PlayerInventory& inventory) {
    using namespace gameplay;
    const auto& body = *inventory.avatar;
    // Each of these items multiplies the transmit range by zero in the
    // head slot (tests/fixtures/items/attributes-1.21.8.tsv).
    constexpr std::uint16_t covers[]{
        items::carved_pumpkin, items::creeper_head, items::dragon_head, items::piglin_head,
        items::player_head, items::skeleton_skull, items::wither_skeleton_skull, items::zombie_head};
    const auto head = equipment::inventory_slot(equipment::Slot::head, body.held);
    static const auto invisibility = effects::id("invisibility").value();
    return std::ranges::contains(covers, inventory.slots[head].item) ||
           living::amplifier(body.living, invisibility).has_value();
}

LocatorIcon styled(const LocatorSettings& settings, std::string_view holder, const gameplay::Scoreboard* scores) {
    auto icon = settings.icon;
    if (scores && !icon.color)
        if (const auto* team = scores->team_for(holder)) icon.color = team_color(team->color);
    return icon;
}

double Subject::range(bool receive, bool base) const {
    if (receive) return base ? settings.receive.value_or(LocatorSettings::limit) : settings.receiving();
    if (base) return settings.transmit.value_or(actor.value ? 0. : LocatorSettings::limit);
    return concealed ? 0. : settings.sending(!actor.value);
}

std::expected<Subject, CommandError> resolve(const runtime::Engine& engine, std::string_view token,
    std::span<const server::CommandPlayer> players, const server::CommandPlayer& sender,
    const gameplay::Scoreboard* scores, const CommandQueue& queue) {
    const auto missing = [] { return std::unexpected(CommandError{translated("argument.entity.notfound.entity")}); };
    const auto many = [] { return std::unexpected(CommandError{translated("argument.entity.toomany")}); };
    const auto from_player = [&](const server::CommandPlayer& p) -> std::expected<Subject, CommandError> {
        auto result = player(engine, p, queue);
        if (!result) return missing();
        return std::move(*result);
    };
    if (auto uuid = server::command_uuid(token))
        for (const auto& p : players)
            if (p.key == PlayerKey{uuid->high, uuid->low}) return from_player(p);
    if (server::valid_player_selector(token, true) || (!token.starts_with('@') && !server::command_uuid(token))) {
        if (token.starts_with('@') && !server::valid_player_selector(token, false)) return many();
        const auto found = server::select_command_player(token, sender.key, players, scores);
        if (!found) return missing();
        for (const auto& p : players) if (p.key == *found) return from_player(p);
        return missing();
    }
    const auto* tables = protocol::ContentTables::for_protocol(772);
    std::size_t budget = 1u << 20;
    server::ActorSelection context{{}, scores, &budget};
    const auto match = server::match_entity_targets(token, *tables, &engine, sender.dimension,
                                                     sender.position, false, &context);
    if (!match && match.error() == server::EntityTargetError::too_many) return many();
    if (!match || match->empty()) return missing();
    const auto& ref = match->front();
    const auto target = engine.entity(ref.dimension, ref.id);
    if (!target || target->uuid != ref.uuid) return missing();
    if (!target->waypoint_source()) return std::unexpected(CommandError{translated("argument.waypoint.invalid")});
    return entity_subject(*target, ref.dimension, queue);
}

Tag directory(const runtime::Engine& engine, DimensionId level, std::span<const server::CommandPlayer> roster,
              const gameplay::Scoreboard* scores, const CommandQueue& queue) {
    std::vector<Subject> active;
    for (const auto& p : roster) {
        if (p.dimension != level) continue;
        auto subject = player(engine, p, queue);
        if (subject && subject->range(false, false) > 0) active.push_back(std::move(*subject));
    }
    const auto online = active.size();
    (void)engine.visit_loaded_entities(level, [&](const gameplay::Entity& e) {
        if (!e.waypoint_source() || (!e.locator.read().transmit && !queue.size())) return;
        auto subject = entity_subject(e, level, queue);
        if (subject.range(false, false) > 0) active.push_back(std::move(subject));
    });
    const std::string dimension(dimension_name(level));
    if (active.empty()) return translated("commands.waypoint.list.empty", strings({dimension}));
    std::ranges::sort(active.begin() + online, active.end(), {}, &Subject::actor);
    auto list = Tag::list(TagType::compound);
    for (const auto& subject : active) {
        if (!list.items().empty()) list.push(protocol::nbt::colored_text(", ", "gray"));
        list.push(entry(subject, scores));
    }
    auto names = Tag::compound();
    names.set("extra", std::move(list));
    names.set("text", Tag::string(""));
    auto args = Tag::list(TagType::compound);
    args.push(wrap(Tag::int_(static_cast<std::int32_t>(active.size()))));
    args.push(wrap(Tag::string(dimension)));
    args.push(std::move(names));
    return translated("commands.waypoint.list.success", std::move(args));
}
} // namespace circuit::view::waypoint_edit
