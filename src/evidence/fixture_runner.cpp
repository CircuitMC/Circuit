// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/work_limits.hpp>
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/fixture_runner.hpp>
#include <algorithm>
#include <charconv>
#include <array>
#include <cmath>
#include <sstream>
#include <format>
#include <map>
#include <set>
#include <variant>

namespace circuit::evidence {
using contracts::Command;
using contracts::TraceKind;
using gameplay::BlockState;
using Outcome = FixtureReport::Outcome;

namespace {
class EngineExecutor final : public FixtureExecutor {
public:
    using Restart = std::function<std::unique_ptr<runtime::Engine>(gameplay::WorldDump)>;
    EngineExecutor(std::unique_ptr<runtime::Engine> engine, std::shared_ptr<const gameplay::GameData> data, contracts::Tick every,
                   Restart restart)
        : data_(std::move(data)), engine_(std::move(engine)), every_(every), restart_(std::move(restart)) {}
    const gameplay::GameData* data() const override { return data_.get(); }
    void advance(const std::vector<Command>& commands) override {
        if (every_ && ++ticks_ % every_ == 0) engine_ = restart_(engine_->dump());
        engine_->advance(commands);
    }
    const std::vector<contracts::TraceRecord>& trace() const override { return engine_->trace(); }
    // Fixtures run in the overworld (the runner refuses other dimensions).
    BlockState block(BlockPos pos) const override {
        const auto s = engine_->block(contracts::DimensionId::overworld, pos);
        return s ? *s : BlockState::unloaded_sentinel();
    }
    std::optional<contracts::ItemStack> slot(BlockPos pos, std::uint8_t slot) const override {
        const auto be = engine_->block_entity(contracts::DimensionId::overworld, pos);
        if (!be || !*be || slot >= (*be)->slots.size()) return std::nullopt;
        return (*be)->slots[slot];
    }
    std::vector<gameplay::Entity> entities() const override { return engine_->dump().overworld().entities; }
    std::optional<std::pair<std::uint8_t, std::uint8_t>> light(BlockPos pos) const override {
        return engine_->light(contracts::DimensionId::overworld, pos);
    }

private:
    std::shared_ptr<const gameplay::GameData> data_;
    std::unique_ptr<runtime::Engine> engine_;
    contracts::Tick every_{}, ticks_{};
    Restart restart_;
};

struct MappedChange {
    BlockPos pos;
    BlockState before, after;
    std::string stage; // v2
    std::size_t line{};
    std::size_t seq{}; // v2: position among the tick's events
    bool operator==(const MappedChange& o) const {
        return pos == o.pos && before == o.before && after == o.after && stage == o.stage;
    }
};

// A fixture translated into commands and reference-registry values.
struct Prepared {
    contracts::VersionBundle bundle;
    const ContentMapping* mapping{};
    bool needs_minecarts{};
    std::map<Tick, std::vector<Command>> inputs;            // by Circuit tick
    std::map<std::uint64_t, std::size_t> action_lines;      // admission -> fixture line
    std::map<Tick, std::vector<MappedChange>> changes;      // by fixture tick; no-ops after mapping dropped
    std::vector<std::pair<const BlockProbe*, BlockState>> blocks;
    std::vector<std::pair<const SlotProbe*, contracts::ItemStack>> slots;
    // The tools of break actions with enchantments, which the executor's
    // data resolves: the input that hands each over.
    struct Tool {
        Tick tick{};
        std::size_t index{};
        std::vector<std::pair<std::string, std::uint8_t>> enchantments;
        std::size_t line{};
    };
    std::vector<Tool> tools;
    // The inserts of bottles with a potion, which the executor's data
    // gives their potion contents: the input and the potion.
    struct Bottle {
        Tick tick{};
        std::size_t index{};
        std::string potion;
        std::size_t line{};
    };
    std::vector<Bottle> bottles;
    // The writable books fixtures' players hold, which the executor's data
    // gives their pages: the input and the pages.
    struct Book {
        Tick tick{};
        std::size_t index{};
        std::int32_t pages{};
        std::size_t line{};
    };
    std::vector<Book> books;
};

// The potion of a slot probe's bottle (`<item>#<potion>`); empty without one.
std::string_view probe_potion(const SlotProbe& probe) {
    const std::string_view v = *probe.item.value;
    const auto hash = v.find('#');
    return hash == std::string_view::npos ? std::string_view{} : v.substr(hash + 1);
}

// The player who breaks blocks for `break` actions, holding the tool in the
// first hotbar slot.
constexpr contracts::PlayerKey breaker{0x636972637569742dULL, 0x627265616b6572ULL};

FixtureReport report(Outcome outcome, std::string detail) { return {outcome, std::move(detail), 0, 0, 0}; }

Vec3d to_vec(contracts::Vec3 v) { return {v.x, v.y, v.z}; }

// `summon <type> <x> <y> <z> [{...}]` for the entities the rules summon:
// absolute coordinates and these data tags: Motion:[x,y,z] (doubles, `d`
// optional), Fire (short, `s` optional), fuse (primed TNT), and an
// experience orb's Value, Count and Age (short, `s` optional). Anything else
// is not modeled.
std::expected<contracts::SummonEntity, std::string> summon_command(const std::string& command) {
    const auto unsupported = std::format("command `{}`: summon is modeled for minecraft:tnt, minecraft:arrow, minecraft:snowball, "
                                         "minecraft:minecart, minecraft:experience_orb and boats at absolute coordinates with Motion, Fire, "
                                         "fuse and an orb's Value, Count and Age",
                                         command);
    std::istringstream in(command);
    std::string word, type, xs, ys, zs;
    in >> word >> type >> xs >> ys >> zs;
    if (word != "summon" || zs.empty()) return std::unexpected(unsupported);
    if (type.find(':') == std::string::npos) type = "minecraft:" + type;
    const auto number = [](std::string_view text, char suffix, double& out) {
        if (!text.empty() && (text.back() == suffix || text.back() == static_cast<char>(suffix - 'a' + 'A'))) text.remove_suffix(1);
        const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
        return ec == std::errc{} && end == text.data() + text.size() && std::isfinite(out);
    };
    contracts::SummonEntity c;
    c.type = type;
    if (!number(xs, 'd', c.position.x) || !number(ys, 'd', c.position.y) || !number(zs, 'd', c.position.z)) return std::unexpected(unsupported);
    std::string data;
    std::getline(in, data);
    while (!data.empty() && data.front() == ' ') data.erase(data.begin());
    if (!data.empty()) {
        if (data.front() != '{' || data.back() != '}') return std::unexpected(unsupported);
        std::string_view body(data);
        body = body.substr(1, body.size() - 2);
        while (!body.empty()) {
            const auto colon = body.find(':');
            if (colon == std::string_view::npos) return std::unexpected(unsupported);
            const auto key = body.substr(0, colon);
            body.remove_prefix(colon + 1);
            std::string_view value;
            if (!body.empty() && body.front() == '[') {
                const auto close = body.find(']');
                if (close == std::string_view::npos) return std::unexpected(unsupported);
                value = body.substr(0, close + 1);
                body.remove_prefix(close + 1);
            } else {
                const auto comma = body.find(',');
                value = body.substr(0, comma);
                body.remove_prefix(comma == std::string_view::npos ? body.size() : comma);
            }
            if (!body.empty() && body.front() == ',') body.remove_prefix(1);
            if (key == "Motion") {
                std::array<double, 3> m{};
                auto list = value.substr(1, value.size() - 2);
                for (int i = 0; i < 3; ++i) {
                    const auto comma = list.find(',');
                    if ((i < 2) != (comma != std::string_view::npos) || !number(list.substr(0, comma), 'd', m[i])) return std::unexpected(unsupported);
                    list.remove_prefix(comma == std::string_view::npos ? list.size() : comma + 1);
                }
                c.velocity = {m[0], m[1], m[2]};
            } else if (key == "Fire" || key == "fuse") {
                double v{};
                if (!number(value, 's', v) || v != std::floor(v) || v < -32768 || v > 32767) return std::unexpected(unsupported);
                (key == "Fire" ? c.fire : c.fuse) = static_cast<std::int32_t>(v);
            } else if ((key == "Value" || key == "Count" || key == "Age") && type == "minecraft:experience_orb") {
                double v{};
                if (!number(value, key == "Age" ? 's' : 'i', v) || v != std::floor(v) || v < (key == "Count" ? 1 : -32768)
                    || v > (key == "Age" ? 32767 : INT32_MAX))
                    return std::unexpected(unsupported);
                (key == "Value" ? c.value : key == "Count" ? c.count : c.age) = static_cast<std::int32_t>(v);
            } else {
                return std::unexpected(unsupported);
            }
        }
    }
    if (type != "minecraft:tnt" && type != "minecraft:arrow" && type != "minecraft:snowball" && type != "minecraft:minecart"
        && type != "minecraft:experience_orb" && std::ranges::find(gameplay::boat_types, type) == gameplay::boat_types.end())
        return std::unexpected(unsupported);
    return c;
}

bool integer_rule_read(std::string_view name) {
    return name == "randomTickSpeed" || name == "spawnChunkRadius" || name == "minecartMaxSpeed";
}

// The commands of a `forceload add|remove <x> <z> [<x2> <z2>]` or
// `forceload remove all` action: one forced ticket (level 31, radius 0) per
// chunk of the block coordinates' rectangle, as the target versions'
// command marks chunks. Chunks already in the wanted state are left alone.
std::expected<std::vector<contracts::CommandBody>, std::string> forceload(const std::string& command,
                                                                        std::map<contracts::ChunkPos, std::uint32_t>& forced,
                                                                        std::uint32_t& next_ticket) {
    std::vector<std::string> w;
    for (std::size_t i = 0; i <= command.size();) {
        const auto end = std::min(command.find(' ', i), command.size());
        w.push_back(command.substr(i, end - i));
        i = end + 1;
    }
    const auto unsupported = std::format(
        "command `{}`: only forceload add and remove, gamerule randomTickSpeed, spawnChunkRadius or minecartMaxSpeed, "
        "summon, time set and weather with a duration are modeled",
        command);
    if (!w.empty() && w[0] == "summon") {
        auto c = summon_command(command);
        if (!c) return std::unexpected(c.error());
        return std::vector<contracts::CommandBody>{std::move(*c)};
    }
    // Times in ticks, as the commands read a number without a unit.
    const auto ticks = [](const std::string& word) -> std::optional<std::int64_t> {
        std::int64_t v{};
        const auto [end, ec] = std::from_chars(word.data(), word.data() + word.size(), v);
        if (ec != std::errc{} || end != word.data() + word.size() || v < 0 || v > INT32_MAX) return std::nullopt;
        return v;
    };
    if (w.size() == 3 && w[0] == "time" && w[1] == "set") {
        static const std::map<std::string, std::int64_t> named{{"day", 1000}, {"noon", 6000}, {"night", 13000}, {"midnight", 18000}};
        const auto time = named.contains(w[2]) ? std::optional(named.at(w[2])) : ticks(w[2]);
        if (!time) return std::unexpected(unsupported);
        return std::vector<contracts::CommandBody>{contracts::SetDayTime{*time}};
    }
    if (w.size() == 3 && w[0] == "weather" && (w[1] == "clear" || w[1] == "rain" || w[1] == "thunder")) {
        const auto duration = ticks(w[2]);
        if (!duration || *duration == 0) return std::unexpected(unsupported);
        const auto kind = w[1] == "clear" ? contracts::WeatherKind::clear : w[1] == "rain" ? contracts::WeatherKind::rain : contracts::WeatherKind::thunder;
        return std::vector<contracts::CommandBody>{contracts::SetWeather{kind, static_cast<std::int32_t>(*duration)}};
    }
    if (w.size() == 3 && w[0] == "gamerule" && integer_rule_read(w[1])) {
        std::int32_t v{};
        const auto [end, ec] = std::from_chars(w[2].data(), w[2].data() + w[2].size(), v);
        if (ec != std::errc{} || end != w[2].data() + w[2].size()) return std::unexpected(unsupported);
        return std::vector<contracts::CommandBody>{contracts::SetGameRule{w[1], v}};
    }
    if (w.size() < 2 || w[0] != "forceload" || (w[1] != "add" && w[1] != "remove")) return std::unexpected(unsupported);
    std::vector<contracts::CommandBody> out;
    if (w[1] == "remove" && w.size() == 3 && w[2] == "all") {
        for (const auto& [chunk, id] : forced) out.push_back(contracts::RemoveTicket{id});
        forced.clear();
        return out;
    }
    if (w.size() != 4 && w.size() != 6) return std::unexpected(unsupported);
    std::int32_t v[4]{};
    for (std::size_t i = 2; i < w.size(); ++i) {
        const auto& s = w[i];
        const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v[i - 2]);
        if (ec != std::errc{} || end != s.data() + s.size()) return std::unexpected(std::format("command `{}`: invalid coordinate", command));
    }
    if (w.size() == 4) v[2] = v[0], v[3] = v[1];
    const auto a = contracts::chunk_of({v[0], 0, v[1]}), b = contracts::chunk_of({v[2], 0, v[3]});
    const std::int64_t count = (std::int64_t{std::max(a.x, b.x)} - std::min(a.x, b.x) + 1) * (std::int64_t{std::max(a.z, b.z)} - std::min(a.z, b.z) + 1);
    if (count > 256) return std::unexpected(std::format("command `{}`: more than 256 chunks", command));
    for (auto x = std::min(a.x, b.x); x <= std::max(a.x, b.x); ++x)
        for (auto z = std::min(a.z, b.z); z <= std::max(a.z, b.z); ++z) {
            const contracts::ChunkPos chunk{x, z};
            if (w[1] == "add" && !forced.contains(chunk)) {
                forced[chunk] = next_ticket;
                out.push_back(contracts::AddTicket{next_ticket++, chunk, 0, contracts::TicketType::forced, 31});
            } else if (w[1] == "remove" && forced.contains(chunk)) {
                out.push_back(contracts::RemoveTicket{forced.at(chunk)});
                forced.erase(chunk);
            }
        }
    return out;
}

// Boolean game rules the rules read.
bool boolean_rule_read(std::string_view name) {
    return name == "tntExplodes" || name == "doDaylightCycle" || name == "doWeatherCycle" || name == "lavaSourceConversion"
        || name == "waterSourceConversion" || name == "doFireTick" || name == "allowFireTicksAwayFromPlayer"
        || name == "doVinesSpread";
}

// Scenarios whose drops come from loot tables need the data packs' data.
constexpr std::string_view no_data = "the scenario's loot tables need the official data packs (--vanilla-jar)";
bool needs_data(const Fixture& f) { return std::ranges::find(f.mechanisms, "loot") != f.mechanisms.end(); }

// The executor supplies the selected experiment only after preparation
// has identified the bundle. A rule in a fixture cannot enable it.
constexpr std::string_view no_minecarts = "minecartMaxSpeed requires --experiment minecart_improvements";
std::optional<FixtureReport> bind_data(Prepared& p, const FixtureExecutor& exec) {
    if (p.needs_minecarts && (!exec.data() || !exec.data()->minecart_improvements))
        return report(Outcome::invalid, std::string(no_minecarts));
    for (const auto& t : p.tools) {
        const auto* data = exec.data();
        if (!data || !data->enchanted)
            return report(Outcome::unsupported, std::format("line {}: enchanted tools need the official data packs (--vanilla-jar)", t.line));
        std::vector<std::pair<std::string, std::int32_t>> levels;
        for (const auto& [name, level] : t.enchantments) levels.emplace_back(name, level);
        auto patch = data->enchanted(levels);
        if (!patch) return report(Outcome::unsupported, std::format("line {}: an enchantment the data packs do not define", t.line));
        contracts::get<contracts::SetPlayerSlot>(p.inputs[t.tick][t.index].body).stack.components = std::move(*patch);
    }
    for (const auto& b : p.books) {
        const auto* data = exec.data();
        if (!data || !data->writable_book)
            return report(Outcome::unsupported, std::format("line {}: written pages need the official data packs (--vanilla-jar)", b.line));
        auto patch = data->writable_book(b.pages);
        if (!patch) return report(Outcome::unsupported, std::format("line {}: no writable book content", b.line));
        contracts::get<contracts::SetPlayerSlot>(p.inputs[b.tick][b.index].body).stack.components = std::move(*patch);
    }
    for (const auto& b : p.bottles) {
        const auto* data = exec.data();
        if (!data || !data->with_potion)
            return report(Outcome::unsupported, std::format("line {}: potions need the official data packs (--vanilla-jar)", b.line));
        auto patch = data->with_potion({}, b.potion);
        if (!patch) return report(Outcome::unsupported, std::format("line {}: a potion the potion registry lacks", b.line));
        contracts::get<contracts::InsertItem>(p.inputs[b.tick][b.index].body).stack.components = std::move(*patch);
    }
    return std::nullopt;
}

std::expected<Prepared, FixtureReport> prepare(const Fixture& f, bool require_observations, const FixtureOptions& options = {}) {
    Prepared p;
    const contracts::VersionBundle* found = nullptr;
    for (const auto& b : contracts::BundleRegistry::candidates())
        if (b.game_version == f.game_version && b.rules) found = &b;
    if (!found) return std::unexpected(report(Outcome::unsupported, std::format("no executable bundle for {}", f.game_version)));
    if (!options.rules.empty()) {
        const auto chosen = contracts::BundleRegistry::select_for_replay(found->id, options.rules);
        if (!chosen) return std::unexpected(report(Outcome::unsupported, std::format("no rules {} for {}", options.rules, f.game_version)));
        found = *chosen;
    }
    p.mapping = ContentMapping::for_game_version(found->schema.content_release);
    if (!p.mapping) return std::unexpected(report(Outcome::unsupported, std::format("no content mapping for {}", f.game_version)));
    // Reject unknown game rules and non-default values without a model.
    for (const auto& [name, value] : f.gamerules) {
        const auto* rule = found->schema.game_rule(name);
        if (!rule || !gameplay::game_rule_enabled(*rule, true))
            return std::unexpected(report(Outcome::invalid, std::format("game rule {} does not exist in {}", name, f.game_version)));
        const auto expected = rule->type == contracts::GameRuleType::boolean ? std::string(rule->default_value ? "true" : "false")
                                                                             : std::to_string(rule->default_value);
        // randomTickSpeed, tntExplodes, the day and weather cycles, the
        // source conversions, vines' and fire's rules affect the simulation.
        // An explicit spawnChunkRadius also enables the origin ticket.
        if (integer_rule_read(name) || boolean_rule_read(name)) continue;
        if (value != expected)
            return std::unexpected(report(Outcome::unsupported, std::format("game rule {}: the rules model only its default, {}", name, expected)));
    }
    if (f.dimension != "minecraft:overworld")
        return std::unexpected(report(Outcome::unsupported, std::format("dimension {}: the rules model the overworld only", f.dimension)));
    p.bundle = *found;
    if (f.neighbor_update_limit != 0) p.bundle.limits.max_chained_neighbor_updates = f.neighbor_update_limit;
    for (const auto& m : f.mechanisms) {
        const auto& table = p.bundle.rules->mechanisms;
        if (std::ranges::none_of(table, [&](const auto& e) { return e.id == m; }))
            return std::unexpected(report(Outcome::invalid, std::format("unknown mechanism `{}`", m)));
    }
    if (!p.bundle.world.contains_y(f.area_min.y) || !p.bundle.world.contains_y(f.area_max.y))
        return std::unexpected(report(Outcome::unsupported, "area outside the world height"));
    const auto lo = contracts::chunk_of(f.area_min), hi = contracts::chunk_of(f.area_max);
    // The area and a chunk around it, each chunk forced, as the harness loads it.
    if ((std::int64_t{hi.x} - lo.x + 3) * (std::int64_t{hi.z} - lo.z + 3) > 4096)
        return std::unexpected(report(Outcome::unsupported, "area too large to load"));

    std::uint64_t admission = 1;
    std::uint32_t area_tickets = 0;
    if (f.load_area)
        for (auto x = lo.x - 1; x <= hi.x + 1; ++x)
            for (auto z = lo.z - 1; z <= hi.z + 1; ++z)
                p.inputs[1].push_back({admission++, contracts::AddTicket{++area_tickets, {x, z}, 0}});
    // Random ticks are off unless the fixture sets their speed; the day and
    // the weather stand still unless it turns their cycles on (the harness
    // turns them off). The fixture's random tick speed takes effect with its
    // first tick, when the harness seeds the level random and the random-tick
    // position state: the setup tick draws nothing.
    std::int32_t speed = static_cast<std::int32_t>(f.random_tick_speed);
    p.inputs[1].push_back({admission++, contracts::SetGameRule{"randomTickSpeed", 0}});
    p.inputs[1].push_back({admission++, contracts::SetGameRule{"doDaylightCycle", 0}});
    p.inputs[1].push_back({admission++, contracts::SetGameRule{"doWeatherCycle", 0}});
    bool has_spawn = false;
    const auto check_range = [&](const contracts::SetGameRule& rule, std::string prefix) -> std::optional<FixtureReport> {
        if (rule.name == "minecartMaxSpeed") p.needs_minecarts = true;
        if (gameplay::check_game_rule(p.bundle, rule, p.needs_minecarts)) return {};
        const auto range = gameplay::game_rule_range(rule.name);
        return report(Outcome::invalid, std::format("{}{} must be in {}-{}", prefix, rule.name, range.min, range.max));
    };
    for (const auto& [name, value] : f.gamerules)
        if (integer_rule_read(name)) {
            std::int32_t v{};
            const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), v);
            if (ec != std::errc{} || end != value.data() + value.size())
                return std::unexpected(report(Outcome::invalid, std::format("game rule {} needs an integer", name)));
            if (name == "randomTickSpeed") {
                speed = v;
            } else {
                const contracts::SetGameRule rule{name, v};
                if (auto error = check_range(rule, {})) return std::unexpected(*error);
                if (name == "spawnChunkRadius") has_spawn = true;
                p.inputs[1].push_back({admission++, rule});
            }
        } else if (boolean_rule_read(name)) {
            if (value != "true" && value != "false")
                return std::unexpected(report(Outcome::invalid, std::format("game rule {} needs true or false", name)));
            p.inputs[1].push_back({admission++, contracts::SetGameRule{name, value == "true" ? 1 : 0}});
        }
    if (const auto limit = gameplay::rule_work_limit("randomTickSpeed"); speed > limit)
        return std::unexpected(report(Outcome::invalid, std::format("Circuit limits randomTickSpeed to {}", limit)));
    if (speed != 0) p.inputs[2].push_back({admission++, contracts::SetGameRule{"randomTickSpeed", speed}});
    const auto fail_line = [](std::size_t line, const std::string& message) {
        return std::unexpected(report(Outcome::unsupported, std::format("line {}: {}", line, message)));
    };
    // Force-loaded chunks of `forceload` commands, by chunk: their ticket ids.
    std::map<contracts::ChunkPos, std::uint32_t> forced;
    std::uint32_t next_ticket = area_tickets + 1;
    for (const auto& a : f.actions) {
        if (a.kind == Action::Kind::command) {
            auto bodies = forceload(a.command, forced, next_ticket);
            if (!bodies && options.commands)
                if (auto read = options.commands(p.bundle, a.command); !read.empty()) bodies = std::move(read);
            if (!bodies) return fail_line(a.line, bodies.error());
            for (auto& body : *bodies) {
                const auto* rule = contracts::get_if<contracts::SetGameRule>(&body);
                if (rule && rule->value > gameplay::rule_work_limit(rule->name))
                    return std::unexpected(report(Outcome::invalid, std::format("line {}: Circuit limits {} to {}", a.line,
                                                                                rule->name, gameplay::rule_work_limit(rule->name))));
                if (rule && (rule->name == "spawnChunkRadius" || rule->name == "minecartMaxSpeed")) {
                    if (rule->name == "spawnChunkRadius" && !has_spawn)
                        return fail_line(a.line, "declare the initial spawnChunkRadius in the header");
                    if (auto error = check_range(*rule, std::format("line {}: ", a.line))) return std::unexpected(*error);
                }
                p.action_lines[admission] = a.line;
                p.inputs[a.tick + 2].push_back({admission++, std::move(body)});
            }
            continue;
        }
        // A player uses the block holding the item (as a click on its top),
        // or presses a button of its window.
        if (a.kind == Action::Kind::use_with) {
            const auto item = p.mapping->item(a.item);
            if (!item) return fail_line(a.line, item.error());
            auto& tick = p.inputs[a.tick + 2];
            if (a.pages > 0) p.books.push_back({a.tick + 2, tick.size(), a.pages, a.line});
            contracts::PlayerUse use{breaker, contracts::hotbar_first, a.pos, contracts::Direction::up};
            // The harness's player faces south (yaw 0).
            use.horizontal = use.look = contracts::Direction::south;
            use.survival = true;
            use.reach = 3;
            use.free = 3;
            for (auto body : {contracts::CommandBody{contracts::SetPlayerSlot{breaker, contracts::hotbar_first, {*item, 1}}},
                              contracts::CommandBody{use}}) {
                p.action_lines[admission] = a.line;
                tick.push_back({admission++, std::move(body)});
            }
            continue;
        }
        if (a.kind == Action::Kind::button) {
            p.action_lines[admission] = a.line;
            p.inputs[a.tick + 2].push_back({admission++, contracts::ContainerButton{breaker, a.pos, a.button}});
            continue;
        }
        if (a.kind == Action::Kind::break_block) {
            contracts::ItemStack tool{};
            if (a.item != "minecraft:air") {
                const auto item = p.mapping->item(a.item);
                if (!item) return fail_line(a.line, item.error());
                tool = {*item, 1};
            }
            auto& tick = p.inputs[a.tick + 2];
            if (!a.enchantments.empty()) p.tools.push_back({a.tick + 2, tick.size(), a.enchantments, a.line});
            for (auto body : {contracts::CommandBody{contracts::SetPlayerSlot{breaker, contracts::hotbar_first, tool}},
                              contracts::CommandBody{contracts::PlayerBreak{breaker, a.pos, true, contracts::hotbar_first}}}) {
                p.action_lines[admission] = a.line;
                tick.push_back({admission++, std::move(body)});
            }
            continue;
        }
        contracts::CommandBody body;
        switch (a.kind) {
        case Action::Kind::command: case Action::Kind::break_block: case Action::Kind::use_with: case Action::Kind::button: break;
        case Action::Kind::set: {
            const auto s = p.mapping->block(a.state);
            if (!s) return fail_line(a.line, s.error());
            body = contracts::SetBlock{a.pos, s->raw(), std::nullopt};
            break;
        }
        case Action::Kind::use: body = contracts::UseBlock{a.pos}; break;
        case Action::Kind::insert: {
            const auto item = p.mapping->item(a.item);
            if (!item) return fail_line(a.line, item.error());
            body = contracts::InsertItem{a.pos, a.slot, {*item, a.count}};
            if (!a.potion.empty()) p.bottles.push_back({a.tick + 2, p.inputs[a.tick + 2].size(), a.potion, a.line});
            break;
        }
        case Action::Kind::spawn_item: {
            const auto item = p.mapping->item(a.item);
            if (!item) return fail_line(a.line, item.error());
            const contracts::Vec3 position{a.position[0], a.position[1], a.position[2]};
            const contracts::Vec3 velocity{a.velocity[0], a.velocity[1], a.velocity[2]};
            body = contracts::SpawnItem{position, velocity, {*item, a.count}, a.pickup_delay, a.age};
            break;
        }
        }
        p.action_lines[admission] = a.line;
        p.inputs[a.tick + 2].push_back({admission++, std::move(body)});
    }
    // Only explicit spawn fixtures have an origin ticket. Appending the
    // net transition after each tick's commands matches live admission
    // and leaves the indices of deferred item components unchanged.
    if (has_spawn) {
        std::int32_t radius = 0;
        const auto spawn = next_ticket;
        std::map<std::uint64_t, std::size_t> lines;
        std::uint64_t id = 1;
        for (auto& [tick, commands] : p.inputs) {
            auto next = radius;
            std::uint64_t source = 0;
            for (const auto& command : commands) {
                const auto* rule = contracts::get_if<contracts::SetGameRule>(&command.body);
                if (rule && rule->name == "spawnChunkRadius") {
                    next = rule->value;
                    source = command.admission;
                }
            }
            if (next != radius) {
                if (radius > 0) commands.push_back({source, contracts::RemoveTicket{spawn}});
                if (next > 0)
                    commands.push_back({source, contracts::AddTicket{spawn, {0, 0}, 0, contracts::TicketType::start,
                                                                      static_cast<std::uint8_t>(32 - next)}});
                radius = next;
            }
            // Replay admissions must increase across tick boundaries.
            // Synthetic tickets inherit the last radius change's source line.
            for (auto& command : commands) {
                if (const auto pos = p.action_lines.find(command.admission); pos != p.action_lines.end())
                    lines.emplace(id, pos->second);
                command.admission = id++;
            }
        }
        p.action_lines = std::move(lines);
    }
    if (!require_observations) return p;
    if (f.is_skeleton()) return std::unexpected(report(Outcome::invalid, "skeleton: record observations before evaluating"));
    for (const auto& c : f.recorded_changes) {
        const auto before = p.mapping->block(c.before);
        if (!before) return fail_line(c.line, before.error());
        const auto after = p.mapping->block(c.after);
        if (!after) return fail_line(c.line, after.error());
        // Changes of properties the reference rules do not model are not observable here.
        if (*before != *after) p.changes[c.tick].push_back({c.pos, *before, *after, c.stage, c.line, c.seq});
    }
    for (const auto& probe : f.block_probes) {
        const auto s = p.mapping->block(*probe.state.value);
        if (!s) return fail_line(probe.line, s.error());
        p.blocks.push_back({&probe, *s});
    }
    for (const auto& probe : f.slot_probes) {
        contracts::ItemStack stack{};
        if (*probe.item.value != "empty") {
            const std::string_view value = *probe.item.value;
            const auto item = p.mapping->item(value.substr(0, value.find('#')));
            if (!item) return fail_line(probe.line, item.error());
            stack = {*item, probe.count};
        }
        p.slots.push_back({&probe, stack});
    }
    return p;
}

