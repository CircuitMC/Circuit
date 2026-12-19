// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "../server/command_target.hpp"
#include <circuit/gameplay/rules.hpp>
#include <ranges>

namespace circuit::view {
using namespace contracts;
namespace input = server::intent;

namespace {
using namespace command_feedback;
struct AnimalCameraChoice {
    EntityView::Target target;
    Vec3 position;
    protocol::Uuid uuid;
    std::string_view type;
};

// Limit the search to a specific animal type and a deterministic nearest
// result. Parsing other entity filters as player conditions would be unsafe.
std::optional<std::string_view> animal_camera_type(std::string_view token) {
    if (!token.starts_with("@e[") || !token.ends_with(']')) return {};
    token = token.substr(3, token.size() - 4);
    std::string_view type;
    bool sorted{}, limited{};
    for (auto arg : std::views::split(token, ',')) {
        std::string_view value(arg.begin(), arg.end());
        if (value.starts_with("type=") && type.empty()) {
            type = value.substr(5);
            if (type.starts_with("minecraft:")) type.remove_prefix(10);
            if (type != "cow" && type != "sheep" && type != "chicken" && type != "pig") return {};
        } else if (value == "sort=nearest" && !sorted) sorted = true;
        else if (value == "limit=1" && !limited) limited = true;
        else return {};
    }
    if (!sorted || !limited || type.empty()) return {};
    return type;
}

std::optional<AnimalCameraChoice> nearest_animal(const EntityView& view, const runtime::Engine& engine,
                                                 const Sessions::Player& sender, std::string_view type) {
    std::optional<AnimalCameraChoice> result;
    double best{};
    for (const auto id : view.visible(sender.id)) {
        const auto e = engine.entity(sender.dimension, id);
        if (!e || !gameplay::animal_species(e->kind) || e->uuid == entity::Uuid{}) continue;
        const auto name = gameplay::entity_kind_name(e->kind);
        if (!name.starts_with("minecraft:") || name.substr(10) != type) continue;
        const auto x = e->position.x - sender.position.x;
        const auto y = e->position.y - sender.position.y;
        const auto z = e->position.z - sender.position.z;
        const auto distance = x * x + y * y + z * z;
        if (result && (distance > best || (distance == best && result->target.second < id))) continue;
        result = AnimalCameraChoice{{sender.dimension, id}, e->position, {e->uuid.high, e->uuid.low}, type};
        best = distance;
    }
    return result;
}

Tag animal_name(const AnimalCameraChoice& animal, bool modern) {
    const auto id = animal.uuid;
    auto uuid = Tag::int_array({static_cast<std::int32_t>(id.high >> 32), static_cast<std::int32_t>(id.high),
                                static_cast<std::int32_t>(id.low >> 32), static_cast<std::int32_t>(id.low)});
    const std::string type(animal.type);
    auto tag = Tag::compound();
    auto hover = Tag::compound();
    auto name = translated("entity.minecraft." + type);
    if (modern) {
        hover.set("name", std::move(name));
        hover.set("action", Tag::string("show_entity"));
        hover.set("id", Tag::string("minecraft:" + type));
        hover.set("uuid", std::move(uuid));
        tag.set("insertion", Tag::string(id.text()));
        tag.set("hover_event", std::move(hover));
    } else {
        auto contents = Tag::compound();
        contents.set("name", std::move(name));
        contents.set("id", std::move(uuid));
        contents.set("type", Tag::string("minecraft:" + type));
        hover.set("contents", std::move(contents));
        hover.set("action", Tag::string("show_entity"));
        tag.set("hoverEvent", std::move(hover));
        tag.set("insertion", Tag::string(id.text()));
    }
    tag.set("translate", Tag::string("entity.minecraft." + type));
    return tag;
}

Tag camera_message(std::string_view key, Tag target) {
    auto name = Tag::list(TagType::compound);
    name.push(std::move(target));
    auto tag = Tag::compound();
    tag.set("with", std::move(name));
    tag.set("translate", Tag::string(std::string(key)));
    return tag;
}
} // namespace

// A transfer does not grant visibility. A pending request can attach only
// after the destination column and the target's new number are known to
// the observer. The join generation is part of every connection ID.
void Sessions::arrive_camera(const Player& viewer, const Player& target, std::int32_t number, net::Outbox& out) {
    auto& client = clients_.at(viewer.id);
    const auto request = *client.pending_camera;
    client.pending_camera.reset();
    const auto& seen = clients_.at(target.id);
    if (client.transfer || client.camera || viewer.sneaking || viewer.profile.game_mode != 3 ||
        !find(request.sender) || request.dimension != viewer.dimension || target.dimension != viewer.dimension ||
        !camera_alive(viewer.id) || !camera_alive(target.id) || seen.transfer) return;
    client.camera = Client::Camera{target.id, true};
    out.send(viewer.id, wire_.set_camera(number));
    auto reply = camera_message("commands.spectate.success.started", display_name(target, bundle_.protocol == 772));
    out.send(request.sender, wire_.system_chat(reply));
}

bool Sessions::camera_alive(net::ConnId id) const {
    const auto& avatar = clients_.at(id).avatar;
    return avatar && avatar->previous && !avatar->previous->living.dead && !avatar->pending_death &&
           !avatar->respawning && !avatar->previous->awaiting_credits;
}

void Sessions::reset_camera(Player& viewer, net::Outbox& out) {
    auto& client = clients_.at(viewer.id);
    if (!client.camera) return;
    const bool command = client.camera->command;
    client.camera.reset();
    if (command) send_position(viewer, out);
    out.send(viewer.id, wire_.set_camera(viewer.number));
    if (!command) send_position(viewer, out);
}

void Sessions::spectate_command(Player& sender, std::string_view text, std::span<const std::string_view> args,
                                 const runtime::Engine& engine, net::Outbox& out) {
    if (!offline_roster(sender) || illegal_chat_text(text)) return;
    const bool modern = bundle_.protocol == 772;
    const auto fail = [&](Tag reason, std::optional<std::size_t> cursor = {}) {
        const auto error = diagnostic(text, {std::move(reason), cursor}, modern);
        out.send(sender.id, wire_.system_chat(error.message));
        if (error.context) out.send(sender.id, wire_.system_chat(*error.context));
    };
    const auto type = args.size() > 1 ? animal_camera_type(args[1]) : std::optional<std::string_view>{};
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto token = args[i];
        const auto offset = static_cast<std::size_t>(token.data() - text.data());
        if (i > 2) return fail(translated("command.unknown.argument"), offset);
        if (i == 1 && type) continue;
        if (!token.starts_with('@') || server::valid_player_selector(token, false)) continue;
        if (server::valid_player_selector(token, true))
            return fail(translated(i == 1 ? "argument.entity.toomany" : "argument.player.toomany"), 0);
        if (const auto error = server::player_selector_error(token))
            return fail(translated(std::string(error->reason)), offset + error->offset);
        return fail(translated("command.unknown.argument"), offset);
    }

