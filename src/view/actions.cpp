// SPDX-License-Identifier: AGPL-3.0-only
#include "../gameplay/block_ray.hpp"
#include "../gameplay/arrow_target.hpp"
#include "../gameplay/internal.hpp"
#include "sessions.hpp"
#include <set>
#include "command_echo.hpp"
#include "../server/access_command.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/protocol/nbt_text.hpp>
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/gameplay/spawn_eggs.hpp>
#include <circuit/gameplay/sign.hpp>
#include <circuit/gameplay/scaffolding.hpp>
#include <circuit/gameplay/bell.hpp>
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "../server/command_data.hpp"
#include "../server/editor_data.hpp"
#include "avatar.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/adventure.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/bow.hpp>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rocket_use.hpp>
#include <circuit/gameplay/plain_placement.hpp>
#include <circuit/gameplay/flower_pot.hpp>
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace circuit::view {
using namespace contracts;
using net::ConnId;
namespace input = server::intent;
namespace {

BlockPos block(protocol::WirePosition p) { return {p.x, p.y, p.z}; }
Vec3 eye(const Sessions::Player& p, Vec3 feet, float scale) {
    return {feet.x, feet.y + gameplay::player::tall(p.sneaking ? 1.27 : 1.62, scale), feet.z};
}
Vec3 eye(const Sessions::Player& p, float scale) { return eye(p, p.position, scale); }
double reach(const Sessions::Player& p) { return p.profile.game_mode == 1 ? 6.0 : 5.5; }

// A disabled local command has no visible root. Preserve the previous
// response set for older rules and leave unimplemented roots to the host.
bool hidden_command(std::string_view root, bool portal, ChunkProjection projection) {
    static constexpr std::string_view previous[]{
        "title", "tellraw", "recipe", "spectate", "attribute", "item", "clear"};
    static constexpr std::string_view extended[]{
        "execute", "gamemode", "give", "data", "defaultgamemode", "advancement"};
    static constexpr std::string_view operators[]{
        "bossbar", "function", "return", "seed", "difficulty", "forceload", "gamerule", "scoreboard", "team", "time", "weather",
        "spawnpoint", "rotate", "tp", "teleport", "place", "setblock", "fill", "summon", "xp", "experience",
        "effect", "kill", "playsound", "stopsound", "particle", "say", "reload", "datapack"};
    return std::ranges::contains(previous, root) ||
           (portal && std::ranges::contains(extended, root)) ||
           (portal && projection == ChunkProjection::current && std::ranges::contains(operators, root));
}

bool reachable(const Sessions::Player& p, Vec3 feet, BlockPos at, float scale) {
    const auto axis = [](double x, double lo) { return x - std::clamp(x, lo, lo + 1.0); };
    const auto e = eye(p, feet, scale);
    const auto x = axis(e.x, at.x), y = axis(e.y, at.y), z = axis(e.z, at.z);
    return x * x + y * y + z * z <= reach(p) * reach(p);
}
bool reachable(const Sessions::Player& p, BlockPos at, float scale) { return reachable(p, p.position, at, scale); }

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

// The nearest direction to the view: up or down where the view climbs more
// than it goes along either horizontal axis.
Direction nearest(float yaw, float pitch) {
    const double turn = yaw * std::numbers::pi / 180, tilt = pitch * std::numbers::pi / 180;
    const auto along = std::cos(tilt) * std::max(std::abs(std::sin(turn)), std::abs(std::cos(turn)));
    return std::abs(std::sin(tilt)) <= along + 1e-7 ? horizontal(yaw) : tilt < 0 ? Direction::up : Direction::down;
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
        if (avatar) pending_hands->extra_equipment = avatar->extra_equipment;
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
        const auto limit = gameplay::items::wear_limit(*slot);
        if (!limit) continue;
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
                if (slot->damage + charges >= limit) break;
            }
        }
        if (slot && charges && (!gameplay::items::apply_wear(*slot, charges) || slot->empty())) slot.reset();
    }
    wear = {};
    return projected;
}

void Sessions::admit(CommandBody body, Action&& action, std::optional<gameplay::BlockState> mined) {
    const auto* click = contracts::get_if<ContainerClick>(&body);
    const bool creative = click && click->creative;
    const bool closing = contracts::holds_alternative<CloseContainer>(body);
    const bool recipe = contracts::holds_alternative<PlaceRecipe>(body);
    // A selected bundle needs the cursor from the preceding click even
    // on servers without wear enchantments. Preserve the prediction
    // through the last click in the same input batch.
    const bool menu = (click || closing || recipe || contracts::holds_alternative<ContainerButton>(body)) &&
        (config_.tool_seed || (bundle_.rules->id == portal_rules &&
            (!clients_.at(action.id).highlights.empty() || clients_.at(action.id).pending_hands)));
    auto* digging = contracts::get_if<PlayerBreak>(&body);
    auto* using_item = contracts::get_if<PlayerUse>(&body);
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
    if (contracts::holds_alternative<SetDifficulty>(body)) level = DimensionId::overworld;
    if (contracts::holds_alternative<PlayerRespawn>(body)) {
        const auto& point = clients_.at(action.id).avatar->previous->respawn;
        level = point ? point->dimension : DimensionId::overworld;
    }
    const auto admission = commands_.admit(std::move(body), level);
    if (!admission) throw std::overflow_error("play command admission failed");
    if (menu) {
        auto& projected = project_hands(action.id, *admission);
        if (action.click) projected.click(*action.click, creative, bundle_.rules->id == portal_rules);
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
        const auto limit = gameplay::items::wear_limit(tool);
        if (limit && can_wear) {
            auto& pending = client.pending_wear.slots[worn - hotbar_first];
            if (avatars() && !tool.components.empty())
                action.previous_wear = std::exchange(pending.last, *admission);
            if (pending.attempts < limit) ++pending.attempts;
            if (tool.damage + pending.attempts >= limit) client.pending_wear.may_break = true;
            client.pending_wear.through = *admission;
        }
    }
    actions_.emplace(*admission, std::move(action));
}

