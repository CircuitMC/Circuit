// SPDX-License-Identifier: AGPL-3.0-only
#include "rig.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/view/command_help.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/entity_host.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cxxabi.h>
#include <iostream>
#include <ranges>
#include <sstream>
#include <typeinfo>

// The options of the last engine a world opened, for the engines beside it
// (--wrap in xmake.lua).
namespace circuit::runtime {
EngineFactory real_server() asm("__real__ZN7circuit7runtime21server_engine_factoryEv");
EngineFactory noted_server() asm("__wrap__ZN7circuit7runtime21server_engine_factoryEv");
namespace {
EngineOptions& noted_options() {
    static EngineOptions options;
    return options;
}
}
// An engine that only checks a save, on a thread of its own, can be interrupted.
template <class Options> bool played(const Options& options) {
    if constexpr (requires { options.interrupt; }) return !options.interrupt;
    else return true;
}
EngineFactory noted_server() {
    return [](const contracts::VersionBundle& bundle, std::uint64_t seed, const EngineOptions& options, const gameplay::WorldDump* state) {
        if (played(options)) noted_options() = options;
        return real_server()(bundle, seed, options, state);
    };
}
} // namespace circuit::runtime

// A crash here is one of the program, not of the machine, so nothing waits for
// the disk. A run opens its world several times and would spend most of its
// time there.
extern "C" {
int __wrap_fsync(int) { return 0; }
int __wrap_fdatasync(int) { return 0; }
int __wrap_syncfs(int) { return 0; }
int __wrap_sync_file_range(int, long, long, unsigned) { return 0; }
}

namespace circuit::test::soak {
namespace {
constexpr std::array<const char*, 3> names{"Alice", "Bob", "Cleo"};
constexpr std::uint64_t twin_life = 60;

const char* jar_of(std::string_view version) {
    return official_jar(version == "java-1.21.4" ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
}

std::shared_ptr<const server::ServerData> data_of(const app::Config& config) {
    static std::map<std::string, std::shared_ptr<const server::ServerData>> known;
    auto& data = known[config.version + config.packs.vanilla_jar.string()];
    if (!data) data = app::load_world_data(config);
    return data;
}

app::Config settings(const Script& script, const std::filesystem::path& root) {
    auto config = app::parse_config(std::format(
        "player-rules=v15\nentity-namespace=6514614b-38ea-4024-b27d-e4754881f540\nseed={}\nonline-mode=false\n"
        "allow-local-commands=true\nenable-command-block=true\nallow-flight=true\nview-distance=2\nsimulation-distance=1\n"
        "autosave-ticks=300\nlog-sync-ticks=1200\ngame-rule.spawnChunkRadius=0\ndifficulty=normal\nspawn-monsters=true\n"
        "omit-pristine-columns=true\nlevel-type=minecraft:flat\n"
        "generator-settings={{\"biome\":\"minecraft:plains\",\"lakes\":false,\"features\":false,\"structure_overrides\":[],\"layers\":["
        "{{\"block\":\"minecraft:bedrock\",\"height\":1}},{{\"block\":\"minecraft:dirt\",\"height\":2}},"
        "{{\"block\":\"minecraft:grass_block\",\"height\":1}}]}}\n", script.seed), {});
    config.version = script.version;
    config.world = root;
    if (const auto* jar = jar_of(script.version)) config.packs.vanilla_jar = jar;
    return config;
}

std::vector<std::string_view> words(std::string_view line) {
    std::vector<std::string_view> out;
    while (!line.empty()) {
        const auto end = line.find(' ');
        if (end) out.push_back(line.substr(0, end));
        if (end == line.npos) break;
        line.remove_prefix(end + 1);
    }
    return out;
}
template <class T> T number(std::string_view text) {
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) throw std::invalid_argument("not a number: " + std::string(text));
    return value;
}
std::string short_name(std::string_view kind) { return std::string(kind.starts_with("minecraft:") ? kind.substr(10) : kind); }
double square(Vec3 a, Vec3 b) { return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z); }

std::string type_name(const std::type_info& type) {
    int status{};
    char* text = abi::__cxa_demangle(type.name(), nullptr, nullptr, &status);
    std::string out = status ? type.name() : text;
    std::free(text);
    return out.substr(out.rfind(':') + 1);
}
// The first difference without the fields that are the same on both sides.
std::string difference(const WorldDump& mine, const WorldDump& theirs) {
    const auto text = first_difference(mine, theirs);
    const auto middle = text.find(" != ");
    if (middle == text.npos) return text.substr(0, 600);
    const auto left = words(std::string_view(text).substr(0, middle)), right = words(std::string_view(text).substr(middle + 4));
    std::string out;
    // Both sides name the same thing at the front, the left one also where it is.
    for (const auto word : left | std::views::take(5)) out += std::string(word.starts_with("uuid=") ? "" : word) + ' ';
    int shown = 0;
    for (const auto word : left) {
        const auto name = word.substr(0, word.find('=') + 1);
        const auto other = std::ranges::find_if(right, [&](auto w) { return !name.empty() && w.starts_with(name); });
        if (name.empty() || other == right.end() || *other == word || ++shown > 6) continue;
        out += std::format("{} and {}; ", word, other->substr(name.size()));
    }
    return shown ? out : text.substr(0, 600);
}

// Which entity or player a save would refuse, for the message.
std::string refused(const WorldDump& state, const VersionBundle& bundle) {
    for (const auto& level : state.levels)
        for (const auto& e : level.entities) {
            bool column{};
            const auto fault = saved_fault(e, {bundle, level.dimension, state.time, state.next_entity_id}, column);
            if (!fault) continue;
            const auto more = entity_payload_fault(e);
            return std::format(" ({}: {})", short_name(entity_kind_name(e.kind)),
                               e.last_tick > state.time ? "its last tick is still to come" : e.returns && e.returns <= state.time ? "due before now" :
                               more ? std::string(*more) : std::string(*fault));
        }
    for (const auto& p : state.players)
        if (p.avatar && !living::valid(*p.avatar))
            return std::format(" (a player{}{}{}{})", p.avatar->vehicle.value ? ", riding" : "", p.avatar->sleeping_at ? ", asleep" : "",
                               p.avatar->glide ? ", gliding" : "", p.avatar->living.dead ? ", dead" : "");
    return {};
}
} // namespace