// Executes the prepared inputs and calls `observe(fixture_tick)` after every
// tick from the setup tick on. Rejected actions make the fixture unsupported.
std::optional<FixtureReport> execute(const Fixture& f, const Prepared& p, FixtureExecutor& exec,
                                     const std::function<std::optional<FixtureReport>(Tick)>& observe) {
    static const std::vector<Command> none;
    for (Tick c = 1; c <= f.ticks + 2; ++c) {
        const auto it = p.inputs.find(c);
        exec.advance(it == p.inputs.end() ? none : it->second);
        for (const auto& r : exec.trace()) {
            if (r.kind != TraceKind::command_rejected) continue;
            const auto line = p.action_lines.contains(r.a) ? p.action_lines.at(r.a) : 0;
            return report(Outcome::unsupported,
                          std::format("line {}: action rejected by the reference rules ({})", line,
                                      contracts::error_name(static_cast<contracts::ErrorCode>(r.b))));
        }
        if (c >= 2)
            if (auto r = observe(c - 2)) return r;
    }
    return std::nullopt;
}

std::string stage_of(const contracts::TraceRecord& r) { return std::string(contracts::phase_name(r.key.phase)); }

// Raw draws from the level random in one tick's trace, per stage.
std::map<std::string, std::uint64_t> level_draws(const std::vector<contracts::TraceRecord>& trace) {
    std::map<std::string, std::uint64_t> out;
    for (const auto& r : trace)
        if (r.kind == TraceKind::level_random_draw && r.a != 0) out[stage_of(r)] += r.a;
    return out;
}