void Sessions::settle_births(const runtime::Engine& engine) {
    const bool still = prefix_ || (ticking_.frozen && !ticking_.steps);
    for (auto& command : waiting_commands_) {
        if (!command.rest || !command.born.empty()) continue;
        // A frozen world completes no tick, so nobody learns who was born.
        if (still) {
            if (++command.turns > max_waiting_turns) command.born.resize(command.births.size());
            continue;
        }
        if (settled_admission_ <= command.births.back()) continue;
        const auto& events = engine.events();
        for (const auto admission : command.births) {
            auto& target = command.born.emplace_back();
            const auto found = std::ranges::find_if(events, [&](const auto& e) { return e.kind == TraceKind::command_applied && e.a == admission; });
            if (found == events.end() || std::next(found) == events.end() || std::next(found)->kind != TraceKind::entity_spawned) continue;
            const auto& birth = *std::next(found);
            if (const auto body = engine.entity(birth.dimension, {birth.a})) target = server::EntityTarget{birth.dimension, body->id, body->uuid};
        }
    }
}

void Sessions::resume_commands(const runtime::Engine& engine, net::Outbox& out) {
    settle_births(engine);
    // One for each sender: the reply of a command can follow the tick, and
    // the next one must not answer before it.
    std::set<net::ConnId> served;
    for (auto& command : std::exchange(waiting_commands_, {})) {
        const auto sender = players_.find(command.sender);
        if (sender == players_.end()) continue;
        if (!served.insert(command.sender).second) {
            waiting_commands_.push_back(std::move(command));
            continue;
        }
        if (command.rest && command.born.empty()) {
            waiting_commands_.push_back(std::move(command));
            continue;
        }
        const std::string_view line = command.text;
        if (permission(sender->second) < server::access::required(line.substr(0, line.find(' ')))) continue;
        resuming_ = command.turns;
        auto told = echo(command.sender, out);
        suspended_ = command.rest ? &command : nullptr;
        local_command(sender->second, command.text, told, engine);
        suspended_ = nullptr;
        resuming_.reset();
    }
}