std::string Failure::signature(bool placed) const {
    // Numbers change with every seed, those after a ~ do not.
    std::string out = kind + ": ";
    const auto text = std::string_view(what()).substr(0, 260);
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    for (std::size_t i = 0; i < text.size();) {
        if (!digit(text[i])) {
            out += text[i] == '\n' ? ' ' : text[i];
            ++i;
            continue;
        }
        const bool fixed = i && text[i - 1] == '~', hex = text.substr(i).starts_with("0x");
        const auto from = i;
        while (i < text.size() && (digit(text[i]) || (!fixed && (text[i] == '.' || text[i] == '-' || (text[i] >= 'a' && text[i] <= 'f'))) || (hex && i == from + 1))) ++i;
        out += fixed ? text.substr(from, i - from) : "#";
    }
    const auto place = placed ? this->place() : std::string();
    if (const auto end = place.find_first_of(" \n", 4); end != place.npos) out += " in " + place.substr(4, end - 4);
    return out;
}

void Tally::add(const Tally& o) {
    const auto merge = [](auto& to, const auto& from) { for (const auto& [name, n] : from) to[name] += n; };
    merge(verbs, o.verbs);
    merge(refused_verbs, o.refused_verbs);
    merge(kinds, o.kinds);
    merge(commands, o.commands);
    merge(rejected, o.rejected);
    merge(windows, o.windows);
    merge(kicks, o.kicks);
    merge(replies, o.replies);
    merge(riders, o.riders);
    merge(blocks, o.blocks);
    merge(mismatches, o.mismatches);
    merge(records, o.records);
    merge(spent, o.spent);
    ticks += o.ticks;
    checks += o.checks;
    restarts += o.restarts;
    runs += o.runs;
}
std::string Tally::text() const {
    std::string out = std::format("runs {}, ticks {}, checks {}, restarts {}\n", runs, ticks, checks, restarts);
    const auto list = [&](const char* title, const auto& map) {
        out += std::format("{} ({}):", title, map.size());
        for (const auto& [name, n] : map) out += std::format(" {}={}", name, n);
        out += '\n';
    };
    list("actions", verbs);
    list("actions without a target", refused_verbs);
    list("entities seen, in checks", kinds);
    list("riders", riders);
    list("block entities, in checks", blocks);
    list("commands", commands);
    list("commands the rules refused", rejected);
    list("windows", windows);
    list("kicks", kicks);
    list("command errors", replies);
    list("records", records);
    list("microseconds", spent);
    for (const auto& [name, n] : mismatches) out += std::format("{} times {}\n", n, name);
    return out;
}

Rig::Directory::Directory() {
    auto name = (std::filesystem::temp_directory_path() / "circuit-soak-XXXXXX").string();
    require(::mkdtemp(name.data()), "create a world directory");
    path = name;
}
Rig::Directory::~Directory() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
}

// Turns an exception into a failure of the given kind.
// `hint` adds what only the caller knows to the message.
template <class F, class Hint> auto Rig::guard(const char* kind, F&& body, Hint&& hint) {
    forget_place();
    struct Watch {
        std::uint64_t& sum;
        std::chrono::steady_clock::time_point start{std::chrono::steady_clock::now()};
        ~Watch() { sum += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()); }
    } watch{tally_.spent[kind]};
    try {
        return body();
    } catch (const Failure&) {
        throw;
    } catch (const std::exception& e) {
        auto place = last_place();
        Failure failure(kind, e.what() + hint());
        failure.thrown = std::move(place);
        failure.aside = std::exchange(aside_, {});
        throw failure;
    }
}

Rig::Rig(const Script& script, Tally& tally)
    : config_(settings(script, dir_.path)), data_(data_of(config_)), wire_(config_.bundle().protocol), every_(script.every), oracle_(script.oracle), tally_(tally) {
    for (std::size_t i = 0; i < most_players; ++i) {
        puppets_[i].key = {1, 5 + i};
        puppets_[i].name = names[i];
    }
    ++tally_.runs;
    loud_ = detail::enabled("CIRCUIT_SOAK_LOG");
    guard("open", [&] { open(); });
    if (oracle_) add_oracle(engine().dump());
}
Rig::~Rig() = default;

void Rig::add_oracle(const WorldDump& state) {
    followers_.push_back({"the oracle", oracle::oracle_engine_factory()(bundle(), config_.seed, runtime::noted_options(), &state), 0});
}

