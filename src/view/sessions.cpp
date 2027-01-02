// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "../gameplay/spawn_ground.hpp"
#include "command_echo.hpp"
#include "../server/access.hpp"
#include "../server/access_command.hpp"
#include "../gameplay/entity_travel.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/shifted_shapes.hpp>
#include <numbers>
#include "player_level.hpp"
#include "respawn.hpp"
#include "avatar.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "command_help.hpp"
#include "../server/refusal.hpp"
#include "../server/signed_chat.hpp"
#include <circuit/auth/chat_key.hpp>
#include "../server/server_data.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/light.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/protocol/framing.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace circuit::view {
using namespace contracts;
using net::ConnId;

namespace {
constexpr auto level = DimensionId::overworld;
constexpr std::int32_t first_legacy_entity = 2;
constexpr std::int32_t initial_position = 1;
constexpr std::uint8_t hat_layer = 0x40;

std::optional<protocol::Uuid> player_uuid(const std::string& text) {
    if (text.size() != 36) return std::nullopt;
    auto compact = text;
    std::erase(compact, '-');
    if (compact.size() != 32) return std::nullopt;
    protocol::Uuid uuid;
    const auto* start = compact.data();
    const auto high = std::from_chars(start, start + 16, uuid.high, 16);
    const auto low = std::from_chars(start + 16, start + 32, uuid.low, 16);
    if (high.ec != std::errc{} || low.ec != std::errc{} || uuid == protocol::Uuid{} || uuid.text() != text)
        return std::nullopt;
    return uuid;
}

PlayerKey key(const Sessions::Player& player) { return {player.profile.uuid.high, player.profile.uuid.low}; }

void arrival_weather(const server::Wire& wire, const Sessions::Player& p, const gameplay::Weather& weather, net::Outbox& out) {
    if (p.dimension != level || !weather.rain_visible()) return;
    out.send(p.id, wire.game_event(1, 0));
    out.send(p.id, wire.game_event(7, weather.rain_level));
    out.send(p.id, wire.game_event(8, weather.thunder_level));
}

bool valid_position(Vec3 pos) { return within_border(pos) && std::abs(pos.y) <= 4096; }
Vec3 nearest_valid(Vec3 pos) {
    constexpr double edge = contracts::world_border - 1;
    return {std::clamp(pos.x, -edge, edge), std::clamp(pos.y, -4096., 4096.), std::clamp(pos.z, -edge, edge)};
}

std::uint8_t camera_radius(int preference, std::uint8_t cap) {
    return static_cast<std::uint8_t>(std::clamp(preference, 2, static_cast<int>(cap)));
}

// Both player tickets propagate two levels beyond their nominal radius.
// Test the full reach before removing the old tickets on a move.
bool fits_tickets(Vec3 pos, const Sessions::Config& config) {
    if (!valid_position(pos)) return false;
    constexpr auto edge = world_border / 16;
    const auto bound = edge - std::max(config.view_distance, config.simulation_distance) - 2;
    const auto center = chunk_of(block_of(pos));
    return center.x >= -bound && center.x < bound && center.z >= -bound && center.z < bound;
}

// Never leave just one half of a ticket pair pending on capacity failure.
void submit(CommandQueue& queue, DimensionId world, std::initializer_list<CommandBody> group) {
    auto first = queue.next_admission();
    for (const auto& body : group) {
        if (queue.admit(body, world)) continue;
        while (first < queue.next_admission()) queue.cancel(first++);
        throw std::overflow_error("session command admission failed");
    }
}
} // namespace

Sessions::Sessions(const VersionBundle& bundle, Config config, CommandQueue& commands)
    : bundle_(bundle), tables_(*protocol::ContentTables::for_protocol(bundle.protocol)),
      mapping_(*evidence::ContentMapping::for_game_version(bundle.schema.content_release)),
      config_(std::move(config)), commands_(commands),
      wire_(config_.data ? server::Wire(bundle.protocol, config_.data->components) : server::Wire(bundle.protocol)),
      view_(bundle, first_legacy_entity, config_.soft_limit, config_.data ? &config_.data->registries : nullptr,
            config_.chunk_projection, config_.flat_biome, config_.void_preset, config_.biomes, config_.stored_biomes,
            config_.data ? config_.data->game.get() : nullptr),
      dimension_type_(server::registry_index(config_.data ? config_.data->registries : *server::synced_registries(bundle.protocol),
                                             "minecraft:dimension_type", "minecraft:overworld").value()),
      next_ticket_(config_.first_ticket) {
    latency_told_ = Clock::time_point::min();
    if (config_.chunk_feedback) view_.pace_chunks();
    if (config_.keep_alive_interval.count() <= 0 || config_.keep_alive_timeout.count() <= 0 ||
        (difficulty_ && *difficulty_ > max_difficulty) ||
        (config_.host_rules.hardcore && (difficulty_ != max_difficulty || !bundle.rules || bundle.rules->id != portal_rules)) ||
        (config_.verified_only && config_.allow_local_commands) ||
        (config_.secure_chat && (!config_.verified_only || !config_.chat_trust)) ||
        !config_.spawn || (config_.initial_game_mode == 3 && (!bundle.rules || bundle.rules->id != portal_rules)) ||
        (config_.force_game_mode && (!bundle.rules || bundle.rules->id != portal_rules ||
                                     config_.chunk_projection != ChunkProjection::current)) ||
        !valid_player_mode(config_.initial_game_mode, bundle.rules && bundle.rules->id == portal_rules) ||
        config_.max_players < 0 || config_.view_distance < 2 ||
        config_.view_distance > bundle.limits.max_ticket_radius ||
        config_.simulation_distance > bundle.limits.max_simulation_distance ||
        std::max(config_.view_distance, config_.simulation_distance) + 2 > bundle.limits.max_load_radius)
        throw std::invalid_argument("invalid session configuration");
    if (config_.broadcast_range < 10 || config_.broadcast_range > 1000 || config_.spawn_protection < 0)
        throw std::invalid_argument("invalid session range");
    view_.broadcast_range(config_.broadcast_range);
    if (bundle.rules && bundle.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
        scores_.emplace(bundle.protocol, gameplay::Scoreboard::Image{});
    if (config_.presentation_fault) {
        const auto part = [this](const std::exception& e, std::string_view name) { return tolerate(e, name); };
        wire_.tolerate(part);
        view_.tolerate(part);
        view_.recover([this](const std::exception& e, ConnId, const gameplay::Entity& body) {
            return recover(e, std::format("the appearance of {}", gameplay::entity_kind_name(body.kind)));
        });
    }
    if (config_.motd && config_.chunk_projection == ChunkProjection::current)
        server_data_ = wire_.server_data(*config_.motd);
    const auto* game = config_.data ? config_.data->game.get() : nullptr;
    const auto wear = [](const auto& entry) { return !entry.second.item_damage.empty(); };
    if (!game || !game->enchantments_of || std::ranges::none_of(game->enchantment_effects, wear)) config_.tool_seed.reset();
    else if (!config_.tool_seed) {
        std::random_device source;
        config_.tool_seed = std::uniform_int_distribution<std::uint64_t>{}(source);
    }
}

const Sessions::Player* Sessions::find(ConnId id) const {
    const auto it = players_.find(id);
    return it == players_.end() ? nullptr : &it->second;
}

std::shared_ptr<const net::PlayerListing> Sessions::refresh_listing(std::mt19937& random, Clock::time_point now) {
    // Joins and departures invalidate the cache even when the count
    // stays the same. An ordinary preference change takes effect at the
    // next refresh, independently of simulation ticks.
    const bool show = !config_.hide_online_players && !players_.empty();
    if (listed_at_ && (!show || now - *listed_at_ < std::chrono::seconds(5))) return {};

    auto listing = std::make_shared<net::PlayerListing>();
    listing->online = static_cast<std::uint32_t>(players_.size());
    if (show) {
        const auto count = std::min<std::size_t>(12, listing_order_.size());
        const auto first = std::uniform_int_distribution<std::size_t>(0, listing_order_.size() - count)(random);
        if (config_.query_enabled) {
            listing->query_names.reserve(listing_order_.size());
            for (auto id : listing_order_) {
                const auto& player = players_.at(id);
                if (player.allow_server_listings) listing->query_names.push_back(player.profile.name);
            }
        }
        listing->sample.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& player = players_.at(listing_order_[first + i]);
            auto& entry = listing->sample.emplace_back();
            if (player.allow_server_listings) entry.emplace(player.profile.uuid, player.profile.name);
        }
        std::shuffle(listing->sample.begin(), listing->sample.end(), random);
    }
    listed_at_ = now;
    return listing;
}

void Sessions::tickets(const Player& p, ChunkPos center, bool moving) {
    const AddTicket load{p.ticket, center, config_.view_distance, TicketType::player_loading, 31};
    const AddTicket simulation{p.ticket + 1, center, 0, TicketType::player_simulation,
                               static_cast<std::uint8_t>(31 - config_.simulation_distance)};
    if (moving) submit(commands_, p.dimension, {RemoveTicket{p.ticket}, RemoveTicket{p.ticket + 1}, load, simulation});
    else submit(commands_, p.dimension, {load, simulation});
}

void Sessions::leave(ConnId id, net::Outbox& out) {
    std::erase_if(waiting_joins_, [&](const auto& late) { return late.id == id; });
    auto it = players_.find(id);
    if (it == players_.end()) return;
    const auto& p = it->second;
    std::vector<CommandBody> group;
    if (clients_.at(id).initialized) {
        const auto [position, velocity] = throw_from(p);
        const auto& w = clients_.at(id).window;
        group.push_back(CloseContainer{p.key(), position, velocity, true, w ? w->location() : std::nullopt});
        if (bundle_.rules->id == portal_rules) group.push_back(PlayerStatistic{p.key(), StatisticAction::leave});
    }
    group.push_back(RemoveTicket{p.ticket});
    group.push_back(RemoveTicket{p.ticket + 1});
    group.push_back(PlayerPresence{key(p), {}, false, false});
    release(p.dimension, std::move(group));
    const auto uuid = p.profile.uuid;
    if (avatars()) {
        const auto& client = clients_.at(id);
        if (client.avatar && !client.avatar->known.empty()) known_attributes_[uuid] = client.avatar->known;
        const bool moving = client.motion || client.awaiting_resume || (client.avatar && client.avatar->fruit);
        const bool respawning = client.avatar && client.avatar->respawning && !client.avatar->waiting_for_spawn;
        departures_[uuid] = {p.held, static_cast<std::uint8_t>(p.profile.game_mode), moving, client.transfer || respawning};
    }
    park_book(uuid);
    online_.erase(uuid);
    view_.leave(id);
    relocate(p, std::nullopt);
    changed_world_.erase(id);
    departed_.erase(id);
    for (const auto& [subject, _] : clients_.at(id).others)
        if (auto old = followers_.find(subject); old != followers_.end()) old->second.erase(id);
    followers_.erase(id);
    clients_.erase(id);
    moved_.erase(id);
    resized_.erase(id);
    for (auto& [peer, other] : clients_)
        if (const auto it = other.others.find(id); it != other.others.end()) {
            out.send(peer, wire_.remove_entities({it->second}));
            other.others.erase(it);
        }
    if (wire_.protocol() == 772 && !server_data_.empty()) retire_waypoints(p, false, out);
    const bool announce = avatars() || config_.data;
    const auto farewell = presence(p, "multiplayer.player.left");
    players_.erase(it);
    std::erase(listing_order_, id);
    listed_at_.reset();
    const auto removed = wire_.player_info_remove({uuid});
    for (const auto& [other, _] : players_) out.send(other, removed);
    if (announce) broadcast(farewell, out);
}

