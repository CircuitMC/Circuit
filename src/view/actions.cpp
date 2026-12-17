// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
using net::ConnId;
namespace input = server::intent;
namespace {
constexpr auto level = DimensionId::overworld;

BlockPos block(protocol::WirePosition p) { return {p.x, p.y, p.z}; }
Vec3 eye(const Sessions::Player& p) { return {p.position.x, p.position.y + (p.sneaking ? 1.27 : 1.62), p.position.z}; }
double reach(const Sessions::Player& p) { return p.profile.game_mode == 1 ? 6.0 : 5.5; }

bool reachable(const Sessions::Player& p, BlockPos at) {
    const auto axis = [](double x, double lo) { return x - std::clamp(x, lo, lo + 1.0); };
    const auto e = eye(p);
    const auto x = axis(e.x, at.x), y = axis(e.y, at.y), z = axis(e.z, at.z);
    return x * x + y * y + z * z <= reach(p) * reach(p);
}

bool wears_on_use(std::uint16_t item) {
    return item == gameplay::items::shears || item == gameplay::items::flint_and_steel;
}

Direction horizontal(float yaw) {
    constexpr Direction facing[]{Direction::south, Direction::west, Direction::north, Direction::east};
    return facing[static_cast<int>(std::floor(yaw / 90.0 + 0.5)) & 3];
}
} // namespace

void Sessions::relocate(ConnId id, Vec3 previous, std::optional<Vec3> next) {
    const auto old = chunk_of(block_of(previous));
    if (next && chunk_of(block_of(*next)) == old) return;
    auto it = cameras_.find(old);
    it->second.erase(id);
    if (it->second.empty()) cameras_.erase(it);
    if (next) cameras_[chunk_of(block_of(*next))].insert(id);
}

std::vector<ConnId> Sessions::nearby(Vec3 center, double distance) const {
    std::vector<ConnId> result;
    const auto origin = chunk_of(block_of({center.x, 0, center.z}));
    const int radius = static_cast<int>(std::ceil(distance / 16.0));
    for (int x = origin.x - radius; x <= origin.x + radius; ++x) {
        auto it = cameras_.lower_bound({x, origin.z - radius});
        for (; it != cameras_.end() && it->first.x == x && it->first.z <= origin.z + radius; ++it) {
            for (auto id : it->second) {
                const auto pos = players_.at(id).position;
                const double dx = pos.x - center.x, dy = pos.y - center.y, dz = pos.z - center.z;
                if (dx * dx + dy * dy + dz * dz < distance * distance) result.push_back(id);
            }
        }
    }
    return result;
}

const ItemStack& Sessions::Client::tool(std::uint8_t slot) const {
    if (!pending_hands) return items[slot];
    const auto& known = pending_hands->slots[slot];
    if (known) return *known;
    // An unresolved replacement must not inherit the old tool's effects.
    static const ItemStack empty{};
    return empty;
}

Sessions::Client::Hands& Sessions::Client::hands(std::uint64_t admission) {
    if (!pending_hands) {
        pending_hands = std::make_unique<Hands>();
        std::copy(items.begin(), items.end(), pending_hands->slots.begin());
        pending_hands->cursor = cursor;
        pending_hands->dragging = dragging;
    }
    pending_hands->through = admission;
    return *pending_hands;
}

Sessions::Client::Hands& Sessions::Client::menu_hands(std::uint64_t admission) {
    auto& projected = hands(admission);
    if (!pending_wear.through) return projected;
    for (std::size_t i = 0; i < pending_wear.attempts.size(); ++i) {
        const auto attempts = pending_wear.attempts[i];
        auto& slot = projected.slots[hotbar_first + i];
        if (!attempts || !slot) continue;
        const auto* info = gameplay::items::info(slot->item);
        if (!info || slot->damage + attempts >= info->max_damage) slot.reset();
        else slot->damage += attempts;
    }
    pending_wear = {};
    return projected;
}