void Rig::open() {
    world_ = std::make_unique<app::World>(config_, *data_, app::World::Open::play);
    const auto menu = view::operator_menu(bundle(), world_->difficulty(), true, true,
        {.effects = true, .spawnpoint = true, .recipes = data_->game && data_->recipe_book, .spectate = true, .attributes = true,
         .items = true, .clear = true, .default_mode = true, .give = true, .block_source = true, .block_target = true, .data = true,
         .player_data = true, .storage = true, .entity_data = true, .advancements = true,
         .loot = data_->game && !data_->game->reward_tables.empty(), .locate = true, .teams = true, .criteria = true,
         .dialogs = true, .waypoints = true, .transfer = true, .administration = true, .operations = true, .permission = 4});
    view::Sessions::Config options{8, config_.view, config_.simulation, 128, world_->next_ticket(),
                                   [](const auto& who) { return Vec3{8.5 + (who.name == "Bob" ? 2 : who.name == "Cleo" ? -2 : 0), floor, 8.5}; }};
    options.data = data_;
    options.entity_occupied = [this](protocol::Uuid uuid) { return world_->entity_occupied(uuid); };
    options.allow_local_commands = options.command_blocks = options.allow_flight = true;
    options.difficulty = world_->difficulty();
    options.flat_biome = world_->flat_biome();
    options.biomes = world_->biomes();
    options.stored_biomes = world_->stored_biomes();
    options.hashed_seed = world_->hashed_seed();
    options.local_seed = world_->seed();
    options.tool_seed = config_.seed;
    options.command_help = menu.help;
    options.host_rules = world_->host_rules();
    options.template_file = [this](std::string_view name) { return world_->template_file(name); };
    // A server reports such a mismatch and goes on, and so does the run, which
    // may meet something worse. It is a defect all the same.
    options.presentation_fault = [this](std::string_view report) {
        auto place = last_place();
        Failure failure("shown", std::string(report));
        failure.thrown = std::move(place);
        ++tally_.mismatches[failure.signature(false)];
        if (loud_) std::cout << report << '\n';
        if (mismatch_) return;
        failure.line = line_;
        failure.tick = turns_;
        mismatch_ = std::move(failure);
    };
    sessions_ = std::make_unique<view::Sessions>(bundle(), std::move(options), world_->commands());
    sessions_->restore(world_->session_state());
    network_ = std::make_unique<MemoryNetwork>();
    out_ = std::make_unique<MemoryOutbox>(*network_);
    for (auto& p : puppets_) p = Puppet{.key = p.key, .name = p.name};
    frozen_ = open_tick_ = false;
    steps_ = 0;
    staged_.clear();
}

void Rig::close() {
    sessions_.reset();
    out_.reset();
    network_.reset();
    world_.reset();
}

void Rig::restart(bool clean) {
    ++tally_.restarts;
    if (clean) {
        if (frozen_) {
            frozen_ = false;
            sessions_->ticking({20, false, 0}, view::Sessions::TickNotice::none, *out_);
        }
        for (auto& p : puppets_) if (p.online) network_->leave(p.id), p.online = false;
        tick();
        tick();
        guard("save", [&] { world_->save(sessions_->next_ticket(), app::World::SavePoint::shutdown, sessions_->forced_chunk_saves()); });
    } else if (open_tick_) {
        // Recovery closes the tick that a frozen world had begun.
        for (auto& f : followers_) guard(f.left ? "twin" : "oracle", [&] { f.engine->advance({}); });
    }
    // Nobody but a follower holds the state of a tick that is still open.
    std::optional<WorldDump> before;
    if (clean || !open_tick_) before = engine().dump();
    else if (!followers_.empty()) before = followers_.front().engine->dump();
    close();
    guard("open", [&] {
        const app::World again(config_, *data_, app::World::Open::existing);
        const auto after = again.read_engine().dump();
        // A clean stop projects a few fields that only a crash has to keep.
        if (before && (clean ? after.players != before->players : after != *before))
            throw Failure("reopened", difference(*before, after));
    });
    guard("open", [&] { open(); });
    if (clean) {
        // The stopped world is where everybody goes on from.
        const auto state = engine().dump();
        followers_.clear();
        if (oracle_) add_oracle(state);
    } else followers_.resize(oracle_ ? 1 : 0);
    hot_ = 3;
}

protocol::Writer Rig::packet(std::string_view name) const {
    protocol::Writer w;
    w.varint(wire_.serverbound(protocol::State::play, name));
    return w;
}
void Rig::send(Puppet& p, protocol::Writer& w) { network_->receive(p.id, w.take()); }

std::optional<PlayerAvatar> Rig::avatar(const Puppet& p) const {
    const auto body = engine().player(p.key);
    return body ? body->avatar : std::nullopt;
}

std::vector<Entity> Rig::near(DimensionId level, Vec3 at, double distance) const {
    std::vector<std::pair<double, Entity>> found;
    engine().visit_loaded_entities(level, [&](const Entity& e) {
        if (const auto d = square(e.position, at); d <= distance * distance) found.emplace_back(d, e);
    });
    std::ranges::sort(found, [](const auto& a, const auto& b) { return a.first != b.first ? a.first < b.first : a.second.id < b.second.id; });
    std::vector<Entity> out;
    out.reserve(found.size());
    for (auto& [_, e] : found) out.push_back(std::move(e));
    return out;
}