    const auto animal = type ? nearest_animal(view_, engine, sender, *type) : std::nullopt;
    auto* target = args.size() > 1 && !type ? command_target(sender, args[1]) : nullptr;
    if (args.size() > 1 && !animal && (!target || !offline_roster(*target)))
        return fail(translated("argument.entity.notfound.entity"));
    auto* viewer = args.size() > 2 ? command_target(sender, args[2]) : &sender;
    if (!viewer || !offline_roster(*viewer)) return fail(translated("argument.entity.notfound.player"));
    if (target == viewer) return fail(translated("commands.spectate.self"));
    if (viewer->profile.game_mode != 3)
        return fail(camera_message("commands.spectate.not_spectator", display_name(*viewer, modern)));

    auto& client = clients_.at(viewer->id);
    if (args.size() == 1) client.pending_camera.reset();
    const auto movable = [&] {
        return !viewer->awaiting_position && client.teleport != INT32_MAX && !client.moving && !client.motion &&
               !client.correction && !client.awaiting_resume && !client.transfer && camera_alive(viewer->id);
    };
    std::optional<Client::Camera> camera;
    auto destination = viewer->position;
    auto number = viewer->number;
    if (target) {
        // The number on this connection must already identify this subject.
        const auto seen = client.others.find(target->id);
        const auto& subject = clients_.at(target->id);
        if (!camera_alive(target->id) || subject.transfer)
            return fail(translated("argument.entity.notfound.entity"));
        if (target->dimension != viewer->dimension) {
            if (!movable() || viewer->sneaking || bundle_.rules->id != portal_rules) return;
            teleport_level(*viewer, target->dimension, target->position, {}, engine);
            if (client.transfer)
                client.pending_camera = Client::PendingCamera{sender.id, target->id, target->dimension};
            return;
        }
        if (seen == client.others.end()) return fail(translated("argument.entity.notfound.entity"));
        camera = Client::Camera{target->id, true};
        destination = target->position;
        number = seen->second;
    } else if (animal) {
        const auto seen = view_.network_id(viewer->id, animal->target);
        if (!seen || view_.resolve(viewer->id, *seen) != animal->target)
            return fail(translated("argument.entity.notfound.entity"));
        number = *seen;
        camera = Client::Camera{Client::AnimalCamera{animal->target, animal->uuid, number}, true};
        destination = animal->position;
    }
    if (camera.has_value() != client.camera.has_value() || (camera && camera->subject != client.camera->subject)) {
        if (!movable()) return;
        if (destination != viewer->position) {
            const bool tickets = chunk_of(block_of(destination)) != chunk_of(block_of(viewer->position));
            if (!commands_.can_admit(tickets ? 5 : 1) || !relocate_camera(*viewer, destination)) return;
        }
        client.pending_camera.reset();
        client.camera = camera;
        // Commands send the viewer's position before switching the camera.
        send_position(*viewer, out);
        out.send(viewer->id, wire_.set_camera(number));
    }
    auto reply = camera ? camera_message("commands.spectate.success.started",
                                         animal ? animal_name(*animal, modern) : display_name(*target, modern))
                        : translated("commands.spectate.success.stopped");
    out.send(sender.id, wire_.system_chat(reply));
}

