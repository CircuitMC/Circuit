// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "avatar.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/adventure.hpp>
#include <circuit/gameplay/bow.hpp>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace circuit::view {
using namespace contracts;
using net::ConnId;
namespace input = server::intent;
namespace {

BlockPos block(protocol::WirePosition p) { return {p.x, p.y, p.z}; }
Vec3 eye(const Sessions::Player& p) { return {p.position.x, p.position.y + (p.sneaking ? 1.27 : 1.62), p.position.z}; }
double reach(const Sessions::Player& p) { return p.profile.game_mode == 1 ? 6.0 : 5.5; }

// A disabled local command has no visible root. Preserve the previous
// response set for older rules and leave unimplemented roots to the host.
bool hidden_command(std::string_view root, bool portal, ChunkProjection projection) {
    static constexpr std::string_view previous[]{
        "title", "tellraw", "recipe", "spectate", "attribute", "item", "clear"};
    static constexpr std::string_view extended[]{
        "execute", "gamemode", "give", "data", "defaultgamemode"};
    static constexpr std::string_view operators[]{
        "bossbar", "function", "seed", "difficulty", "forceload", "gamerule", "scoreboard", "time", "weather",
        "spawnpoint", "rotate", "tp", "teleport", "place", "setblock", "fill", "summon", "xp", "experience",
        "effect", "kill", "playsound", "stopsound", "particle", "say"};
    return std::ranges::contains(previous, root) ||
           (portal && std::ranges::contains(extended, root)) ||
           (portal && projection == ChunkProjection::current && std::ranges::contains(operators, root));
}

bool reachable(const Sessions::Player& p, BlockPos at) {
    const auto axis = [](double x, double lo) { return x - std::clamp(x, lo, lo + 1.0); };
    const auto e = eye(p);
    const auto x = axis(e.x, at.x), y = axis(e.y, at.y), z = axis(e.z, at.z);
    return x * x + y * y + z * z <= reach(p) * reach(p);
}

std::uint64_t wear_seed(std::uint64_t seed, PlayerKey key, std::uint64_t admission) {
    return gameplay::Rng::derive_seed({seed, key.hi, key.lo, admission});
}

bool wears_on_use(std::uint16_t item) {
    return item == gameplay::items::shears || item == gameplay::items::flint_and_steel;
}

Direction horizontal(float yaw) {
    constexpr Direction facing[]{Direction::south, Direction::west, Direction::north, Direction::east};
    return facing[static_cast<int>(std::floor(yaw / 90.0 + 0.5)) & 3];
}
} // namespace

void Sessions::relocate(const Player& p, std::optional<ChunkKey> next) {
    const ChunkKey old{p.dimension, chunk_of(block_of(p.position))};
    if (next == old) return;
    const auto it = cameras_.find(old);
    it->second.erase(p.id);
    if (it->second.empty()) cameras_.erase(it);
    if (next) cameras_[*next].insert(p.id);
}