std::optional<std::pair<Entity, std::int32_t>> Rig::target(const Puppet& p, std::string_view kind, int n) const {
    const auto a = avatar(p);
    if (!a) return {};
    for (auto& e : near(a->dimension, a->position, 24)) {
        if (kind != "any" && short_name(entity_kind_name(e.kind)) != kind) continue;
        const auto number = p.numbers.find(e.uuid);
        if (number == p.numbers.end() || n-- > 0) continue;
        return std::pair{std::move(e), number->second};
    }
    return {};
}

// The top of what carries a player, at most a few blocks further down.
double Rig::support(DimensionId level, Vec3 at) const {
    const auto feet = block_of(at);
    double best = at.y - 5;
    for (int x = static_cast<int>(std::floor(at.x - .3)); x <= static_cast<int>(std::floor(at.x + .3)); ++x)
        for (int z = static_cast<int>(std::floor(at.z - .3)); z <= static_cast<int>(std::floor(at.z + .3)); ++z)
            for (int y = feet.y; y > feet.y - 6; --y) {
                if (!bundle().shape(level).contains_y(y)) break;
                const auto state = engine().block(level, {x, y, z});
                if (!state) return at.y;
                double top = -1;
                for (const auto& box : physics::collision_boxes(*state, bundle().id.contains("1.21.4") ? "1.21.4" : "1.21.8"))
                    if (y + box.max_y <= at.y + 1e-6) top = std::max<double>(top, box.max_y);
                if (top >= 0) {
                    best = std::max(best, y + top);
                    break;
                }
            }
    return best;
}

// The client of a player who has nothing to stand on falls.
void Rig::physics(Puppet& p) {
    const auto a = avatar(p);
    if (!a || a->living.dead || a->vehicle.value || a->sleeping_at || a->game_mode == 1 || a->game_mode == 3 || a->awaiting_credits || p.moved) {
        if (p.moved) p.fall = 0;
        return;
    }
    const auto ground = support(a->dimension, a->position);
    if (p.spring) p.fall = -*std::exchange(p.spring, std::nullopt);
    else if (ground >= a->position.y - 1e-6) {
        p.fall = 0;
        return;
    }
    else p.fall = (p.fall + .08) * .98;
    const auto y = std::max(ground, a->position.y - p.fall);
    auto w = packet("move_player_pos");
    send(p, w.f64(a->position.x).f64(y).f64(a->position.z).u8(y == ground ? 1 : 0));
}

void Rig::listen(Puppet& p) {
    const auto& got = network_->delivered(p.id);
    const auto& ids = wire_.ids();
    const auto id = [&](std::string_view name) { return ids.id(protocol::State::play, protocol::Bound::clientbound, name); };
    static thread_local std::int32_t version{};
    static thread_local std::array<std::int32_t, 12> known{};
    if (version != wire_.protocol()) {
        version = wire_.protocol();
        known = {id("add_entity"), id("remove_entities"), id("player_position"), id("keep_alive"), id("open_screen"), id("container_set_content"),
                 id("container_set_slot"), id("container_close"), id("horse_screen_open"), id("login"), id("respawn"), id("system_chat")};
    }
    for (; p.read < got.frames.size(); ++p.read) {
        protocol::FrameDecoder decoder;
        decoder.set_compression(network_->threshold());
        decoder.feed(got.frames[p.read]).value();
        while (true) {
            auto frame = decoder.next().value();
            if (!frame) break;
            auto open = protocol::open_packet(*frame).value();
            const auto which = std::ranges::find(known, open.id) - known.begin();
            auto& r = open.fields;
            switch (which) {
            case 0: {
                const auto n = r.varint().value();
                const auto uuid = r.uuid().value();
                p.numbers[{uuid.high, uuid.low}] = n;
                break;
            }
            case 1:
                for (auto n = r.varint().value(); n > 0; --n) {
                    const auto gone = r.varint().value();
                    std::erase_if(p.numbers, [&](const auto& e) { return e.second == gone; });
                }
                break;
            case 2: {
                auto w = packet("accept_teleportation");
                send(p, w.varint(r.varint().value()));
                break;
            }
            case 3: {
                auto w = packet("keep_alive");
                send(p, w.i64(r.i64().value()));
                break;
            }
            case 4:
                p.window = r.varint().value();
                p.screen = std::to_string(r.varint().value());
                ++tally_.windows["menu " + p.screen];
                p.slots = 0;
                break;
            case 5: {
                const auto window = r.varint().value();
                if (window != p.window) break;
                p.state = r.varint().value();
                p.slots = r.varint().value();
                break;
            }
            case 6: {
                const auto window = r.varint().value();
                if (window == p.window) p.state = r.varint().value();
                break;
            }
            case 7: p.window = p.slots = 0; break;
            case 8:
                p.window = r.varint().value();
                p.screen = "mount";
                ++tally_.windows["mount"];
                p.slots = 0;
                break;
            case 9: p.self = r.i32().value(); [[fallthrough]];
            case 10: {
                p.numbers.clear();
                p.window = p.slots = 0;
                auto w = packet("player_loaded");
                send(p, w);
                break;
            }
            case 11: {
                // The key of a translated message, by its letters.
                std::string text;
                for (const auto b : *frame) if (const auto ch = std::to_integer<char>(b); ch >= ' ' && ch <= '~') text += ch;
                if (loud_) std::cout << "    " << p.name << " reads " << text.substr(0, 300) << '\n';
                for (const char* key : {"commands.", "argument.", "command.", "parsing."})
                    if (const auto at = text.find(key); at != text.npos) {
                        if (text.find(".success") != text.npos || text.find("red") == text.npos) break;
                        const auto end = text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ._", at);
                        ++tally_.replies[p.asked + ":" + text.substr(at, end - at)];
                        break;
                    }
                break;
            }
            default: break;
            }
        }
    }
    if (got.kicked) {
        ++tally_.kicks[*got.kicked];
        p.online = false;
    }
}