// The first spectator that a hardcore world takes back turns off the chunks
// of spectators. A full queue delays the change until there is room.
void Sessions::retire(Player& p) {
    if (!commands_.can_admit(1)) return;
    clients_.at(p.id).avatar->retiring = false;
    if (!rule_set("spectatorsGenerateChunks")) return;
    const SetGameRule rule{"spectatorsGenerateChunks", 0};
    commands_.admit(rule).value();
    gameplay::set_game_rule(bundle_, game_rules_, rule);
}

// A world spawn outside the border gives way to the middle of the border, on
// the surface there. Both official servers tell clients the same place, with
// the lowest height while its column is not loaded.
Sessions::Landing Sessions::world_home(Vec3 home, const runtime::Engine& engine) {
    if (inside_border(level, block_of(home))) return {home};
    const auto center = block_of({border_.x, 0, border_.z});
    const auto& shape = bundle_.world;
    Vec3 feet{center.x + .5, static_cast<double>(shape.min_y), center.z + .5};
    if (!fits_tickets(feet, config_)) return {home};
    for (auto y = shape.min_y + shape.height - 1; y >= shape.min_y; --y) {
        const auto state = engine.block(level, {center.x, y, center.z});
        if (!state) return {feet, false};
        if (!gameplay::motion_blocking(*state)) continue;
        feet.y = y + 1;
        break;
    }
    return {feet};
}

bool Sessions::load_landing(const Landing& place) {
    if (next_ticket_ >= INT32_MAX) return false;
    const AddTicket load{static_cast<std::uint32_t>(next_ticket_), chunk_of(block_of(place.feet)), 0, TicketType::post_teleport, 32, 5};
    if (!commands_.admit(load, level)) return false;
    ++next_ticket_;
    return true;
}

// Draw from the same bounded square for new bodies and respawns. The
// resolved position is recorded in the command, so replay never draws.
Vec3 Sessions::spawn_point(Vec3 home, const runtime::Engine& engine) {
    if (!valid_position(home)) return home;
    const auto point = gameplay::detail::spawn_ground::landing(
        bundle_.world, bundle_.schema.content_release, block_of(home), spawn_radius_, edges(border_, level),
        [&](BlockPos p) { return engine.block(level, p); },
        [&](std::uint32_t count) { return spawn_rng_.bounded(count); });
    return fits_tickets(point, config_) ? point : home;
}

void Sessions::ticking(Ticking state, TickNotice notice, net::Outbox& out) {
    if (!(state.rate >= 1 && state.rate <= 10000) || state.steps > INT32_MAX || (state.steps && !state.frozen))
        throw std::invalid_argument("invalid tick state");
    const auto previous = std::exchange(ticking_, state);
    if (notice == TickNotice::none || server_data_.empty() || clients_.empty()) return;
    const auto send = [&](const net::Bytes& packet) {
        const auto frame = out.share(packet);
        for (const auto& [id, client] : clients_)
            if (client.live_settings) out.send(id, frame);
    };
    // A stop is explicit. Completing the last natural step is silent.
    if (notice == TickNotice::steps || (previous.steps && !state.steps))
        send(wire_.ticking_step(state.steps));
    if (notice == TickNotice::state) send(wire_.ticking_state(state.rate, state.frozen));
}

void Sessions::send_ticking(ConnId id, net::Outbox& out) const {
    out.send(id, wire_.ticking_state(ticking_.rate, ticking_.frozen));
    out.send(id, wire_.ticking_step(ticking_.steps));
}

void Sessions::send_settings(const Player& p, bool live, net::Outbox& out) const {
    if (!live && difficulty_) out.send(p.id, difficulty_packet());
    permission_update(p, out, live || config_.allow_local_commands || permission(p));
}

void Sessions::publish_world_spawn(const SetWorldSpawn& home, net::Outbox& out) {
    if (published_spawn_ == home) return;
    published_spawn_ = home;
    const auto pos = home.position;
    const Vec3 feet{pos.x + .5, static_cast<double>(pos.y), pos.z + .5};
    config_.spawn_angle = home.angle;
    for (const auto& [id, player] : players_) {
        auto& client = clients_.at(id);
        if (client.announced_spawn == home) continue;
        client.announced_spawn = home;
        client.world_spawn_column = chunk_of(pos);
        if (client.avatar) {
            auto& destination = AvatarView::of(client.avatar).spawn;
            if (fits_tickets(feet, config_)) destination = feet;
            else destination.reset();
        }
        if (player.dimension == level) out.send(id, wire_.spawn_position({pos.x, pos.y, pos.z}, home.angle));
    }
}