std::vector<MappedChange> area_changes(const Fixture& f, const std::vector<contracts::TraceRecord>& trace) {
    std::vector<MappedChange> out;
    for (const auto& r : trace)
        if (r.kind == TraceKind::block_changed && f.contains(r.pos))
            out.push_back({r.pos, BlockState::decode(static_cast<std::uint32_t>(r.a)).value(),
                           BlockState::decode(static_cast<std::uint32_t>(r.b)).value(), f.format >= 2 ? stage_of(r) : "", 0, 0});
    return out;
}

std::string change_text(const ContentMapping& m, const MappedChange& c) {
    return std::format("{}({},{},{}) {} -> {}", c.stage.empty() ? "" : c.stage + " ", c.pos.x, c.pos.y, c.pos.z, m.notation(c.before),
                       m.notation(c.after));
}

// ---- circuit-trace 2 observations of Circuit ---------------------------------

// The target version's removal reasons for Circuit's.
std::string removal_reason(std::uint64_t reason, gameplay::EntityKind kind) {
    switch (static_cast<gameplay::RemovalReason>(reason)) {
    case gameplay::RemovalReason::despawned:
    case gameplay::RemovalReason::fell_out_of_world:
    case gameplay::RemovalReason::picked_up:
    case gameplay::RemovalReason::merged:
    case gameplay::RemovalReason::exploded: return "discarded";
    case gameplay::RemovalReason::hurt:
        // Carts and what hangs on a wall are killed by what breaks them.
        return kind == gameplay::EntityKind::minecart || gameplay::hanging_kind(kind) ? "killed" : "discarded";
    case gameplay::RemovalReason::changed_dimension: return "changed_dimension";
    case gameplay::RemovalReason::command: return "killed";
    case gameplay::RemovalReason::unloaded: return "unloaded_to_chunk";
    }
    return "discarded";
}