std::vector<Command> Rig::pending() const {
    std::vector<Command> out;
    (void)world_->commands().all_pending([&](std::uint64_t admission, const CommandBody& body, DimensionId level) {
        out.push_back({admission, body, level});
        return true;
    });
    return out;
}

void Rig::count(const std::vector<Command>& batch) {
    for (const auto& c : batch) contracts::visit([&](const auto& body) { ++tally_.commands[type_name(typeid(body))]; }, c.body);
}

void Rig::follow(const std::vector<Command>& batch) {
    for (auto& f : followers_) {
        guard(f.left ? "twin" : "oracle", [&] { f.engine->advance(batch); });
        const auto& mine = engine().events();
        const auto& theirs = f.engine->events();
        if (mine == theirs) continue;
        const auto [a, b] = std::ranges::mismatch(mine, theirs);
        const auto show = [](auto at, auto end) {
            return at == end ? std::string("nothing") : std::format("event ~{} (a={}, b={})", static_cast<int>(at->kind), at->a, at->b);
        };
        throw Failure("events", std::format("the runtime and {} differ in their events: {} and {}", f.name, show(a, mine.end()), show(b, theirs.end())));
    }
}

void Rig::follow_prefix(const std::vector<Command>& batch, const runtime::CommandPrefix& receipt) {
    for (auto& f : followers_)
        guard(f.left ? "twin" : "oracle", [&] {
            if (f.engine->apply_command_prefix(batch) != receipt)
                throw Failure("prefix", "the runtime and " + f.name + " answer a group of commands differently");
        });
}

void Rig::normal_turn() {
    auto& s = *sessions_;
    auto& w = *world_;
    const auto now = view::Sessions::Clock::time_point{} + std::chrono::milliseconds(50 * turns_);
    guard("input", [&] { s.process(*network_, *out_, w.read_engine(), {}, now); });
    bool prepared = false;
    if (!open_tick_ && s.can_commit_teleports()) {
        guard("prepare", [&] { s.prepare_tick(w.read_engine()); });
        prepared = true;
        if (s.can_commit_teleports()) {
            const auto group = guard("prefix", [&] { return w.apply_teleports(s.next_ticket(), false); });
            if (group) {
                count(group->admitted);
                guard("publish", [&] { s.commit_teleports(group->admitted, group->receipt, *out_); });
                out_->flush();
                follow_prefix(group->admitted, group->receipt);
            }
        }
    }
    if (!prepared) guard("prepare", [&] { s.prepare_tick(w.read_engine()); });
    auto batch = std::exchange(staged_, {});
    for (auto& c : pending()) batch.push_back(std::move(c));
    count(batch);
    try {
        guard("advance", [&] { w.advance(); });
    } catch (Failure& failure) {
        if (!oracle_) throw;
        try {
            followers_.front().engine->advance(batch);
            failure.aside = "the oracle runs the tick";
        } catch (const std::exception& e) {
            failure.aside = std::string("the oracle throws: ") + e.what();
        }
        throw;
    }
    open_tick_ = false;
    for (const auto& e : engine().events()) {
        ++tally_.records[std::string(contracts::kind_name(e.kind))];
        if (e.kind == TraceKind::command_rejected) {
            const auto it = std::ranges::find(batch, e.a, &Command::admission);
            if (it != batch.end())
                contracts::visit([&](const auto& body) {
                    ++tally_.rejected[std::format("{}:{}", type_name(typeid(body)), error_name(static_cast<ErrorCode>(e.b)))];
                    if (loud_) std::cout << "    refused " << type_name(typeid(body)) << " a=" << e.a << " " << error_name(static_cast<ErrorCode>(e.b)) << '\n';
                }, it->body);
        }
    }
    follow(batch);
    guard("save", [&] { w.save_if_due(s.next_ticket(), s.forced_chunk_saves()); });
}

void Rig::frozen_turn() {
    auto& s = *sessions_;
    auto& w = *world_;
    const auto now = view::Sessions::Clock::time_point{} + std::chrono::milliseconds(50 * turns_);
    guard("input", [&] { s.process(*network_, *out_, w.read_engine(), {}, now); });
    guard("prepare", [&] {
        s.prepare_frozen();
        if (w.can_tick_frozen_players()) s.prepare_frozen_players(w.read_engine());
    });
    const auto before = pending();
    const auto group = guard("prefix", [&] { return w.apply_frozen(s.next_ticket()); });
    if (!w.commands().size()) staged_.insert(staged_.end(), before.begin(), before.end());
    if (group) {
        if (group->admitted.size() != staged_.size()) throw Failure("rig", "the group of a frozen turn is not what was taken");
        count(group->admitted);
        staged_.clear();
        open_tick_ = true;
        guard("publish", [&] { s.commit_prefix(group->admitted, group->receipt); });
        follow_prefix(group->admitted, group->receipt);
    }
}