bool Sessions::spare_tool(const Player& p, std::uint8_t slot, bool block_use) const {
    if (!config_.tool_seed || p.profile.game_mode != 0) return false;
    const auto& held = clients_.at(p.id).tool(slot);
    if (held.empty() || held.components.empty()) return false;
    if (block_use && !wears_on_use(held.item)) return false;
    const auto* info = gameplay::items::info(held.item);
    if (!info || !info->max_damage) return false;

    // Each action may cost one point. Only the outcome crosses into the
    // command log. Derive a separate stream so no other draws are shifted.
    const auto& game = *config_.data->game;
    const auto key = p.key();
    auto random = gameplay::Rng::derive({*config_.tool_seed, key.hi, key.lo, commands_.next_admission()});
    for (const auto& [id, level] : game.enchantments_of(held.components, false)) {
        const auto it = game.enchantment_effects.find(id);
        if (level <= 0 || it == game.enchantment_effects.end()) continue;
        for (const auto& effect : it->second.item_damage) {
            if (effect.requirement && !effect.requirement->matches(info->name)) continue;
            const float draw = static_cast<float>(random.next() >> 40) * 0x1p-24f;
            if (draw < effect.chance.at(level)) return true;
        }
    }
    return false;
}

void Sessions::admit(CommandBody body, Action&& action) {
    const auto* click = std::get_if<ContainerClick>(&body);
    const bool creative = click && click->creative;
    const bool closing = std::holds_alternative<CloseContainer>(body);
    const bool recipe = std::holds_alternative<PlaceRecipe>(body);
    const bool menu = config_.tool_seed && (click || closing || recipe || std::holds_alternative<ContainerButton>(body));
    const auto* digging = std::get_if<PlayerBreak>(&body);
    const auto* using_item = std::get_if<PlayerUse>(&body);
    const bool block_use = using_item && using_item->survival && !using_item->spared;
    std::uint8_t worn{};
    if (block_use) worn = using_item->slot;
    else if (digging && digging->survival && !digging->spared) worn = digging->slot;
    const auto admission = commands_.admit(std::move(body), level);
    if (!admission) throw std::overflow_error("play command admission failed");
    if (menu) {
        auto& projected = clients_.at(action.id).menu_hands(*admission);
        if (action.click) projected.click(*action.click, creative);
        else {
            projected.returned(recipe);
            if (closing) {
                projected.dragging = false;
                projected.cursor = ItemStack{};
            }
        }
    } else if (config_.tool_seed && worn) {
        auto& client = clients_.at(action.id);
        const auto& tool = client.tool(worn);
        const auto* info = gameplay::items::info(tool.item);
        if (info && info->max_damage && (!block_use || wears_on_use(tool.item))) {
            auto& attempts = client.pending_wear.attempts[worn - hotbar_first];
            if (attempts < info->max_damage) ++attempts;
            client.pending_wear.through = *admission;
        }
    }
    actions_.emplace(*admission, std::move(action));
}

std::uint64_t Sessions::process(net::Inbox& inbox, net::Outbox& out, const runtime::Engine& engine,
                                const Dispatch& fallback, Clock::time_point now) {
    const auto cutoff = consume(inbox, out, [&](std::uint64_t arrival, const Player& p, const server::Intent& intent) {
        handle(arrival, players_.at(p.id), intent, out, engine, fallback);
    }, now, &engine);
    for (auto& [_, c] : clients_) {
        if (c.initialized) continue;
        c.initialized = true;
        c.resync = true;
        c.experience = avatars();
    }
    clock_sync(engine, out);
    return cutoff;
}

float Sessions::dig_progress(const Player& p, BlockPos at, const runtime::Engine& engine) const {
    bool ground = true, submerged = false;
    const auto* data = config_.data ? config_.data->game.get() : nullptr;
    const auto& client = clients_.at(p.id);
    const auto slot = static_cast<std::uint8_t>(hotbar_first + p.held);
    const auto& tool = client.tool(slot);
    gameplay::DigEffects effects;
    if (avatars()) {
        auto current = engine.player(p.key());
        if (!current || !current->avatar || current->avatar->living.dead) return 0;
        ground = current->avatar->on_ground;
        current->avatar->held = p.held;
        if (client.pending_hands) {
            // Only the local snapshot changes. Mining attributes and wear
            // must see the same tools, including a swap before publication.
            current->slots[slot] = tool;
            current->slots[offhand_slot] = client.tool(offhand_slot);
        }
        effects = gameplay::player::dig_effects(*current, data);
        auto point = eye(p);
        point.y -= 1.0 / 9.0;
        const auto cell = block_of(point);
        const auto height = gameplay::fluid_height(engine.block(level, cell).value_or(gameplay::blocks::air()),
            engine.block(level, cell.relative(Direction::up)).value_or(gameplay::blocks::air()));
        submerged = height > 0 && cell.y + static_cast<double>(height) > point.y;
    }
    return gameplay::destroy_progress(engine.block(level, at).value_or(gameplay::blocks::air()),
                                     tool, ground, submerged, data, effects);
}