std::string chunk_status(std::uint64_t level) {
    switch (static_cast<gameplay::ChunkLevel>(level)) {
    case gameplay::ChunkLevel::entity_ticking: return "entity_ticking";
    case gameplay::ChunkLevel::block_ticking: return "block_ticking";
    case gameplay::ChunkLevel::border: return "border";
    case gameplay::ChunkLevel::unloaded: return "unloaded";
    }
    return "unloaded";
}

// Entities spawned inside the area are observed for their lifetime under
// handles e1, e2, ... in spawn order.
class EntityTracker {
public:
    explicit EntityTracker(const ContentMapping& mapping) : mapping_(mapping) {}

    // Appends the tick's events, in trace order and with increasing seq: area
    // changes (when `with_changes`), then entity and chunk events.
    void collect(const Fixture& f, Tick tick, const std::vector<contracts::TraceRecord>& trace, bool with_changes,
                 std::vector<MappedChange>& changes, std::vector<EntityEvent>& entities, std::vector<ChunkEvent>& chunks,
                 std::size_t& seq) {
        for (const auto& r : trace) {
            switch (r.kind) {
            case TraceKind::block_changed:
                if (with_changes && tick >= 1 && f.contains(r.pos))
                    changes.push_back({r.pos, BlockState::decode(static_cast<std::uint32_t>(r.a)).value(),
                                       BlockState::decode(static_cast<std::uint32_t>(r.b)).value(), stage_of(r), 0, seq++});
                break;
            case TraceKind::entity_spawned:
                spawned_ = r.a;
                loading_ = false;
                if (f.observe_entities && f.contains(r.pos)) {
                    handles_[r.a] = std::format("e{}", ++count_);
                    stacks_[r.a] = static_cast<std::uint64_t>(r.b);
                    kinds_[r.a] = static_cast<gameplay::EntityKind>(r.c);
                }
                break;
            case TraceKind::entity_loaded:
                // Back with its chunk under a new id (a), keeping its handle
                // (b's); the harness still uses up a handle number for it
                // (tnt_reload: the next new entity is e3, not e2).
                spawned_ = r.a;
                loading_ = true;
                if (const auto it = handles_.find(r.b); f.observe_entities && it != handles_.end()) {
                    ++count_;
                    handles_[r.a] = it->second;
                    stacks_[r.a] = static_cast<std::uint64_t>(r.c);
                    kinds_[r.a] = kinds_.at(r.b);
                }
                break;
            case TraceKind::entity_spawn_position:
                spawn_position_ = {contracts::bits_double(r.a), contracts::bits_double(r.b), contracts::bits_double(r.c)};
                break;
            case TraceKind::entity_spawn_velocity:
                // The spawn records follow their entity_spawned record.
                if (const auto it = handles_.find(spawned_); f.observe_entities && it != handles_.end() && !added_.contains(spawned_)) {
                    added_.insert(spawned_);
                    const contracts::Vec3 velocity{contracts::bits_double(r.a), contracts::bits_double(r.b), contracts::bits_double(r.c)};
                    // The target versions load entities with their chunks
                    // outside the stages the harness instruments.
                    entities.push_back({tick, loading_ ? "other" : stage_of(r), loading_ ? EntityEvent::Kind::loaded : EntityEvent::Kind::added, it->second,
                                        std::string(gameplay::entity_type_name(kinds_.at(spawned_), stacks_.at(spawned_))), to_vec(spawn_position_),
                                        to_vec(velocity), payload_properties(kinds_.at(spawned_), stacks_.at(spawned_)), "", seq++, 0});
                }
                break;
            case TraceKind::entity_removed:
                if (const auto it = handles_.find(r.a); f.observe_entities && it != handles_.end()) {
                    // Entities leave with their chunk outside the instrumented stages, as they come back.
                    const auto stage = r.b == static_cast<std::uint64_t>(gameplay::RemovalReason::unloaded) ? std::string("other") : stage_of(r);
                    entities.push_back({tick, stage, EntityEvent::Kind::removed, it->second, "", {}, {}, {}, removal_reason(r.b, kinds_.at(r.a)), seq++, 0});
                    removed_[r.a] = r.key;
                }
                break;
            case TraceKind::entity_stack_changed:
                if (const auto it = handles_.find(r.a); f.observe_entities && it != handles_.end()) {
                    Properties props;
                    if (((r.b >> 8) & 0xFFFF) != ((r.c >> 8) & 0xFFFF)) props = stack_properties(r.c);
                    else props.emplace_back("count", std::to_string(r.c & 0xFF));
                    entities.push_back({tick, stage_of(r), EntityEvent::Kind::changed, it->second, "", {}, {}, std::move(props), "", seq++, 0});
                }
                break;
            case TraceKind::chunk_loaded: case TraceKind::chunk_level_changed: case TraceKind::chunk_unloaded:
                if (f.observe_chunks) {
                    const auto chunk = contracts::chunk_of(r.pos);
                    if (const auto& w = f.observe_window; w && (chunk.x < (*w)[0] || chunk.z < (*w)[1] || chunk.x > (*w)[2] || chunk.z > (*w)[3]))
                        break;
                    const auto status = r.kind == TraceKind::chunk_unloaded ? "unloaded" : chunk_status(r.b);
                    // The target versions report every status change in their own stage.
                    chunks.push_back({tick, "chunks", chunk.x, chunk.z, status, seq++, 0});
                }
                break;
            default: break;
            }
        }
    }