void Rig::tick() {
    ++turns_;
    ++tally_.ticks;
    for (auto& p : puppets_) {
        if (p.online) physics(p);
        p.moved = false;
    }
    const bool run = !frozen_ || steps_;
    if (run) normal_turn();
    else frozen_turn();
    guard("publish", [&] { sessions_->publish(world_->read_engine(), *out_); });
    out_->flush();
    if (frozen_ && steps_ && !--steps_) sessions_->ticking({20, true, 0}, view::Sessions::TickNotice::none, *out_);
    for (auto& p : puppets_) if (p.online) listen(p);
    if (run) {
        if (hot_ > 0 || engine().time() % every_ == 0) check();
        if (hot_ > 0) --hot_;
    }
}

void Rig::check() {
    ++tally_.checks;
    const auto state = guard("dump", [&] { return engine().dump(); });
    for (const auto& level : state.levels) {
        for (const auto& e : level.entities) {
            const auto name = short_name(entity_kind_name(e.kind));
            ++tally_.kinds[name];
        }
        for (const auto& [_, cell] : level.block_entities) ++tally_.blocks[std::to_string(static_cast<int>(cell.kind))];
    }
    for (const auto& p : state.players)
        if (p.avatar && p.avatar->vehicle.value)
            for (const auto& e : state.level(p.avatar->dimension).entities)
                if (e.id == p.avatar->vehicle) ++tally_.riders["player on " + short_name(entity_kind_name(e.kind))];
    guard("differ", [&] {
        for (auto& f : followers_)
            if (const auto theirs = f.engine->dump(); theirs != state)
                throw Failure(f.left ? "twin" : "differ", std::format("{} holds another state: {}", f.name, difference(state, theirs)));
    });
    std::expected<storage::Checkpoint, std::string> opened;
    const auto bytes = guard("encode", [&] {
        return storage::encode_checkpoint({std::string(bundle().id), std::string(bundle().rules->id), config_.seed, state, {}}, {.compression_level = 0});
    }, [&] { return refused(state, bundle()); });
    guard("decode", [&] {
        opened = storage::decode_checkpoint(bytes, {.expected_entity_namespace = state.entity_namespace});
        if (!opened) throw std::runtime_error(opened.error());
        if (opened->state != state) throw std::runtime_error("another state: " + difference(state, opened->state));
    }, [&] { return refused(state, bundle()); });
    auto twin = guard("restore", [&] {
        auto engine = runtime::real_server()(bundle(), config_.seed, runtime::noted_options(), &opened->state);
        if (const auto now = engine->dump(); now != state) throw std::runtime_error("another state: " + difference(state, now));
        return engine;
    });
    // The youngest twin replaces the one that has run long enough.
    if (!followers_.empty() && followers_.back().left) {
        auto& old = followers_.back();
        if (engine().time() < old.left) return;
        followers_.pop_back();
    }
    followers_.push_back({"the reopened world", std::move(twin), engine().time() + twin_life});
}

void Rig::finish() {
    ++line_;
    if (frozen_) {
        frozen_ = false;
        sessions_->ticking({20, false, 0}, view::Sessions::TickNotice::none, *out_);
    }
    tick();
    check();
    restart(false);
    for (int i = 0; i < 3; ++i) tick();
    restart(true);
    for (int i = 0; i < 3; ++i) tick();
}

void Rig::approach(Puppet& p, Vec3 to, double distance) {
    const auto a = avatar(p);
    if (!a || a->vehicle.value || a->living.dead || p.moved) return;
    const auto dx = to.x - a->position.x, dz = to.z - a->position.z;
    const auto away = std::hypot(dx, dz);
    const auto yaw = static_cast<float>(std::atan2(-dx, dz) * 180 / 3.14159265358979);
    const auto pitch = static_cast<float>(-std::atan2(to.y + .5 - a->position.y - 1.62, std::max(away, .1)) * 180 / 3.14159265358979);
    const auto go = std::clamp(away - distance, 0., 8.);
    auto w = packet("move_player_pos_rot");
    send(p, w.f64(a->position.x + (away > 0 ? dx / away * go : 0)).f64(a->position.y).f64(a->position.z + (away > 0 ? dz / away * go : 0))
               .f32(yaw).f32(pitch).u8(a->on_ground ? 1 : 0));
    p.moved = go > 0;
}