void Sessions::handle(std::uint64_t arrival, Player& p, const server::Intent& intent,
                      net::Outbox& out, const runtime::Engine& engine, const Dispatch& fallback) {
    const auto id = p.id;
    auto& client = clients_.at(id);
    // A block click and its item use may straddle the inbox cutoff.
    // An idle movement heartbeat is not a new interaction.
    if (client.hit && !std::holds_alternative<input::Use>(intent)) {
        const auto* move = std::get_if<input::Move>(&intent);
        if (!move || move->rotation || (move->position && *move->position != p.position)) client.hit.reset();
    }
    const bool creative = p.profile.game_mode == 1;
    const auto hand = static_cast<std::uint8_t>(hotbar_first + p.held);
    // Never use a proposed position for a reach check. If the move changes
    // the player's origin, leave the prediction to the correction path until
    // the rules have committed a position.
    const bool pending = client.correction || client.moving || (avatars() && p.awaiting_position);
    const auto allowed = [&](BlockPos pos) {
        return !pending && !p.awaiting_position && gameplay::in_world(bundle_, pos) && reachable(p, pos) &&
               view_.columns().watching(id, {level, chunk_of(pos)});
    };
    if (const auto* command = std::get_if<input::Command>(&intent); command && config_.allow_local_commands) {
        local_command(p, command->text, out, engine);
        return;
    }
    if (p.profile.game_mode == 3 && spectator_action(p, intent, engine, out)) return;
    if (avatars() && avatar_action(p, intent, out, engine)) return;
    if (menu_action(p, intent, pending, out) || book_action(p, intent)) return;
    if (const auto* m = std::get_if<input::Move>(&intent)) {
        if (avatars()) {
            request_move(p, *m);
            return;
        }
        if (m->rotation) {
            const auto [yaw, pitch] = *m->rotation;
            if (std::isfinite(yaw) && std::isfinite(pitch)) {
                moved_.insert(id);
                p.yaw = std::fmod(yaw, 360.0f);
                p.pitch = std::clamp(pitch, -90.0f, 90.0f);
            }
        }
    } else if (const auto* sprint = std::get_if<input::Sprint>(&intent); sprint && avatars()) {
        client.sprinting = sprint->sprinting;
        return;
    } else if (const auto* sneak = std::get_if<input::Sneak>(&intent)) {
        moved_.insert(id);
        p.sneaking = sneak->sneaking;
        return;
    } else if (const auto* held = std::get_if<input::HeldSlot>(&intent)) {
        if (held->slot < 0 || held->slot >= 9) out.send(id, wire_.set_held_slot(p.held));
        else if (held->slot != p.held) {
            p.held = static_cast<std::uint8_t>(held->slot);
            if (avatars()) admit(PlayerResume{p.key(), p.held}, {id});
            else p.presence_dirty = true;
        }
        return;
    } else if (const auto* set = std::get_if<input::CreativeSlot>(&intent)) {
        const auto slot = set->slot;
        const auto valid = slot >= 1 && slot < player_slots;
        if (!creative || !valid || !set->refused.empty() || set->count < 0 || set->count > 127 ||
            set->damage < 0 || set->damage > UINT16_MAX) {
            client.resync = true;
            return;
        }
        ItemStack item{};
        if (set->count) {
            const auto name = tables_.item_name(set->item);
            const auto mapped = name ? gameplay::items::by_name(*name) : std::nullopt;
            if (!mapped) {
                client.resync = true;
                return;
            }
            item = {*mapped, static_cast<std::uint8_t>(set->count), static_cast<std::uint16_t>(set->damage), set->components};
        }
        Action action{id};
        action.creative_slot = {slot, stack(item)};
        const auto admission = commands_.next_admission();
        admit(SetPlayerSlot{p.key(), static_cast<std::uint8_t>(slot), item}, std::move(action));
        if (config_.tool_seed) {
            const auto* info = gameplay::items::info(item.item);
            if (item.empty() || (info && item.count <= info->max_stack && item.damage <= info->max_damage)) {
                client.hands(admission).slots[slot] = item;
                if (slot >= hotbar_first) client.pending_wear.attempts[slot - hotbar_first] = 0;
            }
        }
        return;
    } else if (const auto* dig = std::get_if<input::Dig>(&intent)) {
        if (dig->status == 6) {
            const auto admission = commands_.next_admission();
            admit(SwapHands{p.key(), hand}, {id});
            if (config_.tool_seed) {
                auto& slots = client.hands(admission).slots;
                std::swap(slots[hand], slots[offhand_slot]);
                auto& wear = client.pending_wear.attempts;
                std::swap(wear[hand - hotbar_first], wear[offhand_slot - hotbar_first]);
            }
            return;
        }
        if (dig->status == 3 || dig->status == 4) {
            if (pending) {
                client.resync = true;
                return;
            }
            const auto [position, velocity] = throw_from(p);
            Action action{id};
            action.hand = hand;
            action.dropped = true;
            const auto admission = commands_.next_admission();
            admit(DropItem{p.key(), hand, dig->status == 3, position, velocity}, std::move(action));
            if (config_.tool_seed) {
                client.hands(admission).slots[hand].reset();
                client.pending_wear.attempts[hand - hotbar_first] = 0;
            }
            return;
        }
        client.acknowledgements.push_back(dig->sequence);
        const auto at = block(dig->pos);
        if (dig->status == 1) client.digging.reset();
        if (dig->status != 0 && dig->status != 2) return;
        if (!allowed(at)) {
            correct(engine, out, id, at);
            return;
        }
        if (creative && dig->status != 0) return;
        if (!creative) {
            const auto progress = dig_progress(p, at, engine);
            if (dig->status == 0) {
                client.digging = Client::Dig{at, engine.time()};
                if (progress < 1) return;
            } else if (!client.digging || client.digging->at != at) {
                correct(engine, out, id, at);
                return;
            } else if (progress * static_cast<float>(engine.time() - client.digging->start + 1) < 0.7f) {
                client.digging->delayed = true;
                return;
            }
            client.digging.reset();
        }
        admit(PlayerBreak{p.key(), at, !creative, hand, spare_tool(p, hand, false)}, {id, {at}});
        return;
    } else if (const auto* use = std::get_if<input::UseOn>(&intent)) {
        client.acknowledgements.push_back(use->sequence);
        const auto at = block(use->pos);
        const bool valid = use->face >= 0 && use->face < 6;
        const auto face = valid ? static_cast<Direction>(use->face) : Direction::up;
        const auto beside = at.relative(face);
        if (!valid || !allowed(at) || (use->hand != 0 && use->hand != 1)) {
            correct(engine, out, id, at);
            if (valid) correct(engine, out, id, beside);
            return;
        }
        const auto free = [&](BlockPos b) {
            for (auto other : nearby({b.x + 0.5, b.y + 0.5, b.z + 0.5}, 3.0)) {
                if (players_.at(other).profile.game_mode == 3) continue;
                const auto pos = players_.at(other).position;
                if (b.x + 1 > pos.x - 0.3 && b.x < pos.x + 0.3 && b.z + 1 > pos.z - 0.3 && b.z < pos.z + 0.3 &&
                    b.y + 1 > pos.y && b.y < pos.y + 1.8) return false;
            }
            return true;
        };
        const auto cursor = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.5f; };
        // A rotation can precede this use in the same input batch. A pending
        // position change still fails the reach check above.
        const auto yaw = client.motion ? client.motion->yaw : p.yaw;
        const auto pitch = client.motion ? client.motion->pitch : p.pitch;
        const auto front = horizontal(yaw);
        const auto look = pitch < -45 ? Direction::up : pitch > 45 ? Direction::down : front;
        const auto mask = [](bool a, bool b) { return static_cast<std::uint8_t>((a ? 1 : 0) | (b ? 2 : 0)); };
        PlayerUse command{p.key(), use->hand ? offhand_slot : hand, at, face, front, look, p.sneaking, !creative,
                          mask(true, allowed(beside)), mask(free(at), free(beside)), cursor(use->cursor_x),
                          cursor(use->cursor_y), cursor(use->cursor_z), yaw};
        command.spared = spare_tool(p, command.slot, true);
        client.hit = Client::Hit{engine.time(), command.slot, client.items[command.slot].item,
                                 {at, face, command.cursor_x, command.cursor_y, command.cursor_z}};
        admit(command, {id, {at, beside}});
        return;
    } else if (const auto* use = std::get_if<input::Use>(&intent)) {
        client.acknowledgements.push_back(use->sequence);
        const auto hit = std::exchange(client.hit, std::nullopt);
        if (pending || p.awaiting_position || (use->hand != 0 && use->hand != 1)) return;
        const auto slot = use->hand ? offhand_slot : hand;
        const auto& used = client.items[slot];
        if (used.item == gameplay::items::written_book) {
            out.send(id, wire_.open_book(use->hand));
            return;
        }
        static const auto knowledge = gameplay::items::by_name("minecraft:knowledge_book");
        if (knowledge && used.item == *knowledge) learn_from_book(p, used, out);
        Action action{id};
        action.hand = slot;
        const auto yaw = std::isfinite(use->yaw) ? std::fmod(use->yaw, 360.0f) : p.yaw;
        const auto pitch = std::isfinite(use->pitch) ? std::clamp(use->pitch, -90.0f, 90.0f) : p.pitch;
        std::optional<BlockHit> target;
        if (hit && hit->slot == slot && hit->item == used.item && engine.time() - hit->tick <= 1 && allowed(hit->block.pos))
            target = hit->block;
        admit(PlayerUseItem{p.key(), slot, eye(p), yaw, pitch, reach(p), !creative, target}, std::move(action));
        return;
    }
    if (fallback) fallback(arrival, p, intent);
}