std::uint64_t Sessions::process(net::Inbox& inbox, net::Outbox& out, const runtime::Engine& engine,
                                const Dispatch& fallback, Clock::time_point now) {
    const Selecting selecting(selecting_, engine);
    resume_commands(engine, out);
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
        // A frozen frame omits prepare_tick. Run admitted hand actions
        // after all inputs (including cancellations) in this turn.
        if (ticking_.frozen && !ticking_.steps && (!prefix_ || !prefix_->pending) &&
            c.avatar && c.avatar->use && !c.transfer) {
            const auto& p = players_.at(id);
            if (c.avatar->use->brush()) brush_turn(p, engine);
            else if (p.dimension == DimensionId::overworld) {
                if (c.avatar->use->bag) bundle_pulse(p);
                else if (c.avatar->use->crossbow && bundle_.protocol == 772) crossbow_latch(p);
            }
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
        auto point = eye(p, scale(p));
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
    if (const auto* request = std::get_if<input::ClientCommand>(&intent);
        request && request->action == 1 && bundle_.rules->id == portal_rules) {
        // A new connection receives a full snapshot, including explicit
        // zeroes. A repeated request still requires an empty response.
        if (const auto inventory = inventory_at(engine, p.key())) {
            out.send(id, wire_.statistics(inventory->statistics, client.sent_statistics));
            client.sent_statistics = inventory->statistics;
        } else {
            out.send(id, wire_.statistics({}));
        }
        return;
    }
    if (client.transfer) {
        // Movement and other commands stay blocked during a level change.
        // A viewer may still withdraw a pending camera on this connection.
        if (client.pending_camera && permission(p) >= 2 && current_roster(p)) {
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
        if (use->timed()) client.avatar->release_hand();
        else if (use->stack.item == gameplay::items::bow) use.reset();
    };
    // The rules have not decided yet about a move of this turn. What a
    // walking player reaches must be in reach from both of its ends: a
    // proposed position alone never extends the reach.
    const bool walking = client.moving && !client.correction && client.motion && avatars() && !p.awaiting_position;
    const bool pending = client.correction || (client.moving && !walking) || (avatars() && p.awaiting_position);
    const auto level = p.dimension;
    const auto allowed = [&](BlockPos pos) {
        return !pending && !p.awaiting_position && gameplay::in_world(bundle_.shape(level), pos) && reachable(p, p.position, pos, scale(p)) &&
               (!walking || reachable(p, client.motion->position, pos, scale(p))) && view_.columns().watching(id, {level, chunk_of(pos)});
    };
    const auto guarded = [&](BlockPos pos) {
        const auto guard = spawn_guard(p, engine);
        return guard && guard->covers(pos);
    };
    if (const auto* command = std::get_if<input::Command>(&intent)) {
        const auto level = permission(p);
        const std::string_view line = command->text;
        const auto need = server::access::required(line.substr(0, line.find(' ')));
        if ((config_.allow_local_commands || config_.access) && level >= need) {
            auto told = echo(p.id, out);
            return local_command(p, line, told, engine);
        }
        // The disabled command isn't visible to the sender. Report an
        // unknown root before resolving any target or reading a component.
        const std::string_view text = command->text;
        const auto root = text.substr(0, text.find(' '));
        if (current_roster(p) && hidden_command(root, bundle_.rules->id == portal_rules, config_.chunk_projection)) {
            using namespace command_feedback;
            if (text.size() > 1024 || illegal_chat_text(text)) return;
            const auto response = diagnostic(text, {translated("command.unknown.command"), 0}, bundle_.protocol == 772);
            out.send(id, wire_.system_chat(response.message));
            out.send(id, wire_.system_chat(response.context.value()));
            return;
        }
    }
    if (const auto* request = std::get_if<input::ModeRequest>(&intent)) {
        // The menu runs the command for those who may use it. Nobody else
        // gets an answer.
        static constexpr std::string_view names[]{"survival", "creative", "adventure", "spectator"};
        if (current_roster(p) && (config_.allow_local_commands || config_.access) && permission(p) >= 2)
            local_command(p, "gamemode " + std::string(names[request->mode]), out, engine);
        return;
    }
    if (const auto* target = std::get_if<input::Pick>(&intent)) {
        const bool near = !target->block || allowed(block(*target->block));
        if (current_roster(p) && !pending && near) pick(p, *target, engine, out);
        return;
    }
    if (p.profile.game_mode == 3 && spectator_action(p, intent, engine, out)) return;
    if (avatars() && avatar_action(p, intent, out, engine)) return;
    if (menu_action(p, intent, pending, out) || book_action(p, intent, out)) return;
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
        if (sneak->directions) client.held_keys = sneak->keys;
        if (sneak->directions && bundle_.protocol < 770) return;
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
        SetPlayerSlot write{p.key(), static_cast<std::uint8_t>(slot), item};
        write.guarded = bundle_.rules->id == portal_rules;
        admit(std::move(write), std::move(action));
        if (config_.tool_seed) {
            const auto size = gameplay::items::max_stack(item);
            const auto limit = gameplay::items::max_damage(item);
            if (item.empty() || (item.count <= size && limit <= UINT16_MAX && (!limit || size == 1) &&
                                 gameplay::items::valid_damage(item))) {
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
            client.swap_bags(hand, offhand_slot);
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
        if (dig->status == 1 && reachable(p, at, scale(p))) cancel_dig(p, at, out);
        if (dig->status != 0 && dig->status != 2) return;
        // Beyond the world border only the sequence is acknowledged.
        if (!inside_border(level, at)) return;
        if (!allowed(at) || guarded(at)) {
            correct(engine, out, id, at);
            return;
        }
        if (creative && dig->status != 0) return;
        if (creative && permission(p) < 2 && bundle_.rules->id == portal_rules) {
            // Only an operator takes these away. The others get the block
            // back, together with its data unless it is a command block.
            const auto cell = engine.block_entity(level, at);
            if (cell && *cell && ((**cell).editor || (**cell).program)) {
                correct(engine, out, id, at);
                if ((**cell).editor) out.send(id, wire_.block_entity_data(dig->pos, server::editor_type((**cell).editor),
                                                     server::editor_data((**cell).editor, bundle_.protocol)));
                return;
            }
        }
        std::optional<gameplay::BlockState> mined;
        if (!creative) {
            mined = engine.block(level, at).value_or(gameplay::blocks::air());
            if (prefix_)
                if (const auto prior = prefix_->blocks.find({level, at}); prior != prefix_->blocks.end()) mined = prior->second.state;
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
                if (bundle_.rules->id == portal_rules && mined->is(gameplay::BlockType::note_block))
                    (void)commands_.admit(PlayerHitBlock{p.key(), at}, level);
                if (*progress < 1) {
                    client.digging->stage = dig_stage_after(*progress, 1);
                    dig_stage(p, at, client.digging->stage, out);
                    return;
                }
            } else if (!client.digging || client.digging->dimension != level || client.digging->at != at) {
                correct(engine, out, id, at);
                return;
            } else if (*progress * static_cast<float>(engine.time() - client.digging->start + 1) < 0.7f) {
                client.digging->delayed = true;
                return;
            } else dig_stage(p, at, -1, out);
            client.digging.reset();
        }
        admit(PlayerBreak{p.key(), at, !creative, hand}, {id, {at}}, mined);
        return;
    } else if (const auto* program = std::get_if<input::CommandBlock>(&intent)) {
        if (!config_.command_blocks) {
            out.send(id, wire_.system_chat(command_feedback::translated("advMode.notEnabled")));
            return;
        }
        if (permission(p) < 2 || !creative || !client.avatar || bundle_.rules->id != portal_rules ||
            config_.chunk_projection != ChunkProjection::current) {
            out.send(id, wire_.system_chat(command_feedback::translated("advMode.notAllowed")));
            return;
        }
        EditCommandBlock edit{p.key(), block(program->pos), static_cast<CommandBlockMode>(program->mode),
                              program->command, bool(program->flags & 1), bool(program->flags & 2), bool(program->flags & 4)};
        if (program->cart) {
            const auto target = view_.resolve(id, *program->cart);
            if (!target || target->first != p.dimension) return;
            const auto body = cart_image(engine, *target);
            if (!body || body->kind != gameplay::EntityKind::minecart ||
                body->minecart().load.type() != gameplay::CartType::command) return;
            edit.cart = target->second;
        }
        // The packet carries 32,767 UTF-16 units, but the block's data is an
        // NBT string (docs/SERVER.md).
        if (!protocol::nbt::encodable(edit.command)) {
            out.send(id, wire_.system_chat(protocol::nbt::colored_text("The command is too long to be saved", "red")));
            return;
        }
        if (edit.valid()) {
            if (!reserve_payload(edit.command.size())) {
                out.send(id, wire_.system_chat(protocol::nbt::colored_text("Command queue is full.", "red")));
                return;
            }
            Action action{id};
            if (!edit.command.empty()) action.command_edit = edit.command;
            admit(std::move(edit), std::move(action));
        }
        return;
    } else if (std::holds_alternative<input::EditorBlock>(intent) || std::holds_alternative<input::JigsawGenerate>(intent)) {
        // Everyone but an operator in creative mode is ignored without an
        // answer. The place of the block is not limited (structure_block).
        if (permission(p) < 2 || !creative || !client.avatar || bundle_.rules->id != portal_rules ||
            config_.chunk_projection != ChunkProjection::current) return;
        EditEditor edit{.player = p.key()};
        if (const auto* ask = std::get_if<input::JigsawGenerate>(&intent)) {
            edit.pos = block(ask->pos);
            edit.action = editor::Action::generate;
            edit.levels = std::clamp(ask->levels, 0, EditEditor::max_levels);
            edit.keep_jigsaws = ask->keep_jigsaws;
        } else {
            const auto& form = std::get<input::EditorBlock>(intent);
            edit.pos = block(form.pos);
            edit.action = form.action;
            edit.cell = form.cell;
            edit.refused_name = form.refused_name;
        }
        const auto cell = engine.block_entity(level, edit.pos);
        if (!cell || !*cell || !(**cell).editor) return;
        const auto& now = (**cell).editor;
        const auto* s = edit.cell.structure();
        const auto* j = edit.cell.jigsaw();
        if ((s && !now.structure()) || (!s && !now.jigsaw())) return;
        // The fields are saved as NBT strings, which hold less than a packet.
        if (j && !protocol::nbt::encodable(j->final_state)) return;
        if (j && std::get<input::EditorBlock>(intent).keep_joint) {
            auto next = *j;
            next.rollable = now.jigsaw()->rollable;
            edit.cell = editor::Record(std::move(next));
        } else if (s && edit.action == editor::Action::load && !s->name.empty() && config_.template_file &&
                   !engine.structure_templates().find(s->name)) {
            // Reading a file costs more than any other input. One that waits
            // for the tick already serves the later presses.
            auto offer = offers_.find(s->name);
            if (offer == offers_.end()) {
                if (offers_.size() >= max_offers) return;
                offer = offers_.emplace(s->name, config_.template_file(s->name)).first;
                if (offer->second) spend_work(client, 0, offer->second->bytes());
            }
            edit.offered = offer->second;
        }
        if (edit.valid()) {
            if (!reserve_edit(edit)) {
                if (s) offers_.erase(s->name);
                return;
            }
            Action action{id};
            if (s) action.editor_name = s->name.empty() ? edit.refused_name : s->name;
            admit(std::move(edit), std::move(action));
        }
        return;
    } else if (const auto* text = std::get_if<input::SignUpdate>(&intent)) {
        // Distance expiry belongs to the sign's own tick. A valid lock
        // can still authorize submission while world ticks are frozen.
        if (client.avatar && bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
            PlayerSignUpdate update{p.key(), block(text->pos), text->front, text->lines};
            if (update.valid() && reserve_payload(encoded_size(update, p.dimension))) admit(std::move(update), {id});
        }
        return;
    } else if (const auto* use = std::get_if<input::UseOn>(&intent)) {
        client.acknowledgements.push_back(use->sequence);
        const auto at = block(use->pos);
        const bool valid = use->face >= 0 && use->face < 6;
        const auto face = valid ? static_cast<Direction>(use->face) : Direction::up;
        const auto beside = at.relative(face);
        // The clicked block counts, not the one beside it.
        if (valid && !inside_border(level, at)) return;
        if (!valid || !allowed(at) || (use->hand != 0 && use->hand != 1) || guarded(at)) {
            correct(engine, out, id, at);
            if (valid) correct(engine, out, id, beside);
            return;
        }
        // A sneaking operator who holds something uses that instead.
        const bool uses_block = !p.sneaking || (client.tool(hand).empty() && client.tool(offhand_slot).empty());
        if (client.avatar && creative && uses_block && permission(p) >= 2 && bundle_.rules->id == portal_rules &&
            config_.chunk_projection == ChunkProjection::current) {
            const auto cell = engine.block_entity(level, at);
            if (cell && *cell && (**cell).program) {
                // Full command text belongs only to this editor. It is
                // neither a chunk field nor a broadcast on each pulse.
                out.send(id, wire_.block_entity_data(use->pos, 23,
                    server::command_block_data(*(**cell).program, bundle_.protocol)));
                correct(engine, out, id, at);
                correct(engine, out, id, beside);
                return;
            }
            if (cell && *cell && (**cell).editor) {
                // The client opens the window of a jigsaw block from what it
                // knows; a structure block is sent once more.
                const auto* fields = &(**cell).editor;
                if (prefix_)
                    if (const auto edited = prefix_->editors.find({level, at}); edited != prefix_->editors.end()) fields = &edited->second;
                if (fields->structure())
                    out.send(id, wire_.block_entity_data(use->pos, server::editor_type(*fields),
                                                         server::editor_data(*fields, bundle_.protocol)));
                correct(engine, out, id, at);
                correct(engine, out, id, beside);
                return;
            }
        }
        // Since the newest rules the shape decides, and any body counts
        // (gameplay's body_in_way).
        const auto free = [&](BlockPos b) {
            if (bundle_.rules->id == portal_rules) return true;
            for (auto other : nearby({b.x + 0.5, b.y + 0.5, b.z + 0.5}, 3.0, p.dimension)) {
                if (players_.at(other).profile.game_mode == 3) continue;
                const auto pos = players_.at(other).position;
                if (b.x + 1 > pos.x - 0.3 && b.x < pos.x + 0.3 && b.z + 1 > pos.z - 0.3 && b.z < pos.z + 0.3 &&
                    b.y + 1 > pos.y && b.y < pos.y + 1.8) return false;
            }
            return true;
        };
        const auto cursor = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.5f; };
        // A rotation can precede this use in the same input batch.
        const auto yaw = client.motion ? client.motion->yaw : p.yaw;
        const auto pitch = client.motion ? client.motion->pitch : p.pitch;
        const auto front = horizontal(yaw);
        const auto look = nearest(yaw, pitch);
        const auto mask = [](bool a, bool b) { return static_cast<std::uint8_t>((a ? 1 : 0) | (b ? 2 : 0)); };
        PlayerUse command{p.key(), use->hand ? offhand_slot : hand, at, face, front, look, p.sneaking, !creative,
                          mask(true, allowed(beside)), mask(free(at), free(beside)), cursor(use->cursor_x),
                          cursor(use->cursor_y), cursor(use->cursor_z), yaw};
        if (client.avatar && bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
            const auto& stack = client.tool(command.slot);
            command.cooling = client.avatar->cooling(stack);
            const bool frozen = ticking_.frozen && !ticking_.steps;
            if (stack.item == gameplay::items::brush && !command.cooling) {
                auto surface = engine.block(level, at).value_or(gameplay::blocks::air());
                if (prefix_) {
                    const auto prior = prefix_->blocks.find({level, at});
                    if (prior != prefix_->blocks.end()) surface = prior->second.state;
                }
                if (p.sneaking || gameplay::brushable(surface) || !gameplay::answers_click(surface)) {
                    // The click has its own result even if the next ray
                    // misses the block. Only strokes run on the frozen clock.
                    if (!frozen && command.survival && !client.avatar->use)
                        (void)commands_.admit(command, level);
                    start_brush(p, command.slot, engine);
                    correct(engine, out, id, at);
                    correct(engine, out, id, beside);
                    return;
                }
            }
            const bool scaffolding = !stack.empty() && stack.item == gameplay::items::scaffolding;
            const bool cart = !stack.empty() && (stack.item == gameplay::items::minecart ||
                stack.item == gameplay::items::hopper_minecart || stack.item == gameplay::items::chest_minecart ||
                stack.item == gameplay::items::furnace_minecart || stack.item == gameplay::items::tnt_minecart ||
                stack.item == gameplay::items::command_block_minecart);
            if (frozen || scaffolding || cart) {
                const bool plain = frozen && !stack.empty() && gameplay::plain_placement_item(stack.item);
                auto block = engine.block(level, at).value_or(gameplay::blocks::air());
                if (prefix_) {
                    const auto edit = prefix_->blocks.find({level, at});
                    if (edit != prefix_->blocks.end() && (plain || scaffolding || cart || gameplay::is_campfire(block) ||
                        gameplay::is_campfire(edit->second.state) || gameplay::is_sign(block) ||
                        gameplay::is_sign(edit->second.state) || gameplay::trial_cell::block(block) ||
                        gameplay::trial_cell::block(edit->second.state))) block = edit->second.state;
                }
                if (frozen && !command.cooling && view_.holding_lead(p.id, p.key())) {
                    if (const auto state = gameplay::physics::registry_state_of(block))
                        if (const auto cell = gameplay::registry::block_of(*state);
                            cell && gameplay::registry::block(*cell).name.ends_with("_fence")) {
                            admit(PlayerUseAnimal{p.key(), {}, static_cast<std::uint8_t>(use->hand), true,
                                                  p.sneaking, {}, at, false, true}, {id, {at, beside}});
                            return;
                        }
                }
                const bool interact = !p.sneaking || (client.tool(hand).empty() && client.tool(offhand_slot).empty());
                if (cart && block.is(gameplay::BlockType::rail)) {
                    command.cart_only = true;
                    if (stack.item == gameplay::items::furnace_minecart) command.cart_item = CartItem::furnace;
                    if (stack.item == gameplay::items::tnt_minecart) command.cart_item = CartItem::tnt;
                    if (stack.item == gameplay::items::command_block_minecart) command.cart_item = CartItem::command;
                } else if (scaffolding && (gameplay::scaffold::present(block) || (frozen && gameplay::frozen_plain_surface(block)))) {
                    command.scaffold_only = true;
                    command.scaffold_inside = use->inside;
                } else if (!frozen) {
                    // Other block interactions use the unrestricted command during a world tick.
                } else if (interact && !use->hand && gameplay::bell::strikeable(block, face, command.cursor_y)) {
                    command.ring_bell_only = true;
                } else if (interact && gameplay::is_sign(block)) {
                    // A second hanging sign can be a chain extension. Let
                    // the unrestricted placement path decide that geometry.
                    const auto* item = gameplay::items::info(stack.item);
                    command.sign_only = !(gameplay::hanging_sign(block) && !stack.empty() && item &&
                                          item->name.ends_with("_hanging_sign"));
                } else if (interact && !stack.empty() && !command.cooling && gameplay::trial_cell::block(block)) {
                    const auto cell = gameplay::trial_cell::read(block);
                    command.trial_egg_only = cell.kind == gameplay::trial_cell::Kind::spawner &&
                                             gameplay::spawn_egg_kind(stack.item).has_value();
                    command.vault_key_only = cell.kind == gameplay::trial_cell::Kind::vault &&
                                             cell.phase == gameplay::trial_cell::Phase::active;
                } else if (interact && gameplay::is_campfire(block)) {
                    command.cook_only = !command.cooling && !stack.empty() && config_.data &&
                        gameplay::campfire_recipe(config_.data->game.get(), stack.item);
                } else if (interact && gameplay::is_decorated_pot(block)) {
                    command.decorated_pot_only = true;
                } else if (interact && gameplay::flower_pot::contents(block)) {
                    command.flower_pot_only = true;
                } else if (const auto full = gameplay::jukebox_record(block); full && interact) {
                    const auto* game = config_.data ? config_.data->game.get() : nullptr;
                    command.jukebox_only = *full ? !use->hand : !command.cooling && !stack.empty() &&
                        game && game->jukebox_song && game->jukebox_song(stack).has_value();
                } else if (!stack.empty() && gameplay::frozen_plain_surface(block)) {
                    if (plain) {
                        auto target = engine.block(level, beside);
                        if (prefix_) {
                            const auto edit = prefix_->blocks.find({level, beside});
                            if (edit != prefix_->blocks.end()) target = edit->second.state;
                        }
                        if (target && gameplay::plain_placement_destination(stack.item, *target))
                            command.place_item = stack.item;
                    } else if (stack.item == gameplay::items::string || stack.item == gameplay::items::tripwire_hook) {
                        const auto target = engine.block(level, beside);
                        command.tripwire_only = target && target->is_air();
                    } else if (gameplay::sign_item(stack.item)) {
                        const auto target = engine.block(level, beside);
                        command.place_sign_only = target && target->is_air();
                    } else if (stack.item == gameplay::items::campfire || stack.item == gameplay::items::soul_campfire) {
                        const auto target = engine.block(level, beside);
                        command.place_campfire_only = target && target->is_air();
                    } else if (stack.item == gameplay::items::bell) {
                        const auto target = engine.block(level, beside);
                        command.mount_bell_only = target && target->is_air();
                    } else if (stack.item == gameplay::items::sponge || stack.item == gameplay::items::wet_sponge) {
                        const auto target = engine.block(level, beside);
                        command.sponge_only = target && target->is_air();
                    } else if (p.dimension == DimensionId::overworld && stack.item == gameplay::items::firework_rocket)
                        command.launch_only = true;
                }
            }
        }
        if (!avatars())
            client.hit = Client::Hit{engine.time(), command.slot, client.items[command.slot].item,
                                     {at, face, command.cursor_x, command.cursor_y, command.cursor_z}};
        // The rules read the stack when the use runs. It can differ from the one
        // known here, so the permission travels with the command.
        command.barred = bundle_.rules->id == portal_rules && creative && permission(p) < 2 && !command.restricted();
        admit(command, {id, {at, beside}});
        return;
    } else if (const auto* use = std::get_if<input::Use>(&intent)) {
        client.acknowledgements.push_back(use->sequence);
        const auto hit = std::exchange(client.hit, std::nullopt);
        if (pending || p.awaiting_position || (use->hand != 0 && use->hand != 1)) return;
        const auto slot = use->hand ? offhand_slot : hand;
        const auto& used = client.items[slot];
        const auto yaw = std::isfinite(use->yaw) ? std::fmod(use->yaw, 360.0f) : p.yaw;
        const auto pitch = std::isfinite(use->pitch) ? std::clamp(use->pitch, -90.0f, 90.0f) : p.pitch;
        if (used.item == gameplay::items::written_book) {
            if (avatars() && bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current &&
                !creative && p.profile.game_mode != 3 && (!ticking_.frozen || ticking_.steps))
                (void)commands_.admit(PlayerUseItem{p.key(), slot, eye(p, scale(p)), yaw, pitch, 4.5, true, {}, true, false, false,
                                                    spawn_guard(p, engine)}, p.dimension);
            out.send(id, wire_.open_book(use->hand));
            return;
        }
        static const auto knowledge = gameplay::items::by_name("minecraft:knowledge_book");
        if (knowledge && used.item == *knowledge) {
            learn_from_book(p, used, out);
            run_reward_functions(engine, out);
        }
        Action action{id};
        action.hand = slot;
        if (avatars()) {
            // The block packet cannot supply a target for a later use. The
            // current world, pose and held item are resolved in admission order.
            const auto admission = commands_.next_admission();
            const bool current = bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current;
            if (current)
                AvatarView::of(client.avatar).cooldowns.reserve(admission, client.tool(slot), ItemCooldown::Trigger::direct);
            const auto* data = config_.data ? config_.data->game.get() : nullptr;
            // Using a fish bucket on a block pours it even with a head-slot override.
            const bool fish = current && gameplay::fish_bucket_kind(client.tool(slot).item).has_value();
            const bool extra = current && !fish && bundle_.protocol == 772 &&
                               gameplay::equipment::extra_on_use(client.tool(slot), data).has_value();
            const bool equip = extra || (current && !fish && gameplay::equipment::on_use(client.tool(slot), data));
            admit(PlayerUseItem{p.key(), slot, eye(p, scale(p)), yaw, pitch, creative ? 5.0 : 4.5, !creative, {}, true, fish, extra,
                                current && !extra ? spawn_guard(p, engine) : std::nullopt},
                  std::move(action));
            if (!equip) return;

            // Mirror admission order, including earlier swaps in this batch.
            // An unknown hand or bag cell falls back to normal reconciliation.
            auto& projected = project_hands(id, admission);
            auto& known = projected.slots;
            auto slots = client.items;
            for (std::uint8_t i = 5; i < player_slots; ++i) {
                if (!known[i]) return;
                slots[i] = *known[i];
            }
            ItemStack overflow;
            auto other = projected.extra_equipment;
            std::uint8_t to{};
            if (extra) {
                const auto target = gameplay::equipment::swap_extra_on_use(
                    slots, other, slot, !creative, data, p.held, &overflow);
                if (!target) return;
                to = *target;
            } else {
                const auto target = gameplay::equipment::swap_on_use(slots, slot, !creative, data, p.held, &overflow);
                if (!target) return;
                to = gameplay::equipment::inventory_slot(*target, p.held);
            }
            auto& swap = AvatarView::of(client.avatar).equipment_uses[admission];
            swap.target = to;
            swap.full = slots[slot] != *known[slot];
            swap.overflow = !overflow.empty();
            const auto change = [&](std::uint8_t i) {
                if (slots[i] == *known[i]) return;
                swap.changes.push_back({i, *known[i], slots[i]});
                known[i] = slots[i];
                if (i >= hotbar_first) client.pending_wear.slots[i - hotbar_first] = {};
            };
            change(slot);
            if (extra) {
                const auto index = to - extra_equipment_first;
                swap.changes.push_back({to, projected.extra_equipment[index], other[index]});
                projected.extra_equipment = std::move(other);
            } else change(to);
            for (std::uint8_t i = 9; i < player_slots; ++i) change(i);
            return;
        }
        std::optional<BlockHit> target;
        if (hit && hit->slot == slot && hit->item == used.item && engine.time() - hit->tick <= 1 && allowed(hit->block.pos))
            target = hit->block;
        admit(PlayerUseItem{p.key(), slot, eye(p, scale(p)), yaw, pitch, reach(p), !creative, target}, std::move(action));
        return;
    }
    if (fallback) fallback(arrival, p, intent);
}

float Sessions::scale(const Player& p) const {
    const auto found = clients_.find(p.id);
    return found != clients_.end() && found->second.avatar ? found->second.avatar->scale() : 1.f;
}

bool Sessions::pickup(ConnId id, const gameplay::Entity& entity) {
    const auto* p = find(id);
    if (!p || p->awaiting_position || !view_.network_id(id, {p->dimension, entity.id})) return false;
    const auto& c = clients_.at(id);
    if (c.correction || c.moving) return false;
    const bool orb = entity.kind == gameplay::EntityKind::experience_orb;
    const bool arrow = entity.kind == gameplay::EntityKind::arrow;
    const bool spear = entity.kind == gameplay::EntityKind::trident;
    const auto selected = static_cast<std::uint8_t>(hotbar_first + p->held);
    if (arrow || spear) {
        if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) return false;
        if (spear) {
            const auto& t = entity.trident();
            if ((!t.ownerless && t.owner != p->key()) || !t.pickup || (t.pickup == 2 && p->profile.game_mode != 1) ||
                t.shake || (!t.returning && !t.in_ground)) return false;
        } else {
            const auto& payload = entity.arrow();
            if (!payload.shot || payload.shot->pickup_disabled || !payload.in_ground || payload.shot->shake ||
                (payload.shot->creative_only && p->profile.game_mode != 1)) return false;
        }
        if (!c.avatar || !c.avatar->previous || c.avatar->respawning) return false;
        const gameplay::player::Pose pose{c.avatar->forced_pose, p->sneaking, c.avatar->scale()};
        const auto current = c.avatar->previous->sleeping_at ? gameplay::player::Stance{2} : pose.id();
        if (!gameplay::in_arrow_pickup_range(p->position, current, entity.position)) return false;
    } else {
        if (!orb && (entity.kind != gameplay::EntityKind::item || entity.item().pickup_delay > 0)) return false;
        if (const auto owner = entity.item_owner(); owner && *owner != p->key()) return false;
        const auto pos = entity.position;
        const double width = orb ? 0.5 : 0.25;
        const auto size = scale(*p);
        const auto side = gameplay::player::tall(0.3, {0, size}) + 1 + width / 2;
        if (std::abs(pos.x - p->position.x) >= side || std::abs(pos.z - p->position.z) >= side ||
            pos.y + width <= p->position.y - 0.5 || pos.y >= p->position.y + gameplay::player::tall(1.8, {0, size}) + 0.5) return false;
        // A queued pickup reserves the drop for this turn. Leave it for
        // the next viewer if even a partial insertion cannot fit.
        if (!orb && p->profile.game_mode != 1) {
            gameplay::PlayerInventory inventory{};
            inventory.slots = c.items;
            if (!gameplay::detail::player_has_room(inventory, entity.item().stack, selected)) return false;
        }
    }
    Action action{id, {}, entity.id, orb || arrow || spear ? 1 : entity.item().stack.count};
    action.orb = orb;
    admit(PickUp{p->key(), entity.id, selected, p->profile.game_mode == 1}, std::move(action));
    return true;
}