    // The kinds of the minecarts that appeared, which their records do not
    // tell apart, from the entities at the end of the tick.
    void name_carts(std::span<EntityEvent> events, const std::vector<gameplay::Entity>& live) const {
        for (const auto& e : live) {
            if (e.kind != gameplay::EntityKind::minecart) continue;
            const auto kind = e.minecart().load.type();
            const auto it = handles_.find(e.id.value);
            if (kind == gameplay::CartType::passenger || it == handles_.end()) continue;
            for (auto& event : events)
                if (event.handle == it->second && !event.type.empty()) event.type = cart_name(kind);
        }
    }

    // End-of-tick state of the observed live entities, by handle.
    std::vector<EntityProbe> probes(Tick tick, const std::vector<gameplay::Entity>& live) const {
        std::vector<std::pair<std::size_t, EntityProbe>> out;
        for (const auto& e : live) {
            const auto it = handles_.find(e.id.value);
            // Entities that left the level with their chunk are still stored, under the ids they had.
            if (it == handles_.end() || removed_.contains(e.id.value)) continue;
            Properties props;
            if (e.kind == gameplay::EntityKind::falling_block) {
                props.emplace_back("time", std::to_string(e.falling().fall_time));
            } else if (e.kind == gameplay::EntityKind::primed_tnt) {
                props.emplace_back("fuse", std::to_string(e.tnt().fuse));
            } else if (e.kind == gameplay::EntityKind::arrow) {
                props.emplace_back("in-ground", e.arrow().in_ground ? "true" : "false");
                props.emplace_back("life", std::to_string(e.arrow().life));
                if (e.arrow().fire > 0) props.emplace_back("fire", std::to_string(e.arrow().fire));
            } else if (e.kind == gameplay::EntityKind::experience_orb) {
                props.emplace_back("value", std::to_string(e.orb().experience));
                props.emplace_back("count", std::to_string(e.orb().orbs));
                props.emplace_back("age", std::to_string(e.orb().age));
            } else if (e.kind == gameplay::EntityKind::item) {
                props = stack_properties(contracts::pack_stack(e.item().stack));
                props.emplace_back("age", std::to_string(e.item().age));
                props.emplace_back("pickup-delay", std::to_string(e.item().pickup_delay));
            }
            props.emplace_back("on-ground", e.on_ground ? "true" : "false");
            out.push_back({number(it->second), {tick, it->second, to_vec(e.position), to_vec(e.velocity), std::move(props), 0}});
        }
        std::ranges::sort(out, {}, &std::pair<std::size_t, EntityProbe>::first);
        std::vector<EntityProbe> result;
        for (auto& [n, p] : out) result.push_back(std::move(p));
        return result;
    }

    // The observed entities that ticked in the entity phase of Circuit tick
    // `circuit_tick`, in Circuit's order (ascending id), including those
    // removed during their own tick or later.
    std::optional<EntityOrder> order(Tick tick, Tick circuit_tick, const std::vector<gameplay::Entity>& live) const {
        std::vector<std::uint64_t> ids;
        // What a boat or a cart carries has no turn of its own.
        std::set<std::uint64_t> riders;
        for (const auto& e : live)
            if (e.is_vehicle())
                for (const auto& seat : e.vehicle_ride().read().seats)
                    if (seat.creature.value) riders.insert(seat.creature.value);
        for (const auto& e : live)
            if (!riders.contains(e.id.value) && handles_.contains(e.id.value) && !removed_.contains(e.id.value) && e.last_tick == circuit_tick) ids.push_back(e.id.value);
        // Removed after the entity phase, or in it by its own root (the
        // entity's id) or a later one: it ticked first. Removed by an earlier
        // entity's root (merged into it), it did not tick.
        for (const auto& [id, key] : removed_)
            if (key.tick == circuit_tick
                && (key.phase > contracts::Phase::entities || (key.phase == contracts::Phase::entities && key.root >= id)))
                ids.push_back(id);
        if (ids.empty()) return std::nullopt;
        std::ranges::sort(ids);
        EntityOrder o{tick, "entities", {}, 0};
        for (const auto id : ids) o.handles.push_back(handles_.at(id));
        return o;
    }

private:
    static std::string cart_name(gameplay::CartType kind) {
        switch (kind) {
        case gameplay::CartType::hopper: return "minecraft:hopper_minecart";
        case gameplay::CartType::chest: return "minecraft:chest_minecart";
        case gameplay::CartType::spawner: return "minecraft:spawner_minecart";
        case gameplay::CartType::furnace: return "minecraft:furnace_minecart";
        case gameplay::CartType::tnt: return "minecraft:tnt_minecart";
        case gameplay::CartType::command: return "minecraft:command_block_minecart";
        case gameplay::CartType::passenger: break;
        }
        return "minecraft:minecart";
    }
    // What an entity is when it appears: an item's stack, a falling block's
    // state, primed TNT's fuse.
    Properties payload_properties(gameplay::EntityKind kind, std::uint64_t payload) const {
        if (kind == gameplay::EntityKind::falling_block)
            return {{"block", mapping_.notation(gameplay::BlockState::decode(static_cast<std::uint32_t>(payload)).value())}};
        if (kind == gameplay::EntityKind::primed_tnt) return {{"fuse", std::to_string(static_cast<std::int32_t>(payload))}};
        if (kind == gameplay::EntityKind::experience_orb)
            return {{"value", std::to_string(static_cast<std::int32_t>(payload & 0xFFFFFFFF))},
                    {"count", std::to_string(static_cast<std::int32_t>(payload >> 32))}};
        if (kind != gameplay::EntityKind::item) return {};
        return stack_properties(payload);
    }
    Properties stack_properties(std::uint64_t packed) const {
        const auto item = static_cast<std::uint16_t>((packed >> 8) & 0xFFFF);
        Properties props{{"item", mapping_.item_name(item)}, {"count", std::to_string(packed & 0xFF)}};
        if (const auto damage = (packed >> 24) & 0xFFFF; damage != 0) props.emplace_back("damage", std::to_string(damage));
        return props;
    }
    static std::size_t number(const std::string& handle) { return std::stoul(handle.substr(1)); }