bool Sessions::pickup(ConnId id, const gameplay::Entity& entity) {
    const auto* p = find(id);
    if (!p || p->awaiting_position || !view_.network_id(id, {level, entity.id})) return false;
    const auto& c = clients_.at(id);
    if (c.correction || c.moving) return false;
    const bool orb = entity.kind == gameplay::EntityKind::experience_orb;
    if (!orb && (entity.kind != gameplay::EntityKind::item || entity.item().pickup_delay > 0)) return false;
    const auto pos = entity.position;
    const double width = orb ? 0.5 : 0.25;
    if (std::abs(pos.x - p->position.x) >= 1.3 + width / 2 || std::abs(pos.z - p->position.z) >= 1.3 + width / 2 ||
        pos.y + width <= p->position.y - 0.5 || pos.y >= p->position.y + 2.3) return false;
    Action action{id, {}, entity.id, orb ? 1 : entity.item().stack.count};
    action.orb = orb;
    admit(PickUp{p->key(), entity.id, static_cast<std::uint8_t>(hotbar_first + p->held), p->profile.game_mode == 1},
          std::move(action));
    return true;
}

void Sessions::prepare_tick(const runtime::Engine& engine) {
    std::set<EntityId> taken;
    for (auto& [id, p] : players_) {
        if (avatars()) {
            avatar_prepare(p, engine);
            const auto& a = *clients_.at(id).avatar;
            if (p.profile.game_mode == 3 || (a.previous && a.previous->living.dead)) continue;
        }
        // Early finish requests wait for the full break duration. A
        // cancellation or another start replaces this pending request.
        auto& request = clients_.at(id).digging;
        if (request && request->delayed) {
            const auto at = request->at;
            const auto state = engine.block(level, at);
            if (!state || state->is(gameplay::BlockType::air) || !reachable(p, at) || p.awaiting_position ||
                !view_.columns().watching(id, {level, chunk_of(at)})) {
                request.reset();
            } else if (dig_progress(p, at, engine) * static_cast<float>(engine.time() - request->start + 1) >= 1) {
                const auto hand = static_cast<std::uint8_t>(hotbar_first + p.held);
                admit(PlayerBreak{p.key(), at, true, hand, spare_tool(p, hand, false)}, {id, {at}});
                request.reset();
            }
        }
        for (auto entity : view_.visible(id)) {
            if (taken.contains(entity)) continue;
            if (auto value = engine.entity(level, entity); value && pickup(id, *value)) taken.insert(entity);
        }
    }
    prepare_tick();
}

} // namespace circuit::view