std::optional<BlockHit> Sessions::brush_target(const Player& p, const runtime::Engine& engine) const {
    const auto& client = clients_.at(p.id);
    const auto& motion = client.motion;
    auto origin = eye(p, scale(p));
    if (motion) origin = {motion->position.x, motion->position.y + gameplay::player::tall(p.sneaking ? 1.27 : 1.62, scale(p)), motion->position.z};
    const auto hit = gameplay::detail::brush_hit(origin, motion ? motion->yaw : p.yaw, motion ? motion->pitch : p.pitch,
        p.profile.game_mode == 1 ? 5. : 4.5, bundle_, [&](BlockPos pos) {
            if (!bundle_.shape(p.dimension).contains_y(pos.y)) return gameplay::blocks::air();
            if (!view_.columns().watching(p.id, {p.dimension, chunk_of(pos)}))
                return gameplay::BlockState::unloaded_sentinel();
            if (prefix_) {
                const auto prior = prefix_->blocks.find({p.dimension, pos});
                if (prior != prefix_->blocks.end()) return prior->second.state;
            }
            return engine.block(p.dimension, pos).value_or(gameplay::BlockState::unloaded_sentinel());
        });
    if (!hit) return {};
    const Vec3 delta{hit->pos.x + static_cast<double>(hit->cursor_x) - origin.x,
                     hit->pos.y + static_cast<double>(hit->cursor_y) - origin.y,
                     hit->pos.z + static_cast<double>(hit->cursor_z) - origin.z};
    if (view_.obstructs_brush(p.id, engine, origin, delta)) return {};
    for (auto id : nearby(origin, 8, p.dimension)) if (id != p.id) {
        const auto& peer = players_.at(id);
        if (peer.profile.game_mode == 3) continue;
        const auto& avatar = clients_.at(id).avatar;
        const gameplay::player::Pose pose{avatar ? avatar->forced_pose : 0, peer.sneaking, scale(peer)};
        if (gameplay::detail::segment_entry(origin, delta, gameplay::player::body(peer.position, pose.id()), .1)) return {};
    }
    return hit;
}