    const ContentMapping& mapping_;
    std::map<std::uint64_t, std::string> handles_;
    std::map<std::uint64_t, std::uint64_t> stacks_;
    std::map<std::uint64_t, gameplay::EntityKind> kinds_;
    std::uint64_t spawned_{};         // the entity of the last entity_spawned or entity_loaded record
    bool loading_{};                  // whether that record was entity_loaded
    contracts::Vec3 spawn_position_{}; // from the entity_spawn_position record after it
    std::set<std::uint64_t> added_;
    std::map<std::uint64_t, contracts::OrderKey> removed_;
    std::size_t count_{};
};

bool close(double a, double b, double tolerance) { return tolerance == 0.0 ? a == b : std::abs(a - b) <= tolerance; }
bool close(const Vec3d& a, const Vec3d& b, double tolerance) {
    return close(a[0], b[0], tolerance) && close(a[1], b[1], tolerance) && close(a[2], b[2], tolerance);
}
bool same_properties(const Properties& a, const Properties& b) {
    auto x = a, y = b;
    std::ranges::sort(x);
    std::ranges::sort(y);
    return x == y;
}
std::string vec_text(const Vec3d& v) { return std::format("({}, {}, {})", format_double(v[0]), format_double(v[1]), format_double(v[2])); }
std::string properties_text(const Properties& props) {
    std::string out;
    for (const auto& [k, v] : props) out += std::format(" {}={}", k, v);
    return out;
}
std::string event_text(const EntityEvent& e) {
    switch (e.kind) {
    case EntityEvent::Kind::added:
        return std::format("{} {} added {} at {} moving {}{}", e.stage, e.handle, e.type, vec_text(e.position), vec_text(e.velocity),
                           properties_text(e.properties));
    case EntityEvent::Kind::removed: return std::format("{} {} removed ({})", e.stage, e.handle, e.reason);
    case EntityEvent::Kind::changed: return std::format("{} {} changed{}", e.stage, e.handle, properties_text(e.properties));
    case EntityEvent::Kind::loaded:
        return std::format("{} {} loaded {} at {} moving {}{}", e.stage, e.handle, e.type, vec_text(e.position), vec_text(e.velocity),
                           properties_text(e.properties));
    }
    return "";
}
bool same_event(const EntityEvent& a, const EntityEvent& b, double tolerance) {
    if (a.kind != b.kind || a.stage != b.stage || a.handle != b.handle) return false;
    switch (a.kind) {
    case EntityEvent::Kind::added:
    case EntityEvent::Kind::loaded:
        return a.type == b.type && close(a.position, b.position, tolerance) && close(a.velocity, b.velocity, tolerance)
            && same_properties(a.properties, b.properties);
    case EntityEvent::Kind::removed: return a.reason == b.reason;
    case EntityEvent::Kind::changed: return same_properties(a.properties, b.properties);
    }
    return false;
}

// One event of a tick's ordered v2 stream.
using StreamEvent = std::variant<MappedChange, EntityEvent, ChunkEvent>;
std::string stream_text(const ContentMapping& m, const StreamEvent& e) {
    if (const auto* c = std::get_if<MappedChange>(&e)) return "change " + change_text(m, *c);
    if (const auto* x = std::get_if<EntityEvent>(&e)) return "entity " + event_text(*x);
    const auto& k = std::get<ChunkEvent>(e);
    return std::format("chunk {} ({}, {}) {}", k.stage, k.x, k.z, k.status);
}
bool same_stream(const StreamEvent& a, const StreamEvent& b, double tolerance) {
    if (a.index() != b.index()) return false;
    if (const auto* c = std::get_if<MappedChange>(&a)) return *c == std::get<MappedChange>(b);
    if (const auto* x = std::get_if<EntityEvent>(&a)) return same_event(*x, std::get<EntityEvent>(b), tolerance);
    const auto& k = std::get<ChunkEvent>(a);
    const auto& l = std::get<ChunkEvent>(b);
    return k.stage == l.stage && k.x == l.x && k.z == l.z && k.status == l.status;
}
std::size_t stream_line(const StreamEvent& e) {
    return std::visit([](const auto& v) { return v.line; }, e);
}
} // namespace

ExecutorFactory engine_executor(runtime::EngineFactory engine, DataSource data, FixtureRestarts restarts) {
    return [engine = std::move(engine), data = std::move(data), restarts = std::move(restarts)](const contracts::VersionBundle& bundle,
                                                                std::uint64_t seed) -> std::unique_ptr<FixtureExecutor> {
        runtime::EngineOptions options;
        options.data = data ? data(bundle) : nullptr;
        options.level_random_seed = 0;
        options.sequence_seed = 0;
        options.chunk_lifecycle = runtime::ChunkLifecycle::live;
        // Later rule sets start from a world that names its entities.
        gameplay::WorldDump fresh;
        fresh.entity_namespace = entity::Uuid{0x636972637569742dULL, 0x66697874757265ULL};
        fresh.next_entity_id = 1;
        auto made = engine(bundle, seed, options, contracts::persistent_rules(bundle.rules->id) ? &fresh : nullptr);
        const auto restart = [engine, bundle, seed, options, through = restarts.through](gameplay::WorldDump state) {
            const auto back = through(bundle, seed, std::move(state));
            return engine(bundle, seed, options, &back);
        };
        return std::make_unique<EngineExecutor>(std::move(made), options.data, restarts.through ? restarts.every : 0, restart);
    };
}

std::string_view outcome_name(Outcome outcome) noexcept {
    switch (outcome) {
    case Outcome::passed: return "PASS";
    case Outcome::failed: return "FAIL";
    case Outcome::unsupported: return "UNSUPPORTED";
    case Outcome::invalid: return "INVALID";
    }
    return "INVALID";
}

std::expected<contracts::SummonEntity, std::string> parse_summon(const std::string& command) { return summon_command(command); }

std::expected<FixtureInputs, std::string> fixture_inputs(const Fixture& f) {
    auto prepared = prepare(f, false);
    if (!prepared) return std::unexpected(prepared.error().detail);
    if (prepared->needs_minecarts) return std::unexpected(std::string(no_minecarts));
    return FixtureInputs{prepared->bundle, prepared->inputs};
}

namespace {
// The harness reports a container in an unloaded column as empty
// (chunk_level_rings).
std::optional<contracts::ItemStack> probed_slot(const FixtureExecutor& exec, BlockPos pos, std::uint8_t slot) {
    auto stack = exec.slot(pos, slot);
    if (!stack && exec.block(pos).is_unloaded()) return contracts::ItemStack{};
    return stack;
}
} // namespace