bool Sessions::spectator_action(Player& p, const server::Intent& intent, const runtime::Engine& engine,
                                net::Outbox& out) {
    auto& c = clients_.at(p.id);
    if (const auto* attack = std::get_if<input::Attack>(&intent)) {
        if (!p.awaiting_position)
            for (const auto& [id, number] : c.others) {
                if (number != attack->entity || players_.at(id).dimension != p.dimension ||
                    !relocate_camera(p, players_.at(id).position)) continue;
                c.pending_camera.reset();
                c.camera = Client::Camera{id};
                out.send(p.id, wire_.set_camera(number));
                send_position(p, out);
                break;
            }
    } else if (const auto* jump = std::get_if<input::TeleportToEntity>(&intent)) {
        const auto target = online_.find(jump->target);
        if (target != online_.end() && players_.at(target->second).dimension == p.dimension &&
            relocate_camera(p, players_.at(target->second).position)) {
            c.pending_camera.reset();
            if (c.camera) out.send(p.id, wire_.set_camera(p.number));
            c.camera.reset();
            send_position(p, out);
        }
    } else if (const auto* dig = std::get_if<input::Dig>(&intent)) {
        if (dig->status == 0) correct(engine, out, p.id, {dig->pos.x, dig->pos.y, dig->pos.z});
        if (dig->status >= 0 && dig->status <= 2) c.acknowledgements.push_back(dig->sequence);
    } else if (const auto* use = std::get_if<input::UseOn>(&intent)) {
        const BlockPos at{use->pos.x, use->pos.y, use->pos.z};
        const bool valid = use->face >= 0 && use->face < 6;
        const auto level = p.dimension;
        const auto b = engine.block(level, at);
        if (valid && !p.awaiting_position && b && view_.columns().watching(p.id, {level, chunk_of(at)}) &&
            gameplay::is_container(b->type()) && !b->is(gameplay::BlockType::chiseled_bookshelf)) {
            const auto above = engine.block(level, at.relative(Direction::up));
            if (!b->is(gameplay::BlockType::chest) || !above || !gameplay::conductor(*above)) open_window(p, at, engine, out);
        }
        correct(engine, out, p.id, at);
        if (valid) correct(engine, out, p.id, at.relative(static_cast<Direction>(use->face)));
        c.acknowledgements.push_back(use->sequence);
    } else if (const auto* use = std::get_if<input::Use>(&intent)) {
        c.acknowledgements.push_back(use->sequence);
    } else if (std::holds_alternative<input::CreativeSlot>(intent)) {
        c.resync = true;
    } else return c.camera && std::holds_alternative<input::Move>(intent);
    return true;
}

void Sessions::follow(const runtime::Engine& engine, net::Outbox& out) {
    for (auto& [id, c] : clients_) {
        if (!c.camera && !c.pending_camera) continue;
        auto& p = players_.at(id);
        if (c.pending_camera && !c.transfer) {
            // Do not retain a request when the target has left the landing
            // area or visibility was denied after the column was delivered.
            const auto& request = *c.pending_camera;
            const auto* target = find(request.subject);
            if (!target || !find(request.sender) || p.sneaking || request.dimension != p.dimension ||
                target->dimension != p.dimension || !camera_alive(id) || !camera_alive(target->id) ||
                chunk_of(block_of(p.position)) != chunk_of(block_of(target->position)) ||
                view_.columns().watching(id, {p.dimension, chunk_of(block_of(p.position))}))
                c.pending_camera.reset();
        }
        if (!c.camera) continue;
        if (!p.sneaking) {
            if (const auto* target = std::get_if<net::ConnId>(&c.camera->subject)) {
                const auto* other = find(*target);
                const auto inventory = other ? engine.player(other->key()) : std::nullopt;
                if (other && other->dimension == p.dimension && inventory && inventory->avatar &&
                    !inventory->avatar->living.dead && (!c.camera->command || c.others.contains(*target)) &&
                    relocate_camera(p, other->position)) {
                    if (c.camera->command) {
                        p.yaw = other->yaw;
                        p.pitch = other->pitch;
                    }
                    continue;
                }
            } else {
                const auto& observed = std::get<Client::AnimalCamera>(c.camera->subject);
                const auto& [level, entity] = observed.target;
                if (level == p.dimension && view_.resolve(id, observed.number) == observed.target) {
                    const auto animal = engine.entity(level, entity);
                    if (animal && protocol::Uuid{animal->uuid.high, animal->uuid.low} == observed.uuid &&
                        relocate_camera(p, animal->position)) continue;
                }
            }
        }
        reset_camera(p, out);
    }
}

} // namespace circuit::view