std::vector<ConnId> Sessions::nearby(Vec3 center, double distance, DimensionId dimension) const {
    std::vector<ConnId> result;
    if (!std::isfinite(distance)) return result;
    distance = std::abs(distance);
    const auto collect = [&](const auto& bucket) {
        for (auto id : bucket) {
            const auto pos = players_.at(id).position;
            const double dx = pos.x - center.x, dy = pos.y - center.y, dz = pos.z - center.z;
            if (dx * dx + dy * dy + dz * dz < distance * distance) result.push_back(id);
        }
    };
    // An inline holder may specify an arbitrarily large finite range.
    // Bound the scan by the number of active camera columns.
    if (distance > 256.) {
        for (const auto& [chunk, bucket] : cameras_)
            if (chunk.dimension == dimension) collect(bucket);
        return result;
    }
    const auto origin = chunk_of(block_of({center.x, 0, center.z}));
    const int radius = static_cast<int>(std::ceil(distance / 16.0));
    for (int x = origin.x - radius; x <= origin.x + radius; ++x) {
        auto it = cameras_.lower_bound({dimension, {x, origin.z - radius}});
        const ChunkKey limit{dimension, {x, origin.z + radius}};
        for (; it != cameras_.end() && it->first <= limit; ++it) collect(it->second);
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
    pending_hands->through = std::max(pending_hands->through, admission);
    return *pending_hands;
}

Sessions::Client::Hands& Sessions::project_hands(ConnId id, std::uint64_t admission) {
    auto& client = clients_.at(id);
    auto& projected = client.hands(admission);
    auto& wear = client.pending_wear;
    if (!wear.through) return projected;

    // A later menu or dig may depend on whether a tool could have broken.
    // Only then replay the possible charges on the known stack. These
    // estimates never change the recorded streams or the published slots.
    const auto key = players_.at(id).key();
    for (std::size_t i = 0; i < wear.slots.size(); ++i) {
        auto& slot = projected.slots[hotbar_first + i];
        const auto& pending = wear.slots[i];
        if (!slot || !pending.attempts) continue;
        const auto* info = gameplay::items::info(slot->item);
        if (!info) {
            slot.reset();
            continue;
        }
        auto charges = pending.attempts;
        if (pending.last) {
            charges = 0;
            auto previous = pending.last;
            while (previous) {
                const auto it = actions_.find(previous);
                if (it == actions_.end()) {
                    slot.reset();
                    break;
                }
                const auto stream = wear_seed(*config_.tool_seed, key, previous);
                previous = it->second.previous_wear;
                if (gameplay::spares_durability(*slot, config_.data->game.get(), stream)) continue;
                ++charges;
                if (slot->damage + charges >= info->max_damage) break;
            }
        }
        if (!slot || slot->damage + charges >= info->max_damage) slot.reset();
        else slot->damage += charges;
    }
    wear = {};
    return projected;
}

void Sessions::admit(CommandBody body, Action&& action, std::optional<gameplay::BlockState> mined) {
    const auto* click = std::get_if<ContainerClick>(&body);
    const bool creative = click && click->creative;
    const bool closing = std::holds_alternative<CloseContainer>(body);
    const bool recipe = std::holds_alternative<PlaceRecipe>(body);
    const bool menu = config_.tool_seed && (click || closing || recipe || std::holds_alternative<ContainerButton>(body));
    auto* digging = std::get_if<PlayerBreak>(&body);
    auto* using_item = std::get_if<PlayerUse>(&body);
    const auto wear = [&](auto* command, bool use) {
        if (!command || !command->survival || !config_.tool_seed) return;
        const auto stream = wear_seed(*config_.tool_seed, command->player, commands_.next_admission());
        // Earlier commands may change the stack even when this view has
        // no tool in that slot. The player rules resolve it when applied.
        if (avatars()) {
            command->wear_stream = stream;
            return;
        }
        const auto& held = clients_.at(action.id).tool(command->slot);
        if (!use || wears_on_use(held.item))
            command->spared = gameplay::spares_durability(held, config_.data->game.get(), stream);
    };
    wear(digging, false);
    wear(using_item, true);
    action.use_on = using_item && avatars();
    const bool block_use = using_item && using_item->survival && !using_item->spared;
    std::uint8_t worn{};
    if (block_use) worn = using_item->slot;
    else if (digging && digging->survival && !digging->spared) worn = digging->slot;
    auto level = players_.at(action.id).dimension;
    if (std::holds_alternative<SetDifficulty>(body)) level = DimensionId::overworld;
    if (std::holds_alternative<PlayerRespawn>(body)) {
        const auto& point = clients_.at(action.id).avatar->previous->respawn;
        level = point ? point->dimension : DimensionId::overworld;
    }
    const auto admission = commands_.admit(std::move(body), level);
    if (!admission) throw std::overflow_error("play command admission failed");
    if (menu) {
        auto& projected = project_hands(action.id, *admission);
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
        const bool block_tool = info && bundle_.rules->id == portal_rules &&
            config_.chunk_projection == ChunkProjection::current &&
            (info->name.ends_with("_axe") || info->name.ends_with("_hoe") || info->name.ends_with("_shovel"));
        const bool can_wear = block_use ? (wears_on_use(tool.item) || block_tool)
            : !avatars() || !mined || tool.item == gameplay::items::shears || gameplay::hardness(*mined) != 0.0f;
        if (info && info->max_damage && can_wear) {
            auto& pending = client.pending_wear.slots[worn - hotbar_first];
            if (avatars() && !tool.components.empty())
                action.previous_wear = std::exchange(pending.last, *admission);
            if (pending.attempts < info->max_damage) ++pending.attempts;
            if (tool.damage + pending.attempts >= info->max_damage) client.pending_wear.may_break = true;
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
    for (auto& [id, c] : clients_) {
        c.sneak_before_key.reset();
        if (c.reported_sneak) {
            auto& p = players_.at(id);
            if (p.sneaking != *c.reported_sneak) moved_.insert(id);
            p.sneaking = *c.reported_sneak;
            c.reported_sneak.reset();
        }
        if (c.initialized) continue;
        c.initialized = true;
        c.resync = true;
        c.experience = avatars();
    }
    clock_sync(engine, out);
    return cutoff;
}

std::optional<float> Sessions::dig_progress(const Player& p, gameplay::BlockState state, const runtime::Engine& engine) {
    bool ground = true, submerged = false;
    const auto* data = config_.data ? config_.data->game.get() : nullptr;
    const auto& client = clients_.at(p.id);
    if (avatars() && client.pending_wear.may_break) project_hands(p.id, client.pending_wear.through);
    const auto slot = static_cast<std::uint8_t>(hotbar_first + p.held);
    const auto& tool = client.tool(slot);
    // Test the known tool before starting or continuing a dig. The
    // simulation rechecks the actual stack and block in admission order.
    if (p.profile.game_mode == 2 && !gameplay::adventure::can_break(bundle_, tool, state, data))
        return std::nullopt;
    gameplay::DigEffects effects;
    if (avatars()) {
        auto current = inventory_at(engine, p.key());
        if (!current || !current->avatar || current->avatar->living.dead) return 0;
        ground = current->avatar->on_ground;
        current->avatar->held = p.held;
        if (client.pending_hands) {
            // Estimate mining speed from the latest known hands. The
            // simulation keeps its own inventory for actual tool damage.
            current->slots[slot] = tool;
            current->slots[offhand_slot] = client.tool(offhand_slot);
        }
        effects = gameplay::player::dig_effects(*current, data);
        auto point = eye(p);
        point.y -= 1.0 / 9.0;
        const auto cell = block_of(point);
        const auto height = gameplay::fluid_height(engine.block(p.dimension, cell).value_or(gameplay::blocks::air()),
            engine.block(p.dimension, cell.relative(Direction::up)).value_or(gameplay::blocks::air()));
        submerged = height > 0 && cell.y + static_cast<double>(height) > point.y;
    }
    return gameplay::destroy_progress(state, tool, ground, submerged, data, effects);
}

void Sessions::handle(std::uint64_t arrival, Player& p, const server::Intent& intent,
                      net::Outbox& out, const runtime::Engine& engine, const Dispatch& fallback) {
    const auto id = p.id;
    auto& client = clients_.at(id);
    if (client.transfer) {
        // Movement and other commands stay blocked during a level change.
        // A viewer may still withdraw a pending camera on this connection.
        if (client.pending_camera && config_.allow_local_commands && offline_roster(p)) {
            const auto* command = std::get_if<input::Command>(&intent);
            if (command && command->text == "spectate") client.pending_camera.reset();
        }
        return;
    }
    if (client.avatar && client.avatar->previous && client.avatar->previous->awaiting_credits) {
        if (std::holds_alternative<input::ClientCommand>(intent)) avatar_action(p, intent, out, engine);
        return;
    }
    if (const auto* target = std::get_if<input::Interact>(&intent)) {
        request_animal(p, *target, engine);
        return;
    }
    // In older sessions a block click and its use may straddle the inbox cutoff.
    // An idle movement heartbeat is not a new interaction.
    if (client.hit && !std::holds_alternative<input::Use>(intent)) {
        const auto* move = std::get_if<input::Move>(&intent);
        if (!move || move->rotation || (move->position && *move->position != p.position)) client.hit.reset();
    }
    const bool creative = p.profile.game_mode == 1;
    const auto hand = static_cast<std::uint8_t>(hotbar_first + p.held);
    const auto cancel_draw = [&](bool both_hands) {
        if (!client.avatar || !client.avatar->use) return;
        auto& use = client.avatar->use;
        if (!both_hands && use->slot == offhand_slot) return;
        if (use->instrument()) client.avatar->cancel_instrument();
        else if (use->stack.item == gameplay::items::bow) use.reset();
    };
    // Never use a proposed position for a reach check. If the move changes
    // the player's origin, leave the prediction to the correction path until
    // the rules have committed a position.
    const bool pending = client.correction || client.moving || (avatars() && p.awaiting_position);
    const auto level = p.dimension;
    const auto allowed = [&](BlockPos pos) {
        return !pending && !p.awaiting_position && gameplay::in_world(bundle_.shape(level), pos) && reachable(p, pos) &&
               view_.columns().watching(id, {level, chunk_of(pos)});
    };
    if (const auto* command = std::get_if<input::Command>(&intent)) {
        if (config_.allow_local_commands) return local_command(p, command->text, out, engine);
        // The disabled command isn't visible to the sender. Report an
        // unknown root before resolving any target or reading a component.
        const std::string_view text = command->text;
        const auto root = text.substr(0, text.find(' '));
        if (offline_roster(p) && hidden_command(root, bundle_.rules->id == portal_rules, config_.chunk_projection)) {
            using namespace command_feedback;
            if (text.size() > 1024 || illegal_chat_text(text)) return;
            const auto response = diagnostic(text, {translated("command.unknown.command"), 0}, bundle_.protocol == 772);
            out.send(id, wire_.system_chat(response.message));
            out.send(id, wire_.system_chat(response.context.value()));
            return;
        }
    }
    if (p.profile.game_mode == 3 && spectator_action(p, intent, engine, out)) return;
    if (avatars() && avatar_action(p, intent, out, engine)) return;
    if (menu_action(p, intent, pending, out) || book_action(p, intent)) return;
    if (const auto* m = std::get_if<input::Move>(&intent)) {
        if (avatars()) {
            report_move(p, *m, engine);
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
        if (avatars()) {
            if (!client.sneak_before_key) client.sneak_before_key = p.sneaking;
            client.reported_sneak.reset();
        }
        p.sneaking = sneak->sneaking;
        return;
    } else if (const auto* held = std::get_if<input::HeldSlot>(&intent)) {
        if (held->slot < 0 || held->slot >= 9) out.send(id, wire_.set_held_slot(p.held));
        else if (held->slot != p.held) {
            // Switching back in the same input batch cannot resume a
            // main-hand draw. The off hand is independent of the hotbar.
            cancel_draw(false);
            p.held = static_cast<std::uint8_t>(held->slot);
            if (avatars()) admit(PlayerResume{p.key(), p.held}, {id});
            else p.presence_dirty = true;
        }
        return;
    } else if (const auto* set = std::get_if<input::CreativeSlot>(&intent)) {
        const auto slot = set->slot;
        const auto valid = slot >= 1 && slot < player_slots;
        if (!creative || !valid || !set->refused.empty() || set->count < 0 || set->count > 127 ||
            set->damage < 0 || set->damage > UINT16_MAX || set->components.value_bytes() > max_stack_components ||
            !reserve_payload(set->components.value_bytes())) {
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
                if (slot >= hotbar_first) client.pending_wear.slots[slot - hotbar_first] = {};
            }
        }
        return;
    } else if (const auto* dig = std::get_if<input::Dig>(&intent)) {
        if (dig->status == 6) {
            const auto admission = commands_.next_admission();
            admit(SwapHands{p.key(), hand}, {id});
            cancel_draw(true);
            if (config_.tool_seed) {
                auto& slots = client.hands(admission).slots;
                std::swap(slots[hand], slots[offhand_slot]);
                auto& wear = client.pending_wear.slots;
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
                client.pending_wear.slots[hand - hotbar_first] = {};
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
        std::optional<gameplay::BlockState> mined;
        if (!creative) {
            mined = engine.block(level, at).value_or(gameplay::blocks::air());
            const auto progress = dig_progress(p, *mined, engine);
            if (!progress) {
                client.digging.reset();
                // A denied start corrects the prediction. Its finish and
                // cancellation still participate in the sequence ACK.
                if (dig->status == 0) correct(engine, out, id, at);
                return;
            }
            if (dig->status == 0) {
                client.digging = Client::Dig{level, at, engine.time()};
                if (*progress < 1) return;
            } else if (!client.digging || client.digging->dimension != level || client.digging->at != at) {
                correct(engine, out, id, at);
                return;
            } else if (*progress * static_cast<float>(engine.time() - client.digging->start + 1) < 0.7f) {
                client.digging->delayed = true;
                return;
            }
            client.digging.reset();
        }
        admit(PlayerBreak{p.key(), at, !creative, hand}, {id, {at}}, mined);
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
            for (auto other : nearby({b.x + 0.5, b.y + 0.5, b.z + 0.5}, 3.0, p.dimension)) {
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
        if (client.avatar && bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
            command.cooling = client.avatar->cooling(client.tool(command.slot));
        if (!avatars())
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
        if (avatars()) {
            // The block packet cannot supply a target for a later use. The
            // current world, pose and held item are resolved in admission order.
            const auto admission = commands_.next_admission();
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
                AvatarView::of(client.avatar).cooldowns.reserve(admission, client.tool(slot), ItemCooldown::Trigger::direct);
            admit(PlayerUseItem{p.key(), slot, eye(p), yaw, pitch, creative ? 5.0 : 4.5, !creative, {}, true},
                  std::move(action));
            const auto* data = config_.data ? config_.data->game.get() : nullptr;
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current ||
                !gameplay::equipment::on_use(client.tool(slot), data)) return;

            // Mirror admission order, including earlier swaps in this batch.
            // An unknown hand or bag cell falls back to normal reconciliation.
            auto& known = project_hands(id, admission).slots;
            auto slots = client.items;
            for (std::uint8_t i = 5; i < player_slots; ++i) {
                if (!known[i]) return;
                slots[i] = *known[i];
            }
            ItemStack overflow;
            const auto target = gameplay::equipment::swap_on_use(slots, slot, !creative, data, p.held, &overflow);
            if (!target) return;
            auto& swap = AvatarView::of(client.avatar).equipment_uses[admission];
            swap.target = gameplay::equipment::inventory_slot(*target, p.held);
            swap.full = slots[slot] != *known[slot];
            swap.overflow = !overflow.empty();
            const auto change = [&](std::uint8_t i) {
                if (slots[i] == *known[i]) return;
                swap.changes.push_back({i, *known[i], slots[i]});
                known[i] = slots[i];
                if (i >= hotbar_first) client.pending_wear.slots[i - hotbar_first] = {};
            };
            change(slot);
            change(swap.target);
            for (std::uint8_t i = 9; i < player_slots; ++i) change(i);
            return;
        }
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
    if (!p || p->awaiting_position || !view_.network_id(id, {p->dimension, entity.id})) return false;
    const auto& c = clients_.at(id);
    if (c.correction || c.moving) return false;
    const bool orb = entity.kind == gameplay::EntityKind::experience_orb;
    const bool arrow = entity.kind == gameplay::EntityKind::arrow;
    if (arrow) {
        const auto& payload = entity.arrow();
        if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current ||
            !payload.shot || !payload.in_ground || payload.shot->shake ||
            (payload.shot->creative_only && p->profile.game_mode != 1)) return false;
        if (!c.avatar || !c.avatar->previous || c.avatar->respawning) return false;
        const gameplay::player::Pose pose{c.avatar->forced_pose, p->sneaking};
        const auto current = c.avatar->previous->sleeping_at ? 2 : pose.id();
        if (!gameplay::in_arrow_pickup_range(p->position, current, entity.position)) return false;
    } else {
        if (!orb && (entity.kind != gameplay::EntityKind::item || entity.item().pickup_delay > 0)) return false;
        if (const auto owner = entity.item_owner(); owner && *owner != p->key()) return false;
        const auto pos = entity.position;
        const double width = orb ? 0.5 : 0.25;
        if (std::abs(pos.x - p->position.x) >= 1.3 + width / 2 || std::abs(pos.z - p->position.z) >= 1.3 + width / 2 ||
            pos.y + width <= p->position.y - 0.5 || pos.y >= p->position.y + 2.3) return false;
    }
    Action action{id, {}, entity.id, orb || arrow ? 1 : entity.item().stack.count};
    action.orb = orb;
    admit(PickUp{p->key(), entity.id, static_cast<std::uint8_t>(hotbar_first + p->held), p->profile.game_mode == 1},
          std::move(action));
    return true;
}

void Sessions::prepare_tick(const runtime::Engine& engine) {
    settle_releases();
    std::set<EntityView::Target> taken;
    for (auto& [id, p] : players_) {
        if (avatars()) {
            if (clients_.at(id).transfer) continue;
            const auto& prior = clients_.at(id).avatar;
            if (prior && prior->previous && prior->previous->awaiting_credits) continue;
            avatar_prepare(p, engine);
            const auto& a = *clients_.at(id).avatar;
            if (p.profile.game_mode == 3 || (a.previous && a.previous->living.dead)) continue;
        }
        // Early finish requests wait for the full break duration. A
        // cancellation or another start replaces this pending request.
        const auto level = p.dimension;
        auto& request = clients_.at(id).digging;
        if (request && request->dimension != level) request.reset();
        if (request && request->delayed) {
            const auto at = request->at;
            const auto state = engine.block(level, at);
            if (!state || state->is(gameplay::BlockType::air) || !reachable(p, at) || p.awaiting_position ||
                !view_.columns().watching(id, {level, chunk_of(at)})) {
                request.reset();
            } else if (const auto progress = dig_progress(p, *state, engine); !progress) {
                request.reset();
            } else if (commands_.can_admit(1) && *progress * static_cast<float>(engine.time() - request->start + 1) >= 1) {
                const auto hand = static_cast<std::uint8_t>(hotbar_first + p.held);
                admit(PlayerBreak{p.key(), at, true, hand}, {id, {at}}, *state);
                request.reset();
            }
        }
        for (auto entity : view_.visible(id)) {
            if (!commands_.can_admit(1)) break;
            if (taken.contains({level, entity})) continue;
            if (auto value = engine.entity(level, entity); value && pickup(id, *value)) taken.emplace(level, entity);
        }
    }
    prepare_tick();
}

} // namespace circuit::view