FixtureReport evaluate_fixture(const Fixture& f, const ExecutorFactory& factory, const FixtureOptions& options) {
    auto prepared = prepare(f, true, options);
    if (!prepared) return prepared.error();
    const auto& p = *prepared;
    auto exec = factory(p.bundle, 0);
    if (needs_data(f) && !exec->data()) return report(Outcome::unsupported, std::string(no_data));
    if (auto failed = bind_data(*prepared, *exec)) return *failed;
    std::size_t changes = 0, probes = 0, events = 0;
    EntityTracker tracker(*p.mapping);
    const bool v2 = f.format >= 2;
    // In v2 with ordered changes, a tick's changes, entity events and chunk
    // events form one ordered stream; otherwise changes are compared on
    // their own as in v1.
    const bool merged = v2 && f.changes == ChangeMode::ordered;
    using ChunkKey2 = std::pair<std::int32_t, std::int32_t>;
    std::map<ChunkKey2, std::string> expected_chunk_status, observed_chunk_status;
    std::map<ChunkKey2, Tick> late; // columns the recording still loads, by the tick of the rules' change
    if (f.observe_chunks) {
        // Setup itself is outside the recording. Seed both sides from
        // its tickets so the first unload cannot look like a no-op.
        gameplay::TicketSet initial;
        for (const auto& command : p.inputs.at(1)) {
            const auto* ticket = contracts::get_if<contracts::AddTicket>(&command.body);
            if (ticket && !initial.add(*ticket, contracts::DimensionId::overworld, 1, p.bundle.limits))
                return report(Outcome::invalid, "invalid setup ticket");
        }
        for (const auto& [key, levels] : initial.levels())
            expected_chunk_status[{key.pos.x, key.pos.z}] = chunk_status(static_cast<unsigned>(gameplay::status_of(levels.load)));
        observed_chunk_status = expected_chunk_status;
    }
    const auto observe = [&](Tick t) -> std::optional<FixtureReport> {
        std::vector<MappedChange> observed_changes;
        std::vector<EntityEvent> observed_entities;
        std::vector<ChunkEvent> observed_chunks;
        std::size_t seq = 0;
        if (v2) tracker.collect(f, t, exec->trace(), merged, observed_changes, observed_entities, observed_chunks, seq);
        if (std::ranges::contains(observed_entities, "minecraft:minecart", &EntityEvent::type))
            tracker.name_carts(observed_entities, exec->entities());
        if (f.changes != ChangeMode::none && t >= 1 && !merged) {
            auto actual = area_changes(f, exec->trace());
            const auto it = p.changes.find(t);
            auto expected = it == p.changes.end() ? std::vector<MappedChange>{} : it->second;
            if (f.changes == ChangeMode::unordered) {
                const auto key = [](const MappedChange& c) { return std::tuple(c.pos, c.before.raw(), c.after.raw(), c.stage); };
                std::ranges::sort(actual, {}, key);
                std::ranges::sort(expected, {}, key);
            }
            const auto n = std::min(actual.size(), expected.size());
            for (std::size_t i = 0; i < n; ++i)
                if (!(actual[i] == expected[i]))
                    return report(Outcome::failed, std::format("tick {} change {} (line {}): expected {}, observed {}", t, i,
                                                               expected[i].line, change_text(*p.mapping, expected[i]),
                                                               change_text(*p.mapping, actual[i])));
            if (actual.size() != expected.size())
                return report(Outcome::failed,
                              std::format("tick {}: expected {} changes, observed {}; first unmatched: {}", t, expected.size(),
                                          actual.size(),
                                          change_text(*p.mapping, actual.size() > n ? actual[n] : expected[n])));
            changes += expected.size();
        }
        if (v2) {
            // The tick's ordered stream: expected in file order, observed in trace order.
            std::vector<std::pair<std::size_t, StreamEvent>> expected, observed;
            if (merged)
                if (const auto it = p.changes.find(t); it != p.changes.end())
                    for (const auto& c : it->second) expected.push_back({c.seq, c});
            for (const auto& e : f.entity_events)
                if (e.tick == t) expected.push_back({e.seq, e});
            for (const auto& c : observed_changes) observed.push_back({c.seq, c});
            for (const auto& e : observed_entities) observed.push_back({e.seq, e});
            // Chunk statuses: the target versions report a tick's changes in
            // the order of their chunk maps and may pass a chunk through
            // several statuses within the tick, while nothing runs in
            // between. What is compared is each chunk whose status at the
            // end of the tick differs from its status before it.
            const auto changed = [](std::map<ChunkKey2, std::string>& now, const std::vector<std::pair<ChunkKey2, std::string>>& events) {
                std::map<ChunkKey2, std::string> before, out;
                for (const auto& [chunk, status] : events) {
                    if (!before.contains(chunk)) before[chunk] = now.contains(chunk) ? now[chunk] : "unloaded";
                    now[chunk] = status;
                }
                for (const auto& [chunk, was] : before)
                    if (now[chunk] != was) out[chunk] = now[chunk];
                return out;
            };
            std::vector<std::pair<ChunkKey2, std::string>> expected_events, observed_events;
            std::map<ChunkKey2, std::size_t> lines;
            for (const auto& c : f.chunk_events)
                if (c.tick == t) {
                    expected_events.push_back({{c.x, c.z}, c.status});
                    lines[{c.x, c.z}] = c.line;
                }
            for (const auto& c : observed_chunks) observed_events.push_back({{c.x, c.z}, c.status});
            auto before = expected_chunk_status;
            auto expected_chunks = changed(expected_chunk_status, expected_events);
            auto observed_chunk_changes = changed(observed_chunk_status, observed_events);
            if (options.late_loading) {
                const auto status_in = [](const std::map<ChunkKey2, std::string>& map, ChunkKey2 chunk) -> std::string_view {
                    const auto it = map.find(chunk);
                    return it == map.end() ? std::string_view("unloaded") : std::string_view(it->second);
                };
                const auto rank = [](std::string_view status) {
                    return status == "entity_ticking" ? 3 : status == "block_ticking" ? 2 : status == "border" ? 1 : 0;
                };
                // A column ticks once the two rings around it are ready.
                const auto waits = [&](ChunkKey2 chunk) {
                    for (std::int32_t dx = -2; dx <= 2; ++dx)
                        for (std::int32_t dz = -2; dz <= 2; ++dz) {
                            const ChunkKey2 near{chunk.first + dx, chunk.second + dz};
                            if (status_in(before, near) == "unloaded" && status_in(observed_chunk_status, near) != "unloaded") return true;
                        }
                    return false;
                };
                std::set<ChunkKey2> touched;
                for (const auto& [chunk, status] : expected_chunks) touched.insert(chunk);
                for (const auto& [chunk, status] : observed_chunk_changes) touched.insert(chunk);
                for (const auto& [chunk, since] : late) touched.insert(chunk);
                for (const auto& chunk : touched) {
                    const auto recorded = status_in(expected_chunk_status, chunk), ours = status_in(observed_chunk_status, chunk);
                    const bool was_late = late.contains(chunk);
                    if (recorded == ours) {
                        if (was_late && expected_chunks.contains(chunk) != observed_chunk_changes.contains(chunk)) {
                            // It has caught up, or its ticket left before it was ready.
                            events += expected_chunks.erase(chunk);
                            observed_chunk_changes.erase(chunk);
                        }
                        late.erase(chunk);
                    } else if (rank(recorded) < rank(ours) && (was_late || waits(chunk))) {
                        const auto since = late.try_emplace(chunk, t).first->second;
                        if (t - since >= options.late_loading)
                            return report(Outcome::failed, std::format("tick {} chunk ({}, {}): expected {} since tick {}, observed {}", t,
                                                                       chunk.first, chunk.second, recorded, since, ours));
                        expected_chunks.erase(chunk);
                        observed_chunk_changes.erase(chunk);
                    }
                }
                if (t == f.ticks && !late.empty())
                    return report(Outcome::failed, std::format("tick {}: {} columns never loaded in the recording", t, late.size()));
            }
            for (const auto& [chunk, status] : expected_chunks) {
                const auto it = observed_chunk_changes.find(chunk);
                if (it == observed_chunk_changes.end() || it->second != status)
                    return report(Outcome::failed, std::format("tick {} chunk ({}, {}) (line {}): expected {}, observed {}", t, chunk.first,
                                                               chunk.second, lines[chunk], status,
                                                               it == observed_chunk_changes.end() ? "no change" : it->second));
                ++events;
            }
            for (const auto& [chunk, status] : observed_chunk_changes)
                if (!expected_chunks.contains(chunk))
                    return report(Outcome::failed, std::format("tick {} chunk ({}, {}): expected no change, observed {}", t, chunk.first,
                                                               chunk.second, status));
            std::ranges::stable_sort(expected, {}, &std::pair<std::size_t, StreamEvent>::first);
            std::ranges::stable_sort(observed, {}, &std::pair<std::size_t, StreamEvent>::first);
            const auto n = std::min(expected.size(), observed.size());
            for (std::size_t i = 0; i < n; ++i)
                if (!same_stream(expected[i].second, observed[i].second, f.tolerance))
                    return report(Outcome::failed, std::format("tick {} event {} (line {}): expected {}, observed {}", t, i,
                                                               stream_line(expected[i].second), stream_text(*p.mapping, expected[i].second),
                                                               stream_text(*p.mapping, observed[i].second)));
            if (expected.size() != observed.size())
                return report(Outcome::failed, std::format("tick {}: expected {} events, observed {}; first unmatched: {}", t,
                                                           expected.size(), observed.size(),
                                                           stream_text(*p.mapping, observed.size() > n ? observed[n].second : expected[n].second)));
            for (const auto& [k, e] : expected) {
                if (std::holds_alternative<MappedChange>(e)) ++changes;
                else ++events;
            }
        }
        for (const auto& probe : f.light_probes) {
            if (probe.tick != t) continue;
            const auto observed = exec->light(probe.pos);
            if (!observed) return report(Outcome::unsupported, "the executor does not compute light");
            if (*observed != *probe.levels)
                return report(Outcome::failed, std::format("tick {} light probe (line {}): expected {} {}, observed {} {}", t, probe.line,
                                                           probe.levels->first, probe.levels->second, observed->first, observed->second));
            ++probes;
        }
        for (const auto& [probe, state] : p.blocks) {
            if (probe->tick != t) continue;
            const auto observed = exec->block(probe->pos);
            if (observed != state)
                return report(Outcome::failed, std::format("tick {} block probe (line {}): expected {}, observed {}", t, probe->line,
                                                           p.mapping->notation(state), p.mapping->notation(observed)));
            ++probes;
        }
        for (const auto& [probe, stack] : p.slots) {
            if (probe->tick != t) continue;
            const auto observed = probed_slot(*exec, probe->pos, probe->slot);
            // A bottle's potion is compared by name, from its components.
            const auto potion = probe_potion(*probe);
            const auto* data = exec->data();
            const auto potion_of = [&](const contracts::ItemStack& s) -> std::string_view {
                if (!data || !data->potion_of || s.empty()) return {};
                return data->potion_of(s.components).value_or(std::string_view{});
            };
            if (!potion.empty() && (!data || !data->potion_of))
                return report(Outcome::unsupported, std::format("line {}: potions need the official data packs (--vanilla-jar)", probe->line));
            const bool same = observed && (potion.empty() ? *observed == stack
                                                          : observed->item == stack.item && observed->count == stack.count
                                                                && potion_of(*observed) == potion);
            if (!same) {
                const auto text = [&](std::optional<contracts::ItemStack> s, std::string_view bottle) -> std::string {
                    if (!s) return "no container slot";
                    if (s->empty()) return "empty";
                    return std::format("{}{}{} x{}", p.mapping->item_name(s->item), bottle.empty() ? "" : "#", bottle, s->count);
                };
                return report(Outcome::failed, std::format("tick {} slot probe (line {}): expected {}, observed {}", t, probe->line,
                                                           text(stack, potion), text(observed, observed ? potion_of(*observed) : "")));
            }
            ++probes;
        }
        if (v2 && f.observe_entities) {
            const auto live = exec->entities();
            const auto actual = tracker.probes(t, live);
            std::vector<const EntityProbe*> expected;
            for (const auto& probe : f.entity_probes)
                if (probe.tick == t) expected.push_back(&probe);
            const auto n = std::min(actual.size(), expected.size());
            for (std::size_t i = 0; i < n; ++i) {
                const auto& e = *expected[i];
                const auto& a = actual[i];
                if (e.handle != a.handle || !close(e.position, a.position, f.tolerance) || !close(e.velocity, a.velocity, f.tolerance)
                    || !same_properties(e.properties, a.properties))
                    return report(Outcome::failed, std::format("tick {} entity probe (line {}): expected {} at {} moving {}{}, observed {} at {} moving {}{}",
                                                               t, e.line, e.handle, vec_text(e.position), vec_text(e.velocity),
                                                               properties_text(e.properties), a.handle, vec_text(a.position),
                                                               vec_text(a.velocity), properties_text(a.properties)));
                ++probes;
            }
            if (actual.size() != expected.size())
                return report(Outcome::failed, std::format("tick {}: expected {} live entities, observed {}", t, expected.size(), actual.size()));
            const auto order = tracker.order(t, t + 2, live);
            std::vector<const EntityOrder*> expected_orders;
            for (const auto& o : f.entity_orders)
                if (o.tick == t) expected_orders.push_back(&o);
            const bool observed_order = order.has_value();
            if (expected_orders.size() != (observed_order ? 1u : 0u)
                || (observed_order && (expected_orders[0]->stage != order->stage || expected_orders[0]->handles != order->handles))) {
                std::string want = expected_orders.empty() ? "none" : "";
                for (const auto* o : expected_orders)
                    for (const auto& h : o->handles) want += " " + h;
                std::string got = observed_order ? "" : "none";
                if (observed_order)
                    for (const auto& h : order->handles) got += " " + h;
                return report(Outcome::failed, std::format("tick {} entity order: expected{}, observed{}", t,
                                                           want.empty() ? " none" : want, got.empty() ? " none" : got));
            }
            events += expected_orders.size();
        }
        if (v2 && f.observe_rng) {
            // Draws from the level random, per stage, against the recording.
            auto observed_draws = level_draws(exec->trace());
            for (const auto& r : f.rng) {
                if (r.tick != t) continue;
                const auto it = observed_draws.find(r.stage);
                const std::uint64_t got = it == observed_draws.end() ? 0 : it->second;
                if (r.stream != "level" || got != r.draws)
                    return report(Outcome::failed, std::format("tick {} rng (line {}): expected {} draws from `{}` in {}, observed {}", t, r.line,
                                                               r.draws, r.stream, r.stage, got));
                observed_draws.erase(r.stage);
                ++events;
            }
            if (!observed_draws.empty())
                return report(Outcome::failed, std::format("tick {} rng: expected no draws in {}, observed {}", t, observed_draws.begin()->first,
                                                           observed_draws.begin()->second));
        }
        return std::nullopt;
    };
    if (auto r = execute(f, p, *exec, observe)) return *r;
    return {Outcome::passed, std::format("{} changes, {} probes and {} events matched", changes, probes, events), changes, probes, events};
}