bool Rig::run(std::string_view line) {
    ++line_;
    const auto w = words(line);
    if (w.empty()) return false;
    if (loud_) {
        std::cout << "[" << (world_ && !world_->has_open_tick() ? engine().time() : 0) << "] " << line << '\n';
        for (const auto& p : puppets_)
            if (const auto a = p.online && !world_->has_open_tick() ? avatar(p) : std::nullopt)
                std::cout << std::format("    {} at {:.2f} {:.2f} {:.2f} mode {} on {} health {} window {}\n", p.name, a->position.x, a->position.y,
                                         a->position.z, a->game_mode, a->vehicle.value, a->living.health, p.window);
    }
    const auto done = [&](std::string_view verb, bool ok) {
        ++(ok ? tally_.verbs : tally_.refused_verbs)[std::string(verb)];
        return ok;
    };
    if (w[0] == "wait") {
        for (int n = w.size() > 1 ? number<int>(w[1]) : 1; n > 0; --n) tick();
        return true;
    }
    if (w[0] == "crash" || w[0] == "restart") {
        restart(w[0] == "restart");
        return done(w[0], true);
    }
    if (w[0] == "save") {
        if (world_->has_open_tick()) return done(w[0], false);
        guard("save", [&] { world_->save(sessions_->next_ticket(), app::World::SavePoint::checkpoint, sessions_->forced_chunk_saves()); });
        return done(w[0], true);
    }
    if (w[0] == "freeze" || w[0] == "thaw" || w[0] == "step") {
        if (w[0] != "step") frozen_ = w[0] == "freeze", steps_ = 0;
        else if (frozen_) steps_ = w.size() > 1 ? number<std::uint32_t>(w[1]) : 1;
        else return done(w[0], false);
        sessions_->ticking({20, frozen_, steps_}, view::Sessions::TickNotice::state, *out_);
        return done(w[0], true);
    }
    // Everything else is done by a player: "<name> <verb> ...".
    const auto found = std::ranges::find(puppets_, w[0], &Puppet::name);
    if (found == puppets_.end() || w.size() < 2) throw std::invalid_argument("unknown line: " + std::string(line));
    auto& p = *found;
    const auto verb = w[1];
    const auto word = [&](std::size_t i) { return i < w.size() ? w[i] : std::string_view("0"); };
    const auto integer = [&](std::size_t i) { return number<int>(word(i)); };
    const auto real = [&](std::size_t i) { return number<double>(word(i)); };
    if (verb == "join") {
        if (p.online) return done(verb, false);
        const auto peer = network_->connect(bundle().protocol);
        p = Puppet{.key = p.key, .name = p.name, .id = peer->id(), .online = true};
        network_->admit({peer, {protocol::Uuid{p.key.hi, p.key.lo}.text(), p.name, false, {}}, "en_us", 2, 127, 1});
        hot_ = 4;
        return done(verb, true);
    }
    if (!p.online) return done(verb, false);
    if (verb == "leave") {
        network_->leave(p.id);
        p.online = false;
        hot_ = 4;
        return done(verb, true);
    }
    auto out = protocol::Writer();
    const auto write = [&](std::string_view name) -> protocol::Writer& { return out = packet(name); };
    const auto finish = [&] {
        send(p, out);
        return done(verb, true);
    };
    if (verb == "op") {
        const auto at = line.find(" op ") + 4;
        const auto text = line.substr(at);
        p.asked = text.substr(0, text.find(' '));
        ++tally_.verbs["/" + p.asked];
        write("chat_command").string(std::string(text), 32767);
        return finish();
    }
    const auto body = avatar(p);
    if (!body) return done(verb, false);
    const bool old = bundle().protocol == 769;
    const auto action = [&](int modern, int first, int boost = 0) {
        write("player_command").varint(p.self).varint(old ? first : modern).varint(boost);
        return finish();
    };
    const auto dig = [&](int status, BlockPos at = {}, int face = 0) {
        write("player_action").varint(status).position({at.x, at.y, at.z}).i8(static_cast<std::int8_t>(face)).varint(++p.sequence);
        return finish();
    };
    if (verb == "hit" || verb == "touch") {
        const auto found_target = target(p, word(2), integer(3));
        if (!found_target) return done(verb, false);
        const auto& [e, n] = *found_target;
        approach(p, e.position, 1.6);
        if (verb == "hit") {
            write("interact").varint(n).varint(1).boolean(false);
            send(p, out);
            write("swing").varint(0);
            return finish();
        }
        const int hand = integer(4);
        const bool sneaking = integer(5) != 0;
        write("interact").varint(n).varint(2).f32(.1f).f32(.6f).f32(.1f).varint(hand).boolean(sneaking);
        send(p, out);
        write("interact").varint(n).varint(0).varint(hand).boolean(sneaking);
        return finish();
    }
    if (verb == "move") { // dx dy dz
        if (body->vehicle.value) return done(verb, false);
        const Vec3 to{body->position.x + real(2), body->position.y + real(3), body->position.z + real(4)};
        write("move_player_pos").f64(to.x).f64(to.y).f64(to.z).u8(real(3) == 0 ? 1 : 0);
        p.moved = true;
        return finish();
    }
    if (verb == "look") {
        write("move_player_rot").f32(static_cast<float>(real(2))).f32(static_cast<float>(real(3))).u8(1);
        return finish();
    }
    if (verb == "jump") {
        p.spring = .42;
        return done(verb, true);
    }
    if (verb == "use") { // hand yaw pitch
        write("use_item").varint(integer(2)).varint(++p.sequence).f32(static_cast<float>(real(3))).f32(static_cast<float>(real(4)));
        return finish();
    }
    if (verb == "useon") { // x y z face hand
        const BlockPos at{integer(2), integer(3), integer(4)};
        approach(p, {at.x + .5, static_cast<double>(at.y), at.z + .5}, 2.);
        write("use_item_on").varint(integer(6)).position({at.x, at.y, at.z}).varint(integer(5)).f32(.5f).f32(.6f).f32(.5f)
            .boolean(false).boolean(false).varint(++p.sequence);
        return finish();
    }
    if (verb == "release") return dig(5);
    if (verb == "swap") return dig(6);
    if (verb == "drop") return dig(integer(2) ? 3 : 4);
    if (verb == "dig" || verb == "dug") {
        const BlockPos at{integer(2), integer(3), integer(4)};
        if (verb == "dig") approach(p, {at.x + .5, static_cast<double>(at.y), at.z + .5}, 2.);
        return dig(verb == "dig" ? 0 : 2, at, 1);
    }
    if (verb == "hold") {
        write("set_carried_item").i16(static_cast<std::int16_t>(integer(2)));
        return finish();
    }
    if (verb == "swing") {
        write("swing").varint(integer(2));
        return finish();
    }
    if (verb == "click") { // slot button mode; a slot from the end when negative
        auto slot = integer(2);
        if (slot < 0 && slot != -999) slot += p.window ? p.slots : 46;
        write("container_click").varint(p.window).varint(p.state).i16(static_cast<std::int16_t>(slot)).i8(static_cast<std::int8_t>(integer(3)))
            .varint(integer(4)).varint(0).u8(0);
        return finish();
    }
    if (verb == "close") {
        write("container_close").varint(p.window);
        p.window = p.slots = 0;
        return finish();
    }
    if (verb == "button") {
        write("container_button_click").varint(p.window).varint(integer(2));
        return finish();
    }
    if (verb == "trade") {
        write("select_trade").varint(integer(2));
        return finish();
    }
    if (verb == "rename") {
        write("rename_item").string(std::string(word(2)), 32767);
        return finish();
    }
    if (verb == "recipe") {
        write("place_recipe").varint(p.window).varint(integer(2)).boolean(integer(3) != 0);
        return finish();
    }
    if (verb == "beacon") {
        write("set_beacon").boolean(true).varint(integer(2)).boolean(integer(3) >= 0);
        if (integer(3) >= 0) out.varint(integer(3));
        return finish();
    }
    if (verb == "bundle") {
        write("bundle_item_selected").varint(integer(2)).varint(integer(3));
        return finish();
    }
    if (verb == "crafter") {
        write("container_slot_state_changed").varint(integer(2)).varint(p.window).boolean(integer(3) != 0);
        return finish();
    }
    if (verb == "steer") { // forward backward left right jump shift sprint, from bit 0
        const auto bits = integer(2);
        if (old && (bits & 0x20)) {
            write("player_command").varint(p.self).varint(0).varint(0);
            send(p, out);
        }
        write("player_input").u8(static_cast<std::uint8_t>(bits));
        if (bits & 0x20) hot_ = std::max(hot_, 2);
        return finish();
    }
    if (verb == "sneak") {
        if (old) write("player_command").varint(p.self).varint(integer(2) ? 0 : 1).varint(0);
        else write("player_input").u8(integer(2) ? 0x20 : 0);
        return finish();
    }
    if (verb == "sprint") return integer(2) ? action(1, 3) : action(2, 4);
    if (verb == "wake") return action(0, 2);
    if (verb == "leap") return action(3, 5, integer(2));
    if (verb == "land") return action(4, 6);
    if (verb == "stable") return action(5, 7);
    if (verb == "glide") return action(6, 8);
    if (verb == "drive") { // dx dy dz
        if (!body->vehicle.value) return done(verb, false);
        const auto hull = engine().entity(body->dimension, body->vehicle);
        if (!hull) return done(verb, false);
        write("move_vehicle").f64(hull->position.x + real(2)).f64(hull->position.y + real(3)).f64(hull->position.z + real(4))
            .f32(static_cast<float>(real(5))).f32(0).boolean(true);
        return finish();
    }
    if (verb == "paddle") {
        write("paddle_boat").boolean(integer(2) != 0).boolean(integer(3) != 0);
        return finish();
    }
    if (verb == "respawn") {
        write("client_command").varint(0);
        hot_ = 4;
        return finish();
    }
    if (verb == "fly") {
        write("player_abilities").u8(integer(2) ? 2 : 0);
        return finish();
    }
    if (verb == "sign") {
        write("sign_update").position({integer(2), integer(3), integer(4)}).boolean(true);
        for (int i = 0; i < 4; ++i) out.string(i ? "" : std::string(word(5)), 384);
        return finish();
    }
    if (verb == "book") { // slot title-or-nothing
        write("edit_book").varint(integer(2)).varint(1).string("page", 1024).boolean(w.size() > 3);
        if (w.size() > 3) out.string(std::string(word(3)), 32);
        return finish();
    }
    if (verb == "pick") {
        const auto found_target = target(p, word(2), 0);
        if (!found_target) return done(verb, false);
        write("pick_item_from_entity").varint(found_target->second).boolean(true);
        return finish();
    }
    if (verb == "watch") {
        const auto found_target = target(p, word(2), 0);
        if (!found_target) return done(verb, false);
        write("teleport_to_entity").uuid({found_target->first.uuid.high, found_target->first.uuid.low});
        return finish();
    }
    throw std::invalid_argument("unknown line: " + std::string(line));
}

std::optional<Failure> play(const Script& script, Tally& tally, bool ending) {
    std::unique_ptr<Rig> rig;
    try {
        rig = std::make_unique<Rig>(script, tally);
        for (const auto& line : script.lines) {
            rig->run(line);
        }
        if (ending) rig->finish();
    } catch (Failure& failure) {
        failure.line = rig ? rig->line() : 0;
        failure.tick = rig ? rig->time() : 0;
        return failure;
    }
    return rig->mismatch();
}

} // namespace circuit::test::soak