void Sessions::join(ConnId id, net::JoinRequest request, net::Outbox& out, const runtime::Engine* engine, int waited) {
    if (!waited) {
        const auto slot = std::pair{id.reactor, id.slot};
        if (const auto it = latest_.find(slot); it != latest_.end()) {
            if (id.generation <= it->second) return;
            leave({id.reactor, id.slot, it->second}, out);
        }
        latest_[slot] = id.generation;
    }
    const auto& identity = request.identity;
    if (config_.verified_only && !identity.verified) {
        out.kick(id, "Unverified player profile");
        return;
    }
    const auto uuid = player_uuid(identity.uuid);
    if (!uuid || request.main_hand > 1 || request.chat_visibility > 2 || request.peer->protocol() != wire_.protocol() ||
        !valid_registry_layout(request.registry_layout)) {
        out.kick(id, "Invalid play session");
        return;
    }
    if (!view_.columns().supports(request.registry_layout)) {
        out.kick(id, "Client registry cannot represent this world's biome");
        return;
    }
    if (config_.entity_occupied && config_.entity_occupied(*uuid)) {
        out.kick(id, "Player UUID belongs to a world entity");
        return;
    }
    const auto duplicate = online_.find(*uuid);
    // The tickets, body, mode and name of this login follow the departure of
    // the session it replaces, and every departure that still waits for room.
    // Structure blocks keep their placer's name even with command blocks
    // disabled. Commands and the loot tables of data packs use it for scores.
    const bool named = avatars() && bundle_.rules->id == portal_rules &&
                       (config_.command_blocks || config_.template_file || (config_.data && config_.data->packs));
    const auto arrival = (avatars() ? 4u : 2u) + named;
    const auto departure = duplicate == online_.end() ? 0u : bundle_.rules->id == portal_rules ? 5u : 4u;
    if (!releases_.empty() || !commands_.can_admit(arrival + departure)) {
        out.kick(id, "The server is busy");
        return;
    }
    const bool full = duplicate == online_.end() && players_.size() >= static_cast<std::size_t>(config_.max_players);
    if (config_.access) {
        const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
        // The login read the same lists. Only a change since then gets here.
        const bool allow_operator = identity.verified || config_.local_operators;
        if (const auto why = config_.access->refusal(*uuid, request.remote_address, full, now, allow_operator)) {
            out.kick(id, why->why == server::access::Denial::banned_player ? "translate:multiplayer.disconnect.banned" :
                         why->why == server::access::Denial::banned_address ? "translate:multiplayer.disconnect.ip_banned" :
                         "translate:" + std::string(why->key()));
            return;
        }
    } else if (full) {
        out.kick(id, "translate:multiplayer.disconnect.server_full");
        return;
    }
    const bool synchronize = engine && (avatars() || config_.data);
    const auto inventory = synchronize ? inventory_at(*engine, {uuid->high, uuid->low}) : std::nullopt;
    std::optional<gameplay::PlayerAvatar> saved;
    if (avatars()) {
        if (inventory) saved = inventory->avatar;
        // The fallback sends just the Overworld type, at local index zero.
        if (saved && (!projects(saved->dimension) ||
                      (saved->dimension != level && request.registry_layout == net::RegistryLayout::minimal))) {
            out.kick(id, "This saved player needs a dimension transfer");
            return;
        }
    }
    auto home = config_.spawn(identity);
    const auto override = engine ? engine->globals().world_spawn : std::nullopt;
    if (override) {
        const auto pos = override->position;
        home = {pos.x + .5, static_cast<double>(pos.y), pos.z + .5};
        config_.spawn_angle = override->angle;
    }
    const auto shared = engine ? world_home(home, *engine) : Landing{home};
    if (!shared.loaded && avatars() && !saved && waited < max_landing_turns && next_ticket_ < INT32_MAX - 2) {
        // Its height is known once the column in the middle of the border is.
        if (!waited && load_landing(shared)) {
            waiting_joins_.push_back({id, std::move(request), 1});
            return;
        }
        if (waited) {
            waiting_joins_.push_back({id, std::move(request), waited + 1});
            return;
        }
    }
    const auto landing = shared.loaded ? shared.feet : home;
    const auto spawn = saved ? saved->position : engine && avatars() ? spawn_point(landing, *engine) : home;
    const auto radius = camera_radius(request.view_distance, config_.view_distance);
    if (!fits_tickets(spawn, config_)) {
        out.kick(id, "Invalid session spawn");
        return;
    }
    // Leave a representable next ticket in the signed checkpoint field.
    if (next_ticket_ > INT32_MAX - 2) {
        out.kick(id, "Player ticket IDs exhausted");
        return;
    }
    if (duplicate != online_.end()) {
        const auto former = duplicate->second;
        out.kick(former, "translate:multiplayer.disconnect.duplicate_login");
        leave(former, out);
    }
    const auto previous = departures_.find(*uuid);
    if (previous != departures_.end() && previous->second.changing_body) {
        // A pending respawn or transfer can change both the dimension and
        // whether a presence is needed. Resume only from its committed result.
        waiting_joins_.push_back({id, std::move(request), 1, engine->time()});
        return;
    }
    auto mode = previous != departures_.end() ? previous->second.mode : saved ? saved->game_mode : config_.initial_game_mode;
    if (engine && bundle_.rules->id == portal_rules &&
        (config_.force_game_mode || (!saved && previous == departures_.end()))) {
        // Login sees earlier writes in this admission batch.
        // Reading the queue directly also covers cancellation and avoids
        // retaining an override after the simulation has drained it.
        mode = engine->globals().default_game_mode.value_or(config_.initial_game_mode);
        (void)commands_.all_pending([&](auto, const CommandBody& body, auto) {
            if (const auto* change = contracts::get_if<SetDefaultGameMode>(&body)) mode = change->mode;
            return true;
        });
    }
    Player p{id, {*uuid, identity.name, {}, mode}, identity.verified, std::move(request.locale), radius,
             request.skin_parts, request.main_hand, request.allow_server_listings, spawn,
             static_cast<std::uint32_t>(next_ticket_)};
    if (saved) p.dimension = saved->dimension;
    p.chat_visibility = request.chat_visibility;
    p.remote_address = std::move(request.remote_address);
    p.profile.show_hat = (p.skin_parts & hat_layer) != 0;
    for (auto& property : request.identity.properties)
        p.profile.properties.push_back({std::move(property.name), std::move(property.value), std::move(property.signature)});
    tickets(p, chunk_of(block_of(spawn)), false);
    next_ticket_ += 2;
    Client client{now_};
    client.active = now_;
    if (config_.verified_only) client.conversation = std::make_unique<Client::Conversation>();
    // A returning player may be far from the world's start ticket.
    if (within_border(home)) client.world_spawn_column = chunk_of(block_of({home.x, 0, home.z}));
    client.announced_spawn = override;
    if (avatars()) {
        p.number = view_.allocate_shared();
        if (fits_tickets(home, config_)) AvatarView::of(client.avatar).spawn = home;
        if (saved) {
            auto& a = AvatarView::of(client.avatar);
            a.returning = true;
            // A forced switch from spectator to creative also retains flight.
            a.flying = bundle_.rules->id == portal_rules && mode == 1 &&
                       (inventory->profile.flying || saved->game_mode == 3);
            if (auto past = known_attributes_.extract(*uuid)) a.known = std::move(past.mapped());
            p.held = saved->held;
            p.yaw = std::fmod(saved->yaw, 360.0f);
            p.pitch = saved->pitch;
        }
        // A reconnect in the same prefix still sees the old snapshot.
        // Apply its slot after the earlier generation's commands and
        // obtain the actual coordinates from the simulation at publish.
        if (previous != departures_.end()) {
            p.held = previous->second.held;
            client.awaiting_resume = previous->second.movement;
        }
        const PlayerMode selection{key(p), mode, mode == 2 && !config_.force_game_mode, config_.force_game_mode};
        if (saved && (saved->living.dead || saved->awaiting_credits)) {
            // A forced mode takes effect now. Only the client's own respawn
            // request can put this player back into the world.
            if (config_.force_game_mode) submit(commands_, p.dimension, {selection});
        } else if (saved || previous != departures_.end()) {
            const PlayerResume resume{key(p), p.held};
            if (config_.force_game_mode) submit(commands_, p.dimension, {resume, selection});
            else submit(commands_, p.dimension, {resume});
        } else submit(commands_, p.dimension, {PlayerPresence{key(p), spawn, mode == 3, true, p.held}, selection});
        if (named) submit(commands_, p.dimension, {BindPlayerName{key(p), p.profile.name}});
        p.presence_dirty = false;
        if (!saved || (!saved->living.dead && !saved->awaiting_credits)) await_client(p);
        p.loading_kept = saved && saved->loading;
    }

    const auto overworld = request.registry_layout == net::RegistryLayout::standard ? dimension_type_ : 0;
    auto login = player_level(bundle_, config_, overworld, p, saved ? &*saved : nullptr);
    if (config_.chunk_projection == ChunkProjection::current) {
        login.reduced_debug_info = rule_set("reducedDebugInfo");
        login.respawn_screen = !rule_set("doImmediateRespawn");
        login.limited_crafting = rule_set("doLimitedCrafting");
    }
    out.send(id, wire_.join_game(login));
    // Deliver the new player's identity before introducing the body to
    // clients already tracking its column.
    if (avatars() && !players_.empty()) out.flush();
    // Synchronized connections start the teleport before the shared world
    // spawn. First-generation recordings put it after the camera center.
    const bool current = synchronize && config_.chunk_projection == ChunkProjection::current;
    client.live_settings = current && !server_data_.empty();
    if (client.live_settings && difficulty_) out.send(id, difficulty_packet());
    const auto teleport = wire_.player_position(initial_position, spawn, p.yaw, p.pitch);
    const auto roster = [&] {
        std::vector<server::PlayerListEntry> entries;
        entries.reserve(players_.size() + !current);
        const bool initialize = current && current_roster(p, client.live_settings);
        bool initialize_all = initialize;
        if (current) {
            for (const auto peer : listing_order_) {
                const auto& other = players_.at(peer);
                entries.push_back(other.profile);
                initialize_all &= current_roster(other, clients_.at(peer).live_settings);
            }
        } else {
            for (const auto& [_, other] : players_) entries.push_back(other.profile);
            entries.push_back(p.profile);
        }
        // A single action mask covers every entry in the snapshot. Never
        // clear a signed session when an embedder mixes identity sources.
        out.send(id, wire_.player_info_add(entries, initialize_all));
        const auto joined = out.share(wire_.player_info_add({p.profile}, initialize));
        if (current) out.send(id, joined);
        net::Frame basic;
        if (initialize && !initialize_all) basic = out.share(wire_.player_info_add({p.profile}));
        for (const auto& [peer, other] : players_)
            out.send(peer, basic && !current_roster(other, clients_.at(peer).live_settings) ? basic : joined);
    };
    if (synchronize) {
        out.send(id, wire_.player_abilities(ability_flags(mode, client.avatar && client.avatar->flying), 0.05f, 0.1f));
        out.send(id, wire_.set_held_slot(p.held));
        // The listener may have negotiated the original tags before a reload.
        if (packs_changed_ && request.registry_layout == net::RegistryLayout::standard)
            out.send(id, wire_.update_tags(config_.data->tags, true));
        if (has_book()) out.send(id, recipe_data());
        send_settings(p, client.live_settings, out);
        if (has_book()) book_start(p, client, inventory.value_or(gameplay::PlayerInventory{}), out);
        if (scores_) {
            for (const auto& packet : scores_->join()) out.send(id, packet);
            bar_join(p, out);
        }
        const auto base = block_of(shared.feet);
        const auto shared_spawn = wire_.spawn_position({base.x, base.y, base.z}, config_.spawn_angle);
        if (current) {
            out.send(id, teleport);
            if (client.live_settings) out.send(id, server_data_);
            roster();
            if (client.live_settings) out.send(id, wire_.initialize_border(present_border(), config_.host_rules.size));
        } else out.send(id, shared_spawn);
        const auto sky = engine->globals();
        out.send(id, wire_.set_time(engine->time(), day_time_.value_or(sky.day_time), daylight_.value_or(sky.daylight_cycle)));
        if (current) out.send(id, shared_spawn);
        arrival_weather(wire_, p, sky.weather, out);
    }
    if (!current) {
        roster();
        if (synchronize) initial_inventory(p, client, inventory.value_or(gameplay::PlayerInventory{}), out);
    }
    out.send(id, wire_.game_event(13, 0));
    if (client.live_settings) send_ticking(id, out);
    if (!view_.join(request.peer, {p.dimension, spawn, radius, config_.tracking_distance}, &out, request.registry_layout))
        throw std::logic_error("view rejected an admitted connection");
    begin_waypoints(p, client, inventory ? &*inventory : nullptr, out);
    if (current) initial_inventory(p, client, inventory.value_or(gameplay::PlayerInventory{}), out);
    else out.send(id, teleport);
    if (synchronize)
        broadcast(presence(p, "multiplayer.player.joined"), out);
    online_.emplace(*uuid, id);
    cameras_[{p.dimension, chunk_of(block_of(spawn))}].insert(id);
    clients_.emplace(id, std::move(client));
    moved_.insert(id);
    players_.emplace(id, std::move(p));
    if (config_.access)
        config_.access->remember(*uuid, identity.name, std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
    // Status may hide all names. The play roster still needs admission order.
    listing_order_.push_back(id);
    listed_at_.reset();
}

bool Sessions::position(ConnId id, Vec3 accepted) {
    const auto it = players_.find(id);
    if (it == players_.end() || it->second.awaiting_position) return false;
    return relocate_camera(it->second, accepted);
}

bool Sessions::relocate_camera(Player& p, Vec3 accepted) {
    return relocate_camera(p, accepted, p.dimension);
}

bool Sessions::relocate_camera(Player& p, Vec3 accepted, DimensionId destination) {
    const bool transfer = destination != p.dimension;
    if (!fits_tickets(accepted, config_) || !valid_dimension(static_cast<std::uint8_t>(destination))) return false;
    if (transfer && (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current))
        return false;
    if (!transfer && accepted == p.position) return true;
    const auto center = chunk_of(block_of(accepted));
    if (!transfer && center != chunk_of(block_of(p.position))) tickets(p, center, true);
    view_.move(p.id, {destination, accepted, p.view_distance, config_.tracking_distance});
    if (transfer) {
        // Both directions must be detached before the next avatar publishes.
        // Respawn replaces this connection's world, including pending removals.
        auto& client = clients_.at(p.id);
        departed_.erase(p.id);
        for (const auto& [subject, _] : client.others) followers_.at(subject).erase(p.id);
        client.others.clear();
        client.camera.reset();
        if (auto seen = followers_.find(p.id); seen != followers_.end()) {
            for (auto id : seen->second) {
                auto& others = clients_.at(id).others;
                departed_[id].push_back(others.at(p.id));
                others.erase(p.id);
            }
            followers_.erase(seen);
        }
        if (client.locator) {
            client.locator->feet = accepted;
            client.locator->position = block_of(accepted);
            changed_world_.insert(p.id);
        }
    }
    moved_.insert(p.id);
    relocate(p, ChunkKey{destination, center});
    p.dimension = destination;
    p.position = accepted;
    p.presence_dirty = true;
    return true;
}

void Sessions::request_animal(Player& p, const server::intent::Interact& use, const runtime::Engine& engine) {
    auto& client = clients_.at(p.id);
    if (p.awaiting_position || client.correction || client.awaiting_resume || p.profile.game_mode == 3 ||
        !client.avatar || client.avatar->respawning || !client.avatar->previous || client.avatar->previous->living.dead)
        return;
    if (const auto fence = view_.knot(p.id, use.entity)) {
        if (!use.point && use.hand >= 0 && use.hand <= 1) {
            client.reported_sneak = use.sneaking;
            const PlayerUseAnimal touch{p.key(), {}, static_cast<std::uint8_t>(use.hand), true, use.sneaking, {}, fence};
            submit(commands_, p.dimension, {touch});
        }
        return;
    }
    const auto target = view_.resolve(p.id, use.entity);
    if (!target || target->first != p.dimension) return;
    if (prefix_ && prefix_->snapshot.captured.contains(*target)) return;
    auto animal = cart_image(engine, *target);
    // A fish released while frozen can be collected on a later player turn.
    if (prefix_ && !animal) {
        const auto born = prefix_->snapshot.spawned.find(*target);
        if (born != prefix_->snapshot.spawned.end() && (born->second.fish_family() ||
            born->second.kind == gameplay::EntityKind::minecart ||
            born->second.kind == gameplay::EntityKind::boat || born->second.hanging() ||
            born->second.kind == gameplay::EntityKind::interaction || born->second.village_family() ||
            gameplay::equipped_kind(born->second.kind))) animal = born->second;
    }
    if (animal && animal->kind == gameplay::EntityKind::boat) {
        if (use.point || use.hand < 0 || use.hand > 1 || bundle_.rules->id != portal_rules ||
            config_.chunk_projection != ChunkProjection::current) return;
        const auto& boat = animal->boat();
        const bool open = boat.chest() && (use.sneaking || boat.ride.read().seats[0].occupied());
        if (!open && use.sneaking) {
            if (bundle_.protocol == 772)
                submit(commands_, p.dimension, {PlayerUseAnimal{p.key(), target->second,
                                           static_cast<std::uint8_t>(use.hand), true, true}});
            return;
        }
        Action action{p.id};
        if (open) action.cart = target->second;
        admit(PlayerBoat{p.key(), target->second, open ? PlayerBoat::Action::open : PlayerBoat::Action::board,
                         static_cast<std::uint8_t>(use.hand)}, std::move(action));
        return;
    }
    if (animal && animal->kind == gameplay::EntityKind::minecart) {
        const auto type = animal->minecart().load.type();
        if (type == gameplay::CartType::passenger) {
            if (!use.sneaking && !use.point && use.hand >= 0 && use.hand <= 1 &&
                bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
                admit(PlayerBoat{p.key(), target->second, PlayerBoat::Action::board,
                                 static_cast<std::uint8_t>(use.hand)}, {p.id});
            return;
        }
        const bool furnace = type == gameplay::CartType::furnace;
        if (use.point || (!furnace && !gameplay::CartData::capacity(type))) return;
        Action action{p.id};
        if (!furnace) action.cart = target->second;
        admit(PlayerCart{p.key(), target->second, static_cast<std::uint8_t>(use.hand), false, 0, furnace},
              std::move(action));
        return;
    }
    // Both official servers let a player hit a creature beyond the world
    // border, but not feed it. Vehicles there were not tried.
    if (animal && !inside_border(p.dimension, block_of(animal->position))) return;
    // Hostile targets can receive name tags. The simulation still checks
    // the current hand and rejects all feeding or milking actions on them.
    if (!animal || (!animal->hanging() && animal->kind != gameplay::EntityKind::interaction &&
                    !gameplay::animal::melee_candidate(*animal, bundle_, p.dimension))) return;
    // Vanilla sends the point interaction before the generic use.
    // A stand consumes only the point, and other creatures only the
    // generic hand action, so a pair cannot equip and immediately swap.
    client.reported_sneak = use.sneaking;
    const bool stand = animal->kind == gameplay::EntityKind::armor_stand;
    if (use.hand < 0 || use.hand > 1) return;
    const auto hand = static_cast<std::uint8_t>(use.hand);
    const bool label = client.tool(hand ? offhand_slot : hotbar_first + p.held).item == gameplay::items::name_tag;
    if ((stand && !label) != use.point.has_value()) return;
    const bool mount = gameplay::equine(animal->kind) || animal->kind == gameplay::EntityKind::camel ||
                       animal->kind == gameplay::EntityKind::pig || animal->kind == gameplay::EntityKind::strider ||
                       animal->kind == gameplay::EntityKind::happy_ghast;
    PlayerUseAnimal touch{p.key(), target->second, hand, true};
    if (use.point) touch.hit_height = use.point->y;
    // Older rules have no leads or mounts, and their commands no such field.
    if (!label && bundle_.rules->id == portal_rules &&
        (mount || stand || (bundle_.protocol == 772 && animal->leash_body())))
        touch.sneaking = use.sneaking;
    CommandBody command = touch;
    if ((animal->village_family() || animal->merchant_actor()) && client.tool(hand ? offhand_slot : hotbar_first + p.held).item != gameplay::items::name_tag) {
        if (client.window || bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current)
            return;
        command = PlayerVisit{p.key(), target->second, hand};
    } else if (animal->kind == gameplay::EntityKind::creeper) {
        const auto item = client.tool(hand ? offhand_slot : hotbar_first + p.held).item;
        if (item == gameplay::items::flint_and_steel || item == gameplay::items::fire_charge)
            command = PlayerIgniteCreeper{p.key(), target->second, hand};
    }
    const bool sampled = client.sneak_before_key.value_or(p.sneaking);
    const bool active = client.avatar->sneak_submitted;
    // Keep forced posture, later movement and other avatars independent.
    if (sampled == active) submit(commands_, p.dimension, {command});
    else submit(commands_, p.dimension, {PlayerSneak{p.key(), sampled}, command, PlayerSneak{p.key(), active}});
}

void Sessions::report_move(Player& p, const server::intent::Move& move, const runtime::Engine& engine) {
    auto& c = clients_.at(p.id);
    if (c.correction) return;
    const auto* avatar = c.avatar && c.avatar->previous ? &*c.avatar->previous : nullptr;
    // A lone report needs no foresight, its receipt arrives in time. Check
    // an earlier one of the same turn before anything can build on it.
    if (c.withheld.empty() && c.motion && c.departure && avatar && c.motion->position != c.departure->position) {
        auto from = *avatar;
        from.position = c.departure->position;
        from.on_ground = c.departure->on_ground;
        // Landing closes the wings for the distance check immediately.
        // The collision box stays the one sampled before the first move.
        if (c.departure->landed) from.glide.reset();
        const auto pose = c.avatar->movement_pose(c.avatar->sneak_submitted);
        const auto shapes = [&](BlockPos at) -> std::span<const gameplay::registry::Box> {
            if (!within_border(at) || !bundle_.shape(p.dimension).contains_y(at.y)) return {};
            const auto state = engine.block(p.dimension, at);
            if (!state) return {};
            return gameplay::physics::collision_boxes(*state, at, bundle_);
        };
        const auto furthest = gameplay::player::furthest_move(bundle_, from, [&](std::string_view name) { return rule_set(name); });
        // The engine refuses a move into an unloaded column by itself.
        const auto feet = block_of(c.motion->position);
        const bool loaded = within_border(feet) && engine.block(p.dimension, {feet.x, bundle_.shape(p.dimension).min_y, feet.z});
        if (!loaded || gameplay::player::refuses(from, c.motion->position, pose, shapes, furthest)) c.withheld.push_back(move);
    } else if (!c.withheld.empty()) c.withheld.push_back(move);
    if (!c.withheld.empty()) return;
    const bool landed = c.motion && (c.motion->on_ground || (c.departure && c.departure->landed));
    c.departure = c.motion ? Client::Departure{c.motion->position, c.motion->on_ground, landed}
                           : Client::Departure{p.position, avatar && avatar->on_ground};
    request_move(p, move, true);
}

void Sessions::request_move(Player& p, const server::intent::Move& move, bool reported) {
    auto& c = clients_.at(p.id);
    // Even a rotation or ground report would submit the old position after
    // the queued teleport. Its verdict either starts confirmation or frees
    // movement without sending a position.
    if (c.avatar && c.avatar->fruit) return;
    auto request = c.motion.value_or(PlayerMove{p.key(), p.position, p.yaw, p.pitch});
    if (move.position) request.position = *move.position;
    if (move.rotation) {
        request.yaw = std::fmod(move.rotation->first, 360.0f);
        request.pitch = move.rotation->second;
    }
    request.on_ground = move.on_ground;
    request.sprinting = c.sprinting;
    if (!fits_tickets(request.position, config_) ||
        !std::isfinite(request.yaw) || !std::isfinite(request.pitch)) {
        c.correction = true;
        return;
    }
    // A later request for the old position cannot undo the reach barrier.
    // Any of the intervening movement commands might be rejected.
    c.moving |= request.position != p.position;
    // The transient pose must precede the first move. A stationary
    // player supplies the same input in avatar_prepare instead.
    if (c.avatar && c.avatar->needs_sneak(p.sneaking, p.profile.game_mode == 3)) {
        submit(commands_, p.dimension, {PlayerSneak{p.key()}, request});
        c.avatar->sneak_submitted = true;
    } else submit(commands_, p.dimension, {request});
    c.motion = request;
    if (reported && c.avatar) {
        const auto pose = c.avatar->movement_pose(c.avatar->sneak_submitted);
        reports_.push_back({commands_.next_admission() - 1, p.id, request.position, pose,
                            !config_.allow_flight && survival_like(p.profile.game_mode)});
    }
}

void Sessions::teleport_level(Player& p, DimensionId to, Vec3 position, std::optional<std::pair<float, float>> turn,
                              const runtime::Engine& engine) {
    auto& c = clients_.at(p.id);
    if (c.transfer || c.awaiting_resume || !c.avatar || !c.avatar->previous || c.avatar->previous->living.dead ||
        c.avatar->previous->awaiting_credits || c.avatar->respawning || !projects(to) || !fits_tickets(position, config_)) return;
    const auto center = chunk_of(block_of(position));
    const bool orient = turn && engine.generation({to, center}).has_value();
    if (!commands_.can_admit(orient ? 7 : 6)) return;

    // Resolve cursor and grid ownership in the source. Keep the camera
    // there until the accepted avatar appears in the next publication.
    const auto [eye, velocity] = throw_from(p);
    submit(commands_, p.dimension, {CloseContainer{p.key(), eye, velocity, false}});
    auto destination = p;
    destination.dimension = to;
    tickets(destination, center, true);
    submit(commands_, to, {PlayerPresence{p.key(), position, p.profile.game_mode == 3, true, p.held}});
    if (orient) submit(commands_, to, {PlayerMove{p.key(), position, turn->first, turn->second}});
    c.pending_camera.reset();
    auto& transfer = c.transfer.emplace(to, std::nullopt);
    if (!orient && turn) transfer.turn.emplace(turn->first, turn->second);
    c.moving = true;
    p.presence_dirty = false;
}

bool Sessions::transfer_player(Player& p, const gameplay::PlayerAvatar& avatar, const runtime::Engine& engine,
                               net::Outbox& out, bool respawn, bool own_angles) {
    const auto from = p.dimension;
    if (!projects(avatar.dimension) || !view_.columns().standard_registry(p.id) ||
        !relocate_camera(p, avatar.position, avatar.dimension)) return false;
    // Ticket IDs are global. Admit both removals and the new pair as
    // one group even when the destination has the same chunk coordinate.
    auto& c = clients_.at(p.id);
    // A pearl can supersede a cross-level command later in this turn.
    const bool pearl = c.avatar && c.avatar->events.pearled;
    if (pearl) c.transfer.reset();
    const auto command = std::exchange(c.transfer, std::nullopt);
    if (respawn || !command || command->destination != p.dimension) c.pending_camera.reset();
    if (!command || command->destination != p.dimension) tickets(p, chunk_of(block_of(p.position)), true);
    p.presence_dirty = false;
    auto& a = AvatarView::of(c.avatar);
    if (c.window) out.send(p.id, wire_.close_screen(c.window->id));
    c.window.reset();
    c.grid_resends = 0;
    c.digging.reset();
    c.hit.reset();
    c.motion.reset();
    c.moving = c.correction = c.awaiting_resume = c.committed_position = c.turn_after_load = false;
    a.flight = {};
    a.use.reset();
    a.fruit.reset();
    a.fruit_origin.reset();
    a.fruit_meal.reset();
    a.finished_effects.clear();
    a.swing.reset();
    if (respawn) return true;

    const auto j = player_level(bundle_, config_, dimension_type_, p, &avatar, true);
    out.send(p.id, wire_.respawn(j));
    if (c.live_settings && difficulty_) out.send(p.id, difficulty_packet());
    send_settings(p, c.live_settings, out);
    if (c.teleport == INT32_MAX) throw std::overflow_error("teleport number exhausted");
    auto facing = std::fmod(avatar.yaw, 360.f);
    auto target_pitch = avatar.pitch;
    if (command && command->turn) {
        // The destination was cold during the command phase. Its new
        // tickets have loaded it now, so the turn can be checked there.
        std::tie(facing, target_pitch) = *command->turn;
        submit(commands_, p.dimension, {PlayerMove{p.key(), p.position, facing, target_pitch}});
    }
    const bool entering = !pearl && !command && from != DimensionId::the_end && avatar.portal.cooldown != 0;
    // The End fixes yaw. Nether portals rotate it relative to the
    // current look. Both preserve pitch and rotate the client's motion.
    // A command without angles leaves them to the client, but a spectator
    // who follows a target looks straight ahead.
    if (command) own_angles = !command->turn && !clients_.at(p.id).pending_camera;
    const std::uint32_t flags = pearl ? 504 : own_angles ? 24 : !entering ? 0 : p.dimension == DimensionId::the_end ? 496 : 504;
    const auto yaw = flags & 8 ? std::remainder(facing - p.yaw, 360.f) : facing;
    const auto pitch = flags & 16 ? target_pitch - p.pitch : target_pitch;
    p.awaiting_position = true;
    p.yaw = facing;
    p.pitch = target_pitch;
    out.send(p.id, wire_.player_position(++c.teleport, p.position, yaw, pitch, flags));
    view_.send_center(p.id, out);
    out.send(p.id, wire_.player_abilities(ability_flags(avatar.game_mode, a.flying), .05f, .1f));
    const auto base = block_of(a.spawn ? world_home(*a.spawn, engine).feet : p.position);
    const auto sky = engine.globals();
    send_respawn_level(wire_, p.id, {{base.x, base.y, base.z}, config_.spawn_angle, static_cast<std::int64_t>(engine.time()),
                                     sky.day_time, sky.daylight_cycle, ticking_.rate, ticking_.frozen, ticking_.steps, config_.host_rules.size, present_border()}, out);
    arrival_weather(wire_, p, sky.weather, out);
    c.health.reset();
    c.resync = c.experience = c.transfer_slot = true;
    c.portal_effect = entering;
    return true;
}

namespace {
// Where the client puts a rider. The world keeps both riders of a camel in
// its middle.
contracts::Vec3 shown_seat(const gameplay::Entity& body, contracts::Vec3 seat, contracts::PlayerKey rider) {
    if (body.kind != gameplay::EntityKind::camel) return seat;
    const auto yaw = static_cast<double>(body.mob().yaw) * std::numbers::pi / 180.;
    const auto distance = body.mob().equipped().riders[0] == rider ? .5f : -.7f;
    seat.x -= distance * std::sin(yaw);
    seat.z += distance * std::cos(yaw);
    return seat;
}

std::pair<float, float> vehicle_angles(const gameplay::Entity& body) {
    if (body.kind == gameplay::EntityKind::boat) return {body.boat().yaw, body.boat().fittings.pitch};
    if (body.kind == gameplay::EntityKind::minecart) return {body.minecart().yaw, body.minecart().pitch};
    if (gameplay::animal_species(body.kind)) {
        const auto pose = body.animal_traits();
        return {pose.yaw, pose.pitch};
    }
    // /ride seats a player on a body of any kind.
    if (body.kind == gameplay::EntityKind::ender_dragon) return {body.dragon().yaw, body.dragon().pitch};
    const float pitch = body.has_ground_body() ? body.hostile_mob().pitch : body.undead_family() ? body.undead().pitch :
                        body.fish_family() ? body.fish().pitch : body.kind == gameplay::EntityKind::endermite ? body.endermite().pitch : 0.f;
    return {gameplay::detail::travel::yaw(body), pitch};
}
} // namespace

bool Sessions::rider_camera(Player& p, const gameplay::PlayerAvatar& avatar, bool switched, net::Outbox& out,
                            const runtime::Engine& engine) {
    const auto id = p.id;
    auto& c = clients_.at(id);
    const bool rider = avatar.vehicle.value != 0;
    const auto yaw = std::fmod(avatar.yaw, 360.f);
    const bool moved = avatar.position != p.position || p.yaw != yaw || p.pitch != avatar.pitch;
    if (!relocate_camera(p, avatar.position)) return false;
    p.presence_dirty = false;
    p.yaw = yaw;
    p.pitch = avatar.pitch;
    c.moving = c.correction = c.awaiting_resume = c.committed_position = c.turn_after_load = false;
    c.motion.reset();
    c.sprinting = false;
    if (c.avatar) c.avatar->flight = {};
    if (moved || switched) moved_.insert(id);
    // A boarding position precedes the seat list. On leaving,
    // detach the local player before correcting the camera.
    if (switched && rider) {
        const auto body = cart_image(engine, {p.dimension, avatar.vehicle});
        send_position(p, out, body ? shown_seat(*body, p.position, p.key()) : p.position);
    }
    c.dismount = switched && !rider;
    return true;
}

void Sessions::carry_riders(const runtime::Engine& engine, net::Outbox& out) {
    for (const auto& move : std::exchange(carried_, {})) {
        const auto body = cart_image(engine, move.vehicle);
        if (!body) continue;
        for (auto& [id, p] : players_) {
            const auto inventory = engine.player(p.key());
            if (!inventory || !inventory->avatar || inventory->avatar->vehicle != body->id ||
                inventory->avatar->dimension != move.vehicle.first || p.dimension != move.vehicle.first) continue;
            const auto number = view_.network_id(id, move.vehicle);
            if (!number) continue;
            auto& c = clients_.at(id);
            if (c.teleport == INT32_MAX) throw std::overflow_error("teleport number exhausted");
            p.awaiting_position = true;
            // Without an angle in the command the client keeps its own.
            constexpr std::uint32_t own_angles = 24;
            const auto& avatar = *inventory->avatar;
            out.send(id, wire_.player_position(++c.teleport, shown_seat(*body, p.position, p.key()), move.turned ? avatar.yaw : 0.f,
                                               move.turned ? avatar.pitch : 0.f, move.turned ? 0 : own_angles));
            const bool steers = body->kind == gameplay::EntityKind::boat && !move.turned;
            const auto [yaw, pitch] = steers ? std::pair{0.f, 0.f} : vehicle_angles(*body);
            out.send(id, wire_.teleport_entity(*number, body->position, {body->velocity.x, 0, body->velocity.z}, yaw, pitch,
                                               steers ? own_angles : 0, body->on_ground));
        }
    }
}

void Sessions::update_avatars(const runtime::Engine& engine, net::Outbox& out) {
    departures_.clear();
    drop_saved_books(engine);
    avatar_events(engine, out);
    std::map<PlayerKey, std::vector<const runtime::TransportEffect*>> transports;
    if (bundle_.rules->id == portal_rules) {
        for (const auto& effect : engine.block_effects().transports)
            transports[effect.request.player].push_back(&effect);
    }
    std::vector<ConnId> lost, floating;
    for (auto& [id, p] : players_) try {
        const auto inventory = engine.player(p.key());
        if (!inventory || !inventory->avatar) {
            lost.push_back(id);
            continue;
        }
        const auto& avatar = *inventory->avatar;
        auto& c = clients_.at(id);
        const auto withheld = std::exchange(c.withheld, {});
        c.departure.reset();
        bool submitted_respawn{};
        if (c.avatar && c.avatar->waiting_for_spawn && *c.avatar->waiting_for_spawn < engine.time()) {
            if (!avatar.living.dead && !avatar.awaiting_credits) c.avatar->waiting_for_spawn.reset();
            else if (!request_respawn(p, engine)) {
                lost.push_back(id);
                continue;
            } else submitted_respawn = true;
        }
        c.published_level = inventory->xp_level;
        // Input processing uses the requested slot and mode immediately.
        // An earlier command in this batch may already have killed this
        // player. Restore the accepted values even while awaiting respawn.
        if (p.held != avatar.held) {
            p.held = avatar.held;
            out.send(id, wire_.set_held_slot(p.held));
        }
        const auto* previous = c.avatar && c.avatar->previous ? &*c.avatar->previous : nullptr;
        const bool respawn = previous && (previous->living.dead || previous->awaiting_credits) &&
                             !avatar.living.dead && !avatar.awaiting_credits;
        // In hardcore the respawn still names the old mode, and the
        // spectator mode follows it.
        const bool ghost = respawn && previous->living.dead && config_.host_rules.hardcore && avatar.game_mode == 3;
        if (p.profile.game_mode != avatar.game_mode && !ghost) publish_mode(p, avatar.game_mode, out);
        const bool fallen = respawn && previous->living.dead;
        if (c.transfer && c.transfer->destination != avatar.dimension) {
            // A preceding lethal command can invalidate the relocation.
            // Restore the original pair without exposing a false respawn.
            c.transfer.reset();
            c.pending_camera.reset();
            c.moving = false;
            tickets(p, chunk_of(block_of(p.position)), true);
        }
        if (avatar.awaiting_credits) {
            auto& a = AvatarView::of(c.avatar);
            if (!previous || !previous->awaiting_credits) {
                if (c.window) out.send(id, wire_.close_screen(c.window->id));
                c.window.reset();
                c.digging.reset();
                c.hit.reset();
                c.motion.reset();
                c.moving = c.awaiting_resume = c.turn_after_load = c.correction = false;
                a.flight = {};
                a.use.reset();
                avatar_hide(p, false, out);
                if (c.locator) c.locator->absent = true;
                out.send(id, wire_.win_game());
            }
            a.previous = avatar;
            continue;
        }
        const bool changed_level = avatar.dimension != p.dimension;
        bool own_angles{};
        if (const auto rows = transports.find(p.key()); changed_level && rows != transports.end())
            for (const auto* entry : rows->second)
                if (entry->request.mode == PlayerTransport::Mode::teleport && entry->destination == avatar.dimension)
                    own_angles = (entry->request.relative & 24) == 24 && entry->request.yaw == 0 && entry->request.pitch == 0;
        if (changed_level && !transfer_player(p, avatar, engine, out, respawn, own_angles)) {
            lost.push_back(id);
            continue;
        }
        const bool pearl = c.avatar && c.avatar->events.pearled;
        const bool spin_launch = c.avatar && c.avatar->events.spin_launch;
        const bool rescued = c.avatar && !c.avatar->events.rescues.empty();
        const bool protected_jump = rescued && std::ranges::any_of(c.avatar->events.rescues, [&](const auto& event) {
            const auto* data = engine.death_protection(event.key);
            return data && std::ranges::any_of(data->landings, [](const auto& at) { return at.has_value(); });
        });
        const bool gateway = c.avatar && c.avatar->events.gateway_jump;
        bool commanded{};
        if (const auto rows = transports.find(p.key()); rows != transports.end() &&
            !avatar.living.dead && !respawn && !pearl && !protected_jump && !gateway) {
            using Mode = PlayerTransport::Mode;
            const auto& moves = rows->second;
            const runtime::TransportEffect* last{};
            bool switched = changed_level;
            for (const auto* entry : moves) {
                switched |= entry->source != entry->destination;
                if (entry->request.mode == Mode::teleport) last = entry;
            }
            // Follow the final accepted player once. Each same-level
            // command still has its own ordered packet and confirmation.
            if (last && !changed_level && last->destination == p.dimension && last->request.position == avatar.position) {
                if (!relocate_camera(p, avatar.position)) {
                    lost.push_back(id);
                    continue;
                }
                p.presence_dirty = false;
                c.motion.reset();
                c.hit.reset();
                c.pending_camera.reset();
                if (c.camera) {
                    c.camera.reset();
                    out.send(id, wire_.set_camera(p.number));
                }
                c.moving = c.correction = c.awaiting_resume = c.committed_position = c.turn_after_load = false;
                c.avatar->flight = {};
                commanded = true;
                if (switched) {
                    p.yaw = avatar.yaw;
                    p.pitch = avatar.pitch;
                    send_position(p, out);
                }
            }
            for (const auto* entry : moves) {
                if (entry->destination != p.dimension) continue;
                const auto& op = entry->request;
                if (op.mode == Mode::rotate) {
                    out.send(id, wire_.player_rotation(op.yaw, op.pitch));
                    continue;
                }
                if (op.mode == Mode::teleport && !switched) {
                    if (!commanded) continue;
                    if (c.teleport == INT32_MAX) throw std::overflow_error("teleport number exhausted");
                    auto point = op.position;
                    if (op.relative & 1) point.x -= entry->from.x;
                    if (op.relative & 2) point.y -= entry->from.y;
                    if (op.relative & 4) point.z -= entry->from.z;
                    // Farmland that turns to dirt lifts by a pixel and also
                    // names the turn of the velocity (survival/landings).
                    const bool lifted = op.relative == 31 && !op.look && !point.x && !point.z && point.y == 1. / 16;
                    const auto flags = op.relative | ((op.relative & 7u) << 5) | (lifted ? 256u : 0u);
                    out.send(id, wire_.player_position(++c.teleport, point, op.yaw, op.pitch, flags));
                    p.awaiting_position = true;
                }
                if (op.look) {
                    std::optional<std::int32_t> tracked;
                    const auto key = op.look->tracked;
                    if (key != PlayerKey{}) {
                        const auto peer = online_.find({key.hi, key.lo});
                        if (peer != online_.end() && players_.at(peer->second).dimension == p.dimension)
                            tracked = players_.at(peer->second).number;
                    }
                    out.send(id, wire_.player_look_at(op.look->point, tracked, op.look->eyes));
                }
                p.yaw = avatar.yaw;
                p.pitch = avatar.pitch;
                moved_.insert(id);
            }
        }
        if ((pearl || protected_jump || gateway) && !c.transfer_slot) {
            // Track the final accepted landing once. The ordered effects
            // publish each individual position without a second move.
            if (!relocate_camera(p, avatar.position)) {
                lost.push_back(id);
                continue;
            }
            p.presence_dirty = false;
            p.yaw = std::fmod(avatar.yaw, 360.0f);
            p.pitch = avatar.pitch;
            c.motion.reset();
            c.moving = c.correction = c.awaiting_resume = c.committed_position = c.turn_after_load = false;
            c.avatar->flight = {};
        } else if (!changed_level && !commanded && avatar.dimension == DimensionId::the_end &&
                   avatar.seen_credits && avatar.portal.cooldown == gameplay::PlayerPortalState::cooldown_ticks &&
                   (previous ? previous->portal.end_entry : avatar.position != p.position)) {
            // A repeat End exit can land at a forced point in the End itself.
            // Reconcile the camera even with no move from the client. A saved
            // contact can complete on login, before we have a previous body.
            c.awaiting_resume = true;
            c.turn_after_load = false;
            c.avatar->flight = {};
        }
        const bool died = previous && !previous->living.dead && avatar.living.dead;
        const bool relocating = c.avatar && c.avatar->events.relocated && c.awaiting_resume &&
                                !c.turn_after_load && !avatar.living.dead && !respawn &&
                                avatar.dimension == p.dimension && avatar.position == p.position;
        // The early position is authoritative only for its own command.
        // Final simulation or a subsequent correction can supersede it.
        const bool delivered = std::exchange(c.committed_position, false) && relocating &&
                               std::fmod(avatar.yaw, 360.0f) == p.yaw && avatar.pitch == p.pitch;
        const bool from_floor = relocating && !config_.allow_flight && grounded_departure(engine, *c.avatar);
        const bool bed_change = previous && previous->sleeping_at != avatar.sleeping_at && !respawn && !avatar.living.dead;
        const bool rider = avatar.vehicle.value != 0;
        const bool switched = previous ? previous->vehicle != avatar.vehicle : rider;
        // Track both seats through ticket boundaries, including a passenger
        // who sent no movement. The vehicle owns the rider's translation.
        if ((rider || switched) && !changed_level && !commanded && !pearl && !protected_jump &&
            !gateway && !respawn && !avatar.living.dead && !bed_change) {
            if (!rider_camera(p, avatar, switched, out, engine)) {
                lost.push_back(id);
                continue;
            }
        }
        // A teleport can wake a sleeper. Keep the position, flags and
        // confirmation already sent for that transfer.
        if (bed_change) c.sprinting = false;
        const bool bed_move = bed_change && !changed_level && !commanded;
        if (bed_move) {
            if (!relocate_camera(p, avatar.position)) {
                lost.push_back(id);
                continue;
            }
            p.presence_dirty = false;
            p.yaw = avatar.yaw;
            p.pitch = avatar.pitch;
            c.moving = c.correction = c.awaiting_resume = false;
            c.motion.reset();
            moved_.insert(id);
            if (!avatar.sleeping_at) send_position(p, out);
        }
        avatar_publish(p, *inventory, engine, out);
        if (bed_move && avatar.sleeping_at) send_position(p, out);
        if (submitted_respawn) c.avatar->respawning = true;
        if (c.locator) {
            c.locator->sample(*inventory, relocating || pearl || gateway || commanded);
            c.locator->absent = avatar.living.dead;
        }
        if (c.first_vitals && has_book()) book_tick(p, c, out, engine);
        const bool meal = rescued && c.avatar->completion_health.has_value();
        const auto health = std::exchange(c.avatar->completion_health, {}).value_or(avatar.living.health);
        const auto status = std::tuple{health, avatar.food, avatar.saturation};
        const auto changed = !c.health || std::get<0>(*c.health) != health ||
                             std::get<1>(*c.health) != avatar.food ||
                             (std::get<2>(*c.health) == 0) != (avatar.saturation == 0);
        bool health_after_position = false;
        if (changed && !c.avatar->hold_health) {
            c.health = status;
            // Death clears the dropped stacks before showing zero health.
            // On respawn the new menu precedes health and the second XP update.
            // A protection triggered by consumption settles inside this
            // player update. External damage shows the hand change first.
            if (died || respawn || c.transfer_slot || pearl || (rescued && !meal)) c.health_after_slots = true;
            else if (relocating && !c.first_vitals) health_after_position = true;
            else out.send(id, wire_.set_health(health, avatar.food, avatar.saturation));
        }
        if (c.first_vitals) first_vitals(p, c, *inventory, engine, out);
        if (avatar.living.dead) {
            c.avatar->flight = {};
            continue;
        }
        if (c.turn_after_load) {
            // A move cannot set the angles until the new ticket has loaded its
            // column. The session remains locked until the second verdict.
            c.turn_after_load = false;
            if (avatar.position == p.position) {
                admit(PlayerMove{p.key(), p.position, p.yaw, p.pitch}, {id});
                continue;
            }
        }
        // A grounded Riptide launch can raise the accepted feet even when
        // the client sent only the release. The owner predicts this rise.
        if (c.motion || c.awaiting_resume || (spin_launch && p.position != avatar.position)) {
            if (!relocate_camera(p, avatar.position)) {
                lost.push_back(id);
                continue;
            }
            p.presence_dirty = false;
            if (avatar.yaw != p.yaw || avatar.pitch != p.pitch) moved_.insert(id);
            p.yaw = std::fmod(avatar.yaw, 360.0f);
            p.pitch = avatar.pitch;
            c.correction |= (c.awaiting_resume && !delivered) || (c.motion && c.motion->position != p.position);
            c.awaiting_resume = false;
            c.motion.reset();
            c.moving = false;
        }
        if (c.correction) {
            c.correction = false;
            send_position(p, out);
        } else if (!p.awaiting_position) {
            // The request they follow was accepted after all.
            for (const auto& move : withheld) {
                if (!commands_.can_admit(2)) break;
                report_move(p, move, engine);
            }
        }
        if (from_floor) c.avatar->flight.grounded_teleport = engine.time();
        if (health_after_position) out.send(id, wire_.set_health(health, avatar.food, avatar.saturation));
        if (!rider && flight_expired(*c.avatar, avatar)) floating.push_back(id);
        if (respawn) {
            const auto base = block_of(c.avatar->spawn ? world_home(*c.avatar->spawn, engine).feet : avatar.position);
            const auto spawn = wire_.spawn_position({base.x, base.y, base.z}, config_.spawn_angle);
            out.send(id, spawn);
            if (c.live_settings && difficulty_) out.send(id, difficulty_packet());
            out.send(id, wire_.set_experience(inventory->xp_progress, inventory->xp_level, inventory->xp_total));
            if (c.live_settings) {
                const auto sky = engine.globals();
                send_respawn_level(wire_, id, {{base.x, base.y, base.z}, config_.spawn_angle,
                                              static_cast<std::int64_t>(engine.time()), sky.day_time,
                                              sky.daylight_cycle, ticking_.rate, ticking_.frozen, ticking_.steps, config_.host_rules.size, present_border()}, out);
            } else {
                out.send(id, spawn);
                out.send(id, wire_.game_event(13, 0));
            }
            if (changed_level) arrival_weather(wire_, p, weather_, out);
            send_settings(p, c.live_settings, out);
            // Respawn can discard the client chunk cache even at the same center.
            view_.resend_chunks(id);
            // Both releases remove and show nearby entities again, including
            // the player's own experience drops. A level change cleared them.
            if (fallen && !changed_level) view_.refresh(id, out);
            if (ghost && p.profile.game_mode != avatar.game_mode) publish_mode(p, avatar.game_mode, out);
            c.avatar->retiring |= fallen && config_.host_rules.hardcore;
        }
        if (c.avatar->retiring && !avatar.living.dead) retire(p);
        if (const auto from = std::exchange(c.avatar->fruit_origin, {})) {
            const auto particle = wire_.entity_event(p.number, 46);
            out.send(id, particle);
            if (const auto seen = followers_.find(id); seen != followers_.end())
                for (auto viewer : seen->second) out.send(viewer, particle);
            const auto sound = wire_.player_sound(server::Wire::PlayerSound::chorus_teleport, *from, 1, 1,
                                                   static_cast<std::int64_t>(sound_seed_++));
            out.send(nearby(*from, 16, p.dimension), out.share(sound));
            if (const auto meal = std::exchange(c.avatar->fruit_meal, {})) {
                bool arrived = false;
                for (const auto& action : meal->actions) {
                    if (std::holds_alternative<gameplay::food::Teleport>(action)) arrived = true;
                    else if (const auto* cue = std::get_if<gameplay::food::PlaySound>(&action); arrived && cue)
                        consumption_sound(*from, p.dimension, cue->sound, out);
                }
            }
            if (auto timer = std::exchange(c.avatar->fruit_cooldown, {}))
                c.avatar->cooldowns.start(id, std::move(*timer), wire_, out);
            else if (c.avatar->fruit_wait) out.send(id, wire_.cooldown("minecraft:chorus_fruit", c.avatar->fruit_wait));
        }
        for (const auto& packet : c.avatar->respawn_data) out.send(id, packet);
        c.avatar->respawn_data.clear();
    } catch (const std::exception& e) {
        if (!recover(e, "the state of a player")) throw;
        // An arrival cannot be repeated from the next state alone.
        auto& c = clients_.at(id);
        const auto now = engine.player(p.key());
        const auto* before = c.avatar && c.avatar->previous ? &*c.avatar->previous : nullptr;
        if (!now || !now->avatar || !before || c.first_vitals || c.transfer || p.dimension != now->avatar->dimension ||
            before->living.dead != now->avatar->living.dead || before->awaiting_credits != now->avatar->awaiting_credits) {
            lost.push_back(id);
            continue;
        }
        c.avatar->previous = now->avatar;
        c.avatar->events = {};
        c.avatar->protection.clear();
        stale(id);
        if (const auto seen = followers_.find(id); seen != followers_.end())
            for (const auto viewer : seen->second) stale(viewer);
    }
    // The sender can precede the victims in the player list. Wait for
    // every death announcement, then reply before publishing the drops.
    // A frozen prefix cannot commit these actions. Examine the command
    // records through the last requested verdict on this advance.
    player_receipts(engine, out, false);
    for (auto id : floating) {
        out.kick(id, "translate:multiplayer.disconnect.flying");
        leave(id, out);
    }
    expel(lost, out);
}

// Players at a place that this server cannot show.
void Sessions::expel(std::span<const ConnId> lost, net::Outbox& out) {
    for (auto id : lost) {
        out.kick(id, "Saved player unavailable in this world");
        leave(id, out);
    }
}

void Sessions::player_receipts(const runtime::Engine& engine, net::Outbox& out, bool after_slots) {
    if (!player_notices_.empty()) {
        for (const auto& e : engine.events()) {
            using enum TraceKind;
            if (e.kind != command_applied && e.kind != command_rejected) continue;
            auto& notice = player_notices_.front();
            // Item replies follow the changed slots. Keep subsequent
            // player receipts in admission order, even across this boundary.
            if (!after_slots && (notice.kind == PlayerNotice::Kind::clear ||
                                 notice.kind == PlayerNotice::Kind::give || notice.kind == PlayerNotice::Kind::item)) return;
            if (e.a < notice.next) continue;
            if (e.a != notice.next) throw std::logic_error("missing player command verdict");
            notice.applied |= e.kind == command_applied;
            notice.rejected |= e.kind == command_rejected;
            // One global write followed by individual forced changes in
            // login order. Each confirmed target gets its own mode frames.
            if (!notice.forced.empty() && e.kind == command_applied) {
                const auto following = notice.last - notice.next;
                if (following < notice.forced.size()) {
                    const auto& target = notice.forced[notice.forced.size() - 1 - following];
                    if (const auto* p = find(target.id)) mode_frames(*p, notice.mode, target.flags, out);
                }
            }
            if (notice.next++ != notice.last) continue;
            if (notice.kind == PlayerNotice::Kind::waypoint && notice.applied) {
                if (notice.transmitter.second.value) view_.refresh_transmitter(notice.transmitter, notice.last);
                else if (const auto target = clients_.find(notice.target); target != clients_.end() && target->second.locator)
                    target->second.locator->revision = notice.last;
            }
            if (notice.kind == PlayerNotice::Kind::clear)
                for (const auto id : notice.results) refresh_result(id, out);
            if (notice.kind == PlayerNotice::Kind::mode) mode_result(notice, out);
            else if (find(notice.sender)) {
                // Kill counts selected targets even if already dead.
                // Partial success still reports the original group size.
                if (notice.kind == PlayerNotice::Kind::default_mode && notice.rejected)
                    out.send(notice.sender, wire_.system_chat(
                        protocol::nbt::colored_text("Cannot change the default game mode.", "red")));
                else if (notice.kind == PlayerNotice::Kind::clear && notice.rejected)
                    out.send(notice.sender, wire_.system_chat(
                        protocol::nbt::colored_text("Could not clear all selected items.", "red")));
                else if (notice.kind == PlayerNotice::Kind::give && notice.rejected)
                    out.send(notice.sender, wire_.system_chat(
                        protocol::nbt::colored_text("Could not give all selected players their items.", "red")));
                else if (notice.kind == PlayerNotice::Kind::item && notice.rejected)
                    out.send(notice.sender, wire_.system_chat(
                        protocol::nbt::colored_text("Could not replace all items.", "red")));
                else if (notice.kind == PlayerNotice::Kind::waypoint && notice.rejected)
                    out.send(notice.sender, wire_.system_chat(command_feedback::diagnostic("",
                        {command_feedback::translated("argument.entity.notfound.entity")}, true).message));
                else if (notice.kind == PlayerNotice::Kind::spawnpoint && notice.rejected)
                    out.send(notice.sender, wire_.system_chat(
                        protocol::nbt::colored_text("Could not set all personal spawn points.", "red")));
                else if (notice.kind == PlayerNotice::Kind::item && notice.applied)
                    // An advancement for the item is announced first.
                    late_lines_.push_back({notice.sender, std::move(notice.reply)});
                else if (notice.kind == PlayerNotice::Kind::kill || notice.applied)
                    echo(notice.sender, out).send(notice.sender, notice.reply);
                else if (notice.kind == PlayerNotice::Kind::points)
                    out.send(notice.sender, wire_.system_chat(command_feedback::diagnostic("",
                        {command_feedback::translated("commands.experience.set.points.invalid")},
                        bundle_.protocol == 772).message));
                else out.send(notice.sender, wire_.system_chat(
                    protocol::nbt::colored_text("Cannot apply experience points at this level.", "red")));
            }
            player_notices_.pop_front();
            if (player_notices_.empty()) {
                defer_modes_ = false;
                break;
            }
        }
    }
}

void Sessions::packet(net::InboundEvent& event, net::Outbox& out, const Dispatch& dispatch,
                      const runtime::Engine* engine) {
    // Nothing in a packet is worth stopping the world for. Handling it can
    // change this session and the queue only, and a departure ends both.
    const auto close = [&](std::string_view reason) {
        out.kick(event.from, reason);
        leave(event.from, out);
    };
    try {
        const auto chatter = [&] {
            const auto it = clients_.find(event.from);
            return it == clients_.end() ? 0 : it->second.chatter;
        };
        const auto before = chatter();
        play_packet(event, out, dispatch, engine);
        // The message that goes too far has still been handled. Only a message
        // counts: a former operator may go on moving.
        if (const auto it = players_.find(event.from);
            it != players_.end() && chatter() > before && chats_too_much(it->second))
            close("translate:disconnect.spam");
    } catch (const std::overflow_error&) {
        close("Too many pending actions");
    } catch (const std::exception&) {
        close("The packet could not be processed");
    }
}

void Sessions::play_packet(net::InboundEvent& event, net::Outbox& out, const Dispatch& dispatch,
                           const runtime::Engine* engine) {
    const auto it = players_.find(event.from);
    if (it == players_.end()) return;
    auto& p = it->second;
    namespace refusal = server::refusal;
    const auto refused = [&](std::string_view reason) {
        out.kick(event.from, reason);
        leave(event.from, out);
    };
    auto packet = protocol::open_packet(std::get<net::Bytes>(event.payload));
    if (!packet || packet->id < 0) return refused(refusal::generic(refusal::unknown(packet ? packet->id : -1)));
    auto& fields = packet->fields;
    const auto packet_name = wire_.ids().name(protocol::State::play, protocol::Bound::serverbound, packet->id);
    if (!packet_name) return refused(refusal::generic(refusal::unknown(packet->id)));
    const auto malformed = [&] { refused(refusal::generic(refusal::undecodable(*packet_name))); };
    const auto oversized = [&] { refused(refusal::generic(refusal::oversized("play", *packet_name, fields.remaining()))); };
    if (packet->id == wire_.serverbound(protocol::State::play, "keep_alive")) {
        const auto reply = fields.i64();
        if (!reply) return malformed();
        if (fields.remaining()) return oversized();
        auto& client = clients_.at(event.from);
        // An answer to no question, or a wrong one, ends the connection.
        if (client.challenge != *reply) return refused("translate:disconnect.timeout");
        const auto delay = now_ - client.sent;
        if (delay >= config_.keep_alive_timeout) return;   // the next pulse ends it
        client.challenge.reset();
        auto& latency = players_.at(event.from).profile.latency;
        latency = static_cast<std::int32_t>((std::int64_t{latency} * 3 + std::chrono::duration_cast<std::chrono::milliseconds>(delay).count()) / 4);
        return;
    }
    if (const auto fault = rare_packet(p, *packet_name, fields, out, engine)) {
        if (!fault->empty()) refused(*fault);
        return;
    }
    if (wire_.is_chat_session(packet->id)) {
        // A key that is none is unreadable whether or not chat is verified.
        auto rest = fields;
        const auto profile = server::signed_chat::read_profile(rest);
        if (!profile || !auth::ChatKey::player(profile->public_key))
            return refused(refusal::generic(refusal::undecodable("chat_session_update")));
    }
    if (config_.verified_only) {
        if (wire_.is_chat_session(packet->id)) return update_chat_key(p, fields, out);
        if (wire_.is_chat_ack(packet->id)) return acknowledge_chat(p, fields, out);
    }
    if (wire_.is_completion(packet->id)) {
        const bool attributes = engine && config_.command_help && attribute_commands(*config_.command_help);
        auto request = wire_.read_completion(fields);
        if (!request) return malformed();
        if (fields.remaining()) return oversized();
        if (!may_suggest(clients_.at(event.from), request->text.size()))
            return out.send(event.from, wire_.suggestions(request->transaction, 0, 0, {}));
        if (attributes && (request->text.starts_with("/attribute ") || request->text.starts_with("attribute ")) &&
            attribute_matches(p, *request, *engine, out)) return;
        // Earlier rules and recorded projections have no such channel.
        if (scores_) complete_command(event.from, *request, engine, out);
        return;
    }
    auto& turn = clients_.at(event.from);
    const auto allowance = work_allowance(turn);
    auto left = allowance;
    const auto size = fields.remaining();
    auto decoded = wire_.parse_play(packet->id, fields, &left);
    spend_work(turn, allowance - left, size - fields.remaining());
    if (!decoded) return malformed();
    // Only a stack whose components were refused ends the reading early.
    const bool partial = *decoded && (std::visit([](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, server::intent::CreativeSlot>) return !value.refused.empty();
        else if constexpr (std::is_same_v<T, server::intent::ContainerClick>) return value.unknown;
        else return false;
    }, **decoded));
    if (fields.remaining() && !partial) return oversized();
    if (!*decoded) return;
    const auto& intent = **decoded;
    if (std::holds_alternative<server::intent::Command>(intent) || std::holds_alternative<server::intent::Chat>(intent))
        count_chat(event.from);
    // Legacy sessions must not forward entity uses to a custom dispatcher.
    if (std::holds_alternative<server::intent::Interact>(intent) && !avatars()) return;
    if (const auto* confirmation = std::get_if<server::intent::ConfirmTeleport>(&intent)) {
        // The first teleport is provisional until a same-tick handoff
        // observes the last move. Only the later correction can unlock play.
        if (clients_.at(event.from).awaiting_resume) return;
        if (confirmation->id == clients_.at(event.from).teleport) p.awaiting_position = false;
        return;
    }
    if (const auto* rate = std::get_if<server::intent::ChunkRate>(&intent)) {
        view_.received_chunks(event.from, rate->chunks);
        return;
    }
    if (const auto* settings = std::get_if<server::intent::ClientInformation>(&intent)) {
        // A preference change resizes only the camera at its accepted
        // position. It can't change the world's loading or simulation.
        const auto radius = camera_radius(settings->view_distance, config_.view_distance);
        if (radius != p.view_distance) {
            view_.move(p.id, {p.dimension, p.position, radius, config_.tracking_distance});
            if (player_range(radius) != player_range(p.view_distance)) resized_.insert(p.id);
            p.view_distance = radius;
        }
        if (p.skin_parts != settings->skin_parts || p.main_hand != settings->main_hand) moved_.insert(p.id);
        p.skin_parts = settings->skin_parts;
        const bool hat = (p.skin_parts & hat_layer) != 0;
        if (std::exchange(p.profile.show_hat, hat) != hat && current_roster(p, turn.live_settings)) {
            const auto update = out.share(wire_.player_info_hat(p.profile.uuid, hat));
            for (const auto& [peer, other] : players_)
                if (current_roster(other, clients_.at(peer).live_settings)) out.send(peer, update);
        }
        p.locale = settings->locale;
        p.main_hand = settings->main_hand;
        if (config_.query_enabled && p.allow_server_listings && !settings->allow_server_listings)
            listed_at_.reset();
        p.allow_server_listings = settings->allow_server_listings;
        p.chat_visibility = settings->chat_visibility;
        return;
    }
    // A place that is no number ends the connection. One that is only far away
    // is a step too fast, and the player returns to the last place.
    const auto broken = [](Vec3 at, float yaw, float pitch) {
        return std::isnan(at.x) || std::isnan(at.y) || std::isnan(at.z) || !std::isfinite(yaw) || !std::isfinite(pitch);
    };
    if (const auto* move = std::get_if<server::intent::MoveVehicle>(&intent);
        move && broken(move->position, move->yaw, move->pitch))
        return refused("translate:multiplayer.disconnect.invalid_vehicle_movement");
    if (auto* move = std::get_if<server::intent::Move>(&**decoded)) {
        const auto [yaw, pitch] = move->rotation.value_or(std::pair{0.f, 0.f});
        if (broken(move->position.value_or(Vec3{}), yaw, pitch))
            return refused("translate:multiplayer.disconnect.invalid_player_movement");
        if (p.awaiting_position) return;
        if (move->position && !valid_position(*move->position)) move->position = nearest_valid(*move->position);
    }
    if (std::holds_alternative<server::intent::Loaded>(intent)) return client_loaded(p);
    if (p.loading && needs_surroundings(intent)) return;
    const auto* move = std::get_if<server::intent::Move>(&intent);
    if ((move && ((move->position && *move->position != p.position) ||
                  (move->rotation && *move->rotation != std::pair{p.yaw, p.pitch}))) || std::holds_alternative<server::intent::MoveVehicle>(intent) ||
        std::holds_alternative<server::intent::Swing>(intent) || std::holds_alternative<server::intent::UseOn>(intent) ||
        std::holds_alternative<server::intent::Use>(intent) || std::holds_alternative<server::intent::Dig>(intent) ||
        std::holds_alternative<server::intent::Interact>(intent) || std::holds_alternative<server::intent::Command>(intent) ||
        std::holds_alternative<server::intent::Chat>(intent)) clients_.at(event.from).active = now_;
    if (chat(p, intent, out)) return;
    if (const auto* command = std::get_if<server::intent::Command>(&intent); command && config_.access) {
        const std::string_view text = command->text;
        const auto root = text.substr(0, text.find(' '));
        if (server::access::manages(root)) {
            auto told = echo(p.id, out);
            return admin_command(&p, text, told);
        }
        if (config_.control_request && (root == "tick" || root == "stop" || root == "save-all" ||
            root == "save-off" || root == "save-on")) {
            const bool authorized = can_control(p.id, root);
            if (authorized && text.size() <= 1024 && !command_feedback::illegal_chat_text(text) &&
                config_.control_request(p.id, text)) return;
            const auto reply = command_feedback::diagnostic(text, {command_feedback::translated(
                authorized ? "command.unknown.argument" : "command.unknown.command"), authorized ? root.size() : 0},
                bundle_.protocol == 772);
            control_reply(p.id, reply.message, out);
            if (reply.context) control_reply(p.id, *reply.context, out);
            return;
        }
    }
    // Commands answer for themselves when the queue is full.
    const auto* command = std::get_if<server::intent::Command>(&intent);
    if ((!command && (strained_ || !commands_.can_admit(1))) || !may_use(p, intent, engine)) return refuse(p, intent, out);
    if (command && (strained_ || !payload_fits(command->text.size())))
        return out.send(p.id, wire_.system_chat(protocol::nbt::colored_text("Command queue is full.", "red")));
    const auto first = commands_.next_admission();
    const auto before = payload_;
    if (dispatch) dispatch(event.arrival, p, intent);
    // Names and values in a command's text end up in what it admits, and a
    // selector can name far more than it says. Part of it may be reserved.
    if (command) {
        std::size_t bytes = 0;
        commands_.visit_from(first, [&](auto, const CommandBody& body, auto world) { bytes += encoded_size(body, world); });
        payload_ = std::max(payload_, before + bytes);
    }
}

std::uint64_t Sessions::take(net::Inbox& inbox, net::Outbox& out, const Dispatch& dispatch, Clock::time_point now) {
    if (avatars()) throw std::logic_error("persistent player sessions require process()");
    return consume(inbox, out, dispatch, now, nullptr);
}

std::uint64_t Sessions::consume(net::Inbox& inbox, net::Outbox& out, const Dispatch& dispatch, Clock::time_point now,
                                const runtime::Engine* engine) {
    // A turn that took long, for instance on a slow disk, may have held the
    // question back as well. Only a second of it counts against the players.
    if (const auto gap = now - now_; now_ != Clock::time_point{} && gap > std::chrono::seconds(1))
        for (auto& [id, client] : clients_)
            if (client.challenge) client.sent += gap - std::chrono::seconds(1);
    now_ = now;
    settle_releases();
    auto batch = inbox.take_batch();
    auto expected = cutoff_;
    for (const auto& event : batch.events) {
        if (expected == UINT64_MAX || event.arrival != ++expected) throw std::logic_error("noncontiguous play batch");
        if (const auto* join = std::get_if<net::JoinRequest>(&event.payload);
            join && (!join->peer || join->peer->id() != event.from))
            throw std::logic_error("mismatched play peer");
    }
    if (batch.cutoff != expected) throw std::logic_error("incorrect play cutoff");
    if (engine)
        for (auto& late : std::exchange(waiting_joins_, {})) {
            if (late.after == engine->time()) waiting_joins_.push_back(std::move(late));
            else join(late.id, std::move(late.request), out, engine, late.turns);
        }
    for (auto& event : batch.events) {
        if (auto* request = std::get_if<net::JoinRequest>(&event.payload)) join(event.from, std::move(*request), out, engine);
        else if (std::holds_alternative<net::Leave>(event.payload)) leave(event.from, out);
        else packet(event, out, dispatch, engine);
    }
    pulse(out);
    pass_loading();
    cutoff_ = batch.cutoff;
    return cutoff_;
}

void Sessions::pulse(net::Outbox& out) {
    finish_profile(out);
    if (config_.access && config_.access->entries().idle_minutes > 0) {
        const auto limit = config_.access->entries().idle_minutes;
        std::vector<ConnId> idle;
        for (const auto& [id, client] : clients_) {
            const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now_ - client.active);
            if (seconds.count() >= std::int64_t{60} * limit) idle.push_back(id);
        }
        for (auto id : idle) {
            out.kick(id, "translate:multiplayer.disconnect.idling");
            leave(id, out);
        }
    }
    std::vector<ConnId> expired;
    for (auto& [id, client] : clients_) {
        const auto elapsed = now_ - client.sent;
        if (client.challenge) {
            if (elapsed >= config_.keep_alive_timeout) expired.push_back(id);
        } else if (elapsed >= config_.keep_alive_interval) {
            client.sent = now_;
            client.challenge = static_cast<std::int64_t>(++nonce_);
            out.send(id, wire_.keep_alive(*client.challenge));
        }
    }
    for (auto id : expired) {
        out.kick(id, "translate:disconnect.timeout");
        leave(id, out);
    }
    // The player list shows the latency of everybody anew twice a minute.
    if (listing_order_.empty() || latency_told_ == Clock::time_point::min()) latency_told_ = now_;
    else if (now_ - latency_told_ >= std::chrono::seconds(30)) {
        latency_told_ = now_;
        std::vector<std::pair<protocol::Uuid, std::int32_t>> latencies;
        for (const auto id : listing_order_) {
            const auto& profile = players_.at(id).profile;
            latencies.emplace_back(profile.uuid, profile.latency);
        }
        const auto told = out.share(wire_.player_info_latency(latencies));
        for (const auto id : listing_order_) out.send(id, told);
    }
}