std::expected<Fixture, std::string> record_fixture(const Fixture& skeleton, const ExecutorFactory& factory, const FixtureOptions& options) {
    auto prepared = prepare(skeleton, false, options);
    if (!prepared) return std::unexpected(prepared.error().detail);
    const auto& p = *prepared;
    auto out = skeleton;
    out.source = contracts::EvidenceSource::circuit_reference;
    out.harness = std::string(p.bundle.rules->id);
    out.recorded_changes.clear();
    out.entity_events.clear();
    out.entity_probes.clear();
    out.entity_orders.clear();
    out.chunk_events.clear();
    out.rng.clear();
    auto exec = factory(p.bundle, 0);
    if (needs_data(skeleton) && !exec->data()) return std::unexpected(std::string(no_data));
    if (auto failed = bind_data(*prepared, *exec)) return std::unexpected(failed->detail);
    EntityTracker tracker(*p.mapping);
    std::size_t seq = 0;
    const auto observe = [&](Tick t) -> std::optional<FixtureReport> {
        if (out.format >= 2) {
            std::vector<MappedChange> changes;
            tracker.collect(out, t, exec->trace(), out.changes != ChangeMode::none, changes, out.entity_events, out.chunk_events, seq);
            if (std::ranges::any_of(out.entity_events, [&](const auto& e) { return e.tick == t && e.type == "minecraft:minecart"; }))
                tracker.name_carts(out.entity_events, exec->entities());
            for (const auto& c : changes)
                out.recorded_changes.push_back({t, c.stage, c.pos, p.mapping->notation(c.before), p.mapping->notation(c.after), c.seq, 0});
        } else if (out.changes != ChangeMode::none && t >= 1) {
            for (const auto& c : area_changes(out, exec->trace()))
                out.recorded_changes.push_back({t, "", c.pos, p.mapping->notation(c.before), p.mapping->notation(c.after), 0, 0});
        }
        for (auto& probe : out.block_probes)
            if (probe.tick == t) probe.state.value = p.mapping->notation(exec->block(probe.pos));
        for (auto& probe : out.light_probes)
            if (probe.tick == t) {
                probe.levels = exec->light(probe.pos);
                if (!probe.levels) return report(Outcome::unsupported, "the executor does not compute light");
            }
        for (auto& probe : out.slot_probes) {
            if (probe.tick != t) continue;
            const auto s = probed_slot(*exec, probe.pos, probe.slot);
            if (!s) return report(Outcome::invalid, std::format("line {}: no container slot to record", probe.line));
            probe.item.value = s->empty() ? std::string("empty") : p.mapping->item_name(s->item);
            if (const auto* data = exec->data(); !s->empty() && data && data->potion_of)
                if (const auto potion = data->potion_of(s->components)) *probe.item.value += std::format("#{}", *potion);
            probe.count = s->empty() ? 0 : s->count;
        }
        if (out.format >= 2 && out.observe_entities) {
            const auto live = exec->entities();
            for (auto& probe : tracker.probes(t, live)) out.entity_probes.push_back(std::move(probe));
            if (auto order = tracker.order(t, t + 2, live)) out.entity_orders.push_back(std::move(*order));
        }
        if (out.format >= 2 && out.observe_rng)
            for (const auto& [stage, draws] : level_draws(exec->trace())) out.rng.push_back({t, stage, "level", draws, 0});
        return std::nullopt;
    };
    if (auto r = execute(skeleton, p, *exec, observe)) return std::unexpected(r->detail);
    return out;
}

} // namespace circuit::evidence