void Sessions::start_brush(const Player& p, std::uint8_t slot, const runtime::Engine& engine) {
    auto& client = clients_.at(p.id);
    auto& a = *client.avatar;
    const auto& tool = client.tool(slot);
    if (a.use || !a.previous || a.previous->living.dead || a.previous->sleeping_at || a.previous->awaiting_credits ||
        a.respawning || client.correction || client.awaiting_resume || p.awaiting_position || p.profile.game_mode == 3 ||
        tool.item != gameplay::items::brush || a.cooling(tool) || !brush_target(p, engine)) return;
    a.use.emplace(AvatarView::Use{tool, slot, 200, 200, false});
    a.hand_dirty = true;
}

void Sessions::brush_turn(const Player& p, const runtime::Engine& engine) {
    const auto& client = clients_.at(p.id);
    auto& a = *client.avatar;
    const auto& use = *a.use;
    if (p.profile.game_mode == 3 || client.correction || p.awaiting_position || client.awaiting_resume ||
        (use.slot != offhand_slot && use.slot != hotbar_first + p.held) ||
        client.tool(use.slot).item != gameplay::items::brush || a.cooling(client.tool(use.slot)))
        return a.release_hand();
    const auto hit = brush_target(p, engine);
    if (!hit) return a.release_hand();
    // A 200-turn use strikes on the fifth turn, then every ten. The
    // player clock also advances while world time is frozen.
    if ((use.ticks - use.left) % 10 != 4 || use.left == use.last_brush || !commands_.can_admit(1)) return;
    const auto yaw = std::fmod(client.motion ? client.motion->yaw : p.yaw, 360.f);
    const auto pitch = client.motion ? client.motion->pitch : p.pitch;
    const auto front = horizontal(yaw);
    PlayerUse stroke{p.key(), use.slot, hit->pos, hit->face, front, nearest(yaw, pitch), p.sneaking, p.profile.game_mode != 1,
                     1, 0, hit->cursor_x, hit->cursor_y, hit->cursor_z, yaw};
    stroke.brush_only = true;
    a.use->last_brush = use.left;
    admit(stroke, {p.id});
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
            auto& a = *clients_.at(id).avatar;
            // Each tick on the death screen counts once. Those a full queue
            // refuses are counted as soon as there is room.
            if (bundle_.rules->id == portal_rules && !a.respawning && a.previous && a.previous->living.dead) {
                for (++a.death_turns; a.death_turns && commands_.can_admit(1); --a.death_turns)
                    (void)commands_.admit(PlayerStatistic{p.key(), StatisticAction::death_screen}, p.dimension);
            } else a.death_turns = 0;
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
            if (!state || state->is(gameplay::BlockType::air) || !reachable(p, at, scale(p)) || p.awaiting_position ||
                !view_.columns().watching(id, {level, chunk_of(at)})) {
                request.reset();
            } else if (const auto progress = dig_progress(p, *state, engine); !progress) {
                request.reset();
            } else if (commands_.can_admit(1) && *progress * static_cast<float>(engine.time() - request->start + 1) >= 1) {
                const auto hand = static_cast<std::uint8_t>(hotbar_first + p.held);
                admit(PlayerBreak{p.key(), at, true, hand}, {id, {at}}, *state);
                const auto stage = dig_stage_after(*progress, engine.time() - request->start + 1);
                if (stage != request->stage) dug_.push_back({id, at, stage});
                request.reset();
            }
        }
        if (!commands_.can_admit(1)) continue;
        // The largest pickup reach is just over 1.55 blocks horizontally.
        // Keep the visible network order when only part of the queue is free.
        const auto center = block_of({p.position.x, 0, p.position.z});
        const auto around = 2 + static_cast<std::int32_t>(std::max(0.f, std::ceil(.3f * (scale(p) - 1))));
        // During a frozen prefix the engine may still have an open tick.
        // Keep the original visible-only reads until that tick closes.
        if (const auto nearby = prefix_ ? std::nullopt : engine.entities_near(level, center, around)) {
            using Candidate = std::pair<std::int32_t, const gameplay::Entity*>;
            std::vector<Candidate> visible;
            for (const auto* e : *nearby)
                if (const auto number = view_.network_id(id, {level, e->id})) visible.emplace_back(*number, e);
            std::ranges::sort(visible, {}, &Candidate::first);
            for (const auto& [number, e] : visible) {
                if (!commands_.can_admit(1)) break;
                if (!taken.contains({level, e->id}) && pickup(id, *e)) taken.emplace(level, e->id);
            }
            continue;
        }
        for (auto entity : view_.visible(id)) {
            if (!commands_.can_admit(1)) break;
            if (taken.contains({level, entity})) continue;
            if (auto value = engine.entity(level, entity); value && pickup(id, *value)) taken.emplace(level, entity);
        }
    }
    prepare_border();
    prepare_tick();
}

} // namespace circuit::view