void Sessions::await_client(Player& p) noexcept {
    if (!avatars() || bundle_.rules->id != portal_rules) return;
    p.loading = ClientLoading::longest;
    p.loading_changed = true;
}

// A word in the same batch as the new body leaves nothing to announce,
// unless the save still holds the protection of an earlier session.
// Otherwise it takes its place before what the client does next.
void Sessions::client_loaded(Player& p) {
    if (!p.loading) return;
    p.loading = 0;
    p.loading_changed = !p.loading_changed || std::exchange(p.loading_kept, false);
    announce_loading(p);
}

void Sessions::announce_loading(Player& p) {
    if (!p.loading_changed || !commands_.can_admit(1)) return;
    StoredPlacement body;
    body.return_only = true;
    body.operation = ClientLoading{p.key(), p.loading};
    submit(commands_, p.dimension, {std::move(body)});
    p.loading_changed = false;
}

bool Sessions::needs_surroundings(const server::Intent& intent) noexcept {
    namespace input = server::intent;
    return std::visit([]<class T>(const T&) {
        return std::is_same_v<T, input::Move> || std::is_same_v<T, input::Dig> || std::is_same_v<T, input::UseOn> ||
               std::is_same_v<T, input::Use> || std::is_same_v<T, input::Interact> || std::is_same_v<T, input::Attack> ||
               std::is_same_v<T, input::Sneak> || std::is_same_v<T, input::Sprint> || std::is_same_v<T, input::Glide> ||
               std::is_same_v<T, input::MountJump> || std::is_same_v<T, input::VehicleInventory>;
    }, intent);
}

void Sessions::pass_loading() {
    for (auto& [_, p] : players_) {
        announce_loading(p);
        if (p.loading) --p.loading;
    }
}

void Sessions::prepare_tick() {
    ++advanced_;
    for (auto& [_, p] : players_) {
        if (!p.presence_dirty || !commands_.can_admit(1)) continue;
        submit(commands_, p.dimension, {PlayerPresence{key(p), p.position, p.profile.game_mode == 3, true, p.held}});
        p.presence_dirty = false;
    }
}

} // namespace circuit::view
