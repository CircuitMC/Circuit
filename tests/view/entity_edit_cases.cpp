// SPDX-License-Identifier: AGPL-3.0-only
// `data merge entity` and its relatives as the simulation runs them: both engines, a checkpoint and the players who watch.
#include "../../src/gameplay/entity_travel.hpp"
#include "../../src/server/entity_data.hpp"
#include "../../src/server/snbt.hpp"
#include "../sim/species_scene.hpp"
#include "command_exchange.hpp"

namespace circuit::test::species {
namespace {
CommandBody edit(const Entity& body, std::string_view fields, std::vector<std::string> removed = {}) {
    const auto read = server::snbt::read(fields, 0, true);
    require(read && read->end == fields.size(), "fields of the edit");
    protocol::Writer out;
    protocol::nbt::write_network(out, read->tag);
    const auto bytes = std::as_bytes(std::span(out.bytes()));
    StoredPlacement job;
    job.from = job.to = {0, 64, 0};
    job.return_only = true;
    job.operation = EditEntity{{body.id, body.uuid.high, body.uuid.low, level},
                               std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()), std::move(removed)};
    return job;
}

const Entity& find(const WorldDump& state, EntityId id) {
    const auto& all = state.level(level).entities;
    const auto found = std::ranges::find(all, id, &Entity::id);
    require(found != all.end(), "the entity stays");
    return *found;
}

CIRCUIT_TEST("an edit of an entity agrees in both engines and keeps its identity") {
    for (const auto* game : games) {
        const auto data = exchange::content(std::string_view(game) == "java-1.21.8");
        if (!data) continue;
        Scene s(game, 4);
        s.options.load_entity = server::entity_loader(*data);
        s.options.data = data->game;
        auto state = s.step();
        const auto zombie = put(state, EntityKind::zombie, {52.5, 66., 8.5}).id;
        const auto cow = put(state, EntityKind::cow, {54.5, 66., 8.5}, 77, true).id;
        auto& post = put(state, EntityKind::armor_stand, {50.5, 66., 8.5});
        post.hostile_mob().persistent = false; // no stand saves it
        const auto stand = post.id;
        s.open(state);
        const auto uuid = find(state, zombie).uuid;

        state = s.step({edit(find(state, zombie), "{Silent:1b,Glowing:1b,Health:3f,UUID:[I;1,2,3,4],Nonsense:{a:1}}")});
        require(find(state, zombie).undead().silent && find(state, zombie).undead().glowing &&
                find(state, zombie).undead().health == 3.f && find(state, zombie).uuid == uuid, "flags and health, but no other identity");
        s.save(state);

        state = s.step({edit(find(state, cow), "{CustomName:'\"Bob\"',Glowing:1b,Invulnerable:1b}")});
        require(!find(state, cow).animal_name().empty() && find(state, cow).animal().no_gravity, "the cow has a name and floats on");
        s.save(state);
        state = s.step({edit(find(state, cow), "{}", {"CustomName"})});
        require(find(state, cow).animal_name().empty(), "the name is gone");

        // Into another chunk, and back with a value that is no place.
        state = s.step({edit(find(state, stand), "{NoGravity:1b,Pos:[70.5d,66d,8.5d],Tags:[\"a\",\"b\"]}")});
        const auto& moved = find(state, stand);
        require(moved.position == Vec3{70.5, 66., 8.5} && moved.tags().values().size() == 2,
                std::format("moved and tagged: {} {} {}, {} tags", moved.position.x, moved.position.y, moved.position.z, moved.tags().values().size()));
        s.save(state);
        // Recorded: what is no place is the middle of the world. 1.21.8 takes whole numbers as well.
        state = s.step({edit(find(state, stand), "{Pos:5}")});
        require(find(state, stand).position == Vec3{0, 0, 0}, "a value that is no place");
        state = s.step({edit(find(state, stand), "{Pos:[50,66,8],Motion:[11d,0d,0d]}")});
        require(find(state, stand).position == (std::string_view(game) == "java-1.21.8" ? Vec3{50, 66, 8} : Vec3{0, 0, 0}) &&
                find(state, stand).velocity.x == 0, "whole numbers, and a speed above the limit");
        s.save(state);
        for (int i = 0; i < 5; ++i) state = s.step();

        // Another entity than the one that was named.
        auto stranger = find(state, zombie);
        stranger.uuid.low ^= 1;
        state = s.step({edit(stranger, "{Silent:0b}")});
        require(find(state, zombie).undead().silent, "a stranger is not edited");
    }
}

CIRCUIT_TEST("summoned flags hold, float and glow on kinds that are no creatures") {
    for (const auto* game : games) {
        const auto data = exchange::content(std::string_view(game) == "java-1.21.8");
        if (!data) continue;
        Scene s(game, 4);
        s.options.load_entity = server::entity_loader(*data);
        s.options.data = data->game;
        auto state = s.step();
        s.open(state);
        const auto summon = [](std::string kind, Vec3 at, std::string_view fields) {
            const auto read = server::snbt::read(fields, 0, true);
            require(read && read->end == fields.size(), "fields of the summon");
            protocol::Writer out;
            protocol::nbt::write_network(out, read->tag);
            const auto bytes = std::as_bytes(std::span(out.bytes()));
            StoredPlacement job;
            job.from = job.to = {0, 64, 0};
            job.return_only = true;
            job.operation = SummonData{std::move(kind), at, std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size())};
            return CommandBody{job};
        };
        constexpr std::string_view flags = "Silent:1b,Glowing:1b,Invulnerable:1b,NoGravity:1b}";
        const std::pair<const char*, const char*> kinds[]{
            {"minecraft:minecart", "{"}, {"minecraft:tnt", "{fuse:400,"}, {"minecraft:falling_block", "{Time:1,BlockState:{Name:\"minecraft:stone\"},"},
            {"minecraft:experience_orb", "{Value:3,"}, {"minecraft:item", "{Item:{id:\"minecraft:stone\",count:1},"}, {"minecraft:arrow", "{"},
            {"minecraft:snowball", "{"}};
        std::vector<CommandBody> jobs;
        double x = 50.5;
        for (const auto& [kind, own] : kinds) jobs.push_back(summon(kind, {x, 72., 8.5}, std::string(own) + std::string(flags))), x += 2;
        const auto before = state.level(level).entities.size();
        state = s.step(jobs);
        const auto& born = state.level(level).entities;
        require(born.size() == before + std::size(kinds), std::format("{} of {} came", born.size() - before, std::size(kinds)));
        std::vector<EntityId> ids;
        for (const auto& e : born) {
            const auto kept = EntityExtras::kept(e.kind);
            require(kept && e.extras.read().flags == kept && e.position.y == 72., std::format("{} keeps its flags", entity_kind_name(e.kind)));
            ids.push_back(e.id);
        }
        for (int i = 0; i < 10; ++i) state = s.step();
        for (const auto id : ids) require(find(state, id).position.y == 72., std::format("{} floats", entity_kind_name(find(state, id).kind)));
        s.save(state);
        jobs.clear();
        for (const auto id : ids) jobs.push_back(edit(find(state, id), "{NoGravity:0b,Glowing:0b}"));
        state = s.step(jobs);
        for (int i = 0; i < 3; ++i) state = s.step();
        for (const auto id : ids) {
            const auto& e = find(state, id);
            require(e.position.y < 72. && e.extras.read().flags == (EntityExtras::silent | EntityExtras::invulnerable),
                    std::format("{} falls and keeps the rest", entity_kind_name(e.kind)));
        }
        s.save(state);
    }
}

// The bodies of the packets that the first player got so far.
std::vector<std::vector<std::byte>> network_frames(exchange::Server& server) {
    std::vector<std::vector<std::byte>> out;
    for (const auto& frame : server.network.delivered(server.id).frames) {
        protocol::FrameDecoder decoder;
        decoder.set_compression(server.network.threshold());
        decoder.feed(frame).value();
        const auto body = decoder.next().value().value();
        out.emplace_back(body.begin(), body.end());
    }
    return out;
}

CIRCUIT_TEST("data merge, modify and remove change an entity that a player watches") {
    using namespace exchange;
    for (const bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        Server server(modern ? "java-1.21.8" : "java-1.21.4", data);
        const auto says = [&](std::string_view command, std::string_view part) {
            const auto lines = server.command(command);
            require(lines.size() == 1 && lines.front().contains(part),
                    std::format("{}: {}", command, lines.empty() ? "silent" : lines.front()));
        };
        (void)server.command("summon armor_stand 2 -60 2 {Tags:[\"s\"],NoGravity:1b}");
        says("data merge entity @e[tag=s,limit=1] {Glowing:1b,Silent:1b}", "commands.data.entity.modified");
        says("data merge entity @e[tag=s,limit=1] {Glowing:1b}", "commands.data.merge.failed");
        says("data get entity @e[tag=s,limit=1] Glowing", "1");
        says("data modify entity @e[tag=s,limit=1] Pos[1] set value -58d", "commands.data.entity.modified");
        says("data modify entity @e[tag=s,limit=1] Tags append value \"t\"", "commands.data.entity.modified");
        says("data remove entity @e[tag=t,limit=1] Tags", "commands.data.entity.modified");
        // Recorded: 1.21.4 keeps the tags that an edit leaves out.
        says("data merge entity @e[tag=t,limit=1] {Silent:0b}", modern ? "argument.entity.notfound.entity" : "commands.data.entity.modified");
        says("data remove entity @s Tags", "commands.data.merge.failed");
        (void)server.command("summon zombie 5 -60 5 {Tags:[\"z\"],NoAI:1b}");
        says("data modify entity @e[tag=z,limit=1] Health set value 0f", "commands.data.entity.modified");
        says("data get entity @e[tag=z,limit=1] Health", "argument.entity.notfound.entity");
        says("data merge entity @s {Silent:1b}", "commands.data.entity.invalid");
        // Who watches sees the flags of a kind without fields for them, when it comes and when an edit changes them.
        const auto shown = [&](const std::vector<std::uint8_t>& fields) {
            const auto frames = network_frames(server);
            return std::ranges::any_of(frames, [&](const auto& body) {
                return !std::ranges::search(body, fields, {}, [](std::byte b) { return std::to_integer<std::uint8_t>(b); }).empty();
            });
        };
        (void)server.command("summon tnt 7 -50 7 {Tags:[\"f\"],NoGravity:1b,Glowing:1b,fuse:9999}");
        require(shown({0, 0, 64, 5, 8, 1, 0xff}), "a glowing thing that floats");
        says("data merge entity @e[tag=f,limit=1] {Silent:1b,Glowing:0b}", "commands.data.entity.modified");
        require(shown({0, 0, 0, 4, 8, 1, 0xff}), "silent, and without the glow");
        says("data get entity @e[tag=f,limit=1] NoGravity", "commands.data.entity.query");
        // A UUID names an entity as a selector does, and its lead is a field like the others.
        (void)server.command("summon pig 11 -60 5 {Tags:[\"p\"],NoAI:1b,UUID:[I;7,0,0,2]}");
        (void)server.command("summon cow 12 -60 5 {Tags:[\"l\"],NoAI:1b,UUID:[I;7,0,0,1],leash:{UUID:[I;7,0,0,2]}}");
        for (const auto* who : {"@e[tag=l,limit=1]", "00000007-0000-0000-0000-000000000001", "7-0-0-0-1"}) {
            says(std::format("data get entity {} leash.UUID[3]", who), "\"2\"");
            says(std::format("data get entity {} Rotation", who), "commands.data.entity.query");
        }
        says("data get entity 7-0-0-0-2 leash", "arguments.nbtpath.nothing_found");
        says("data modify storage t:a x set from entity 7-0-0-0-1 leash", "commands.data.storage.modified");
        says("data get entity 7-0-0-0-9 leash", "argument.entity.notfound.entity");
        // What sits on the entity stays there.
        (void)server.command("summon cow 9 -60 5 {Tags:[\"c\"],NoAI:1b,Passengers:[{id:\"chicken\",NoAI:1b},{id:\"armor_stand\"}]}");
        const auto riders = [&] {
            for (const auto& e : server.engine->dump().overworld().entities)
                if (e.kind == EntityKind::cow && e.position.x < 10) return gameplay::detail::travel::riders(e);
            return std::vector<EntityId>{};
        };
        const auto before = riders();
        require(before.size() == 2, "two riders");
        says("data merge entity @e[tag=c,limit=1] {CustomName:'\"Bob\"',Invulnerable:1b,Passengers:[]}", "commands.data.entity.modified");
        require(riders() == before, "the riders stay");
        (void)server.command("scoreboard objectives add n dummy");
        (void)server.command("scoreboard players set #a n 90");
        (void)server.command("execute store result entity @e[type=armor_stand,x=2,y=-58,z=2,distance=..2,limit=1] Rotation[0] float 0.5 run scoreboard players get #a n");
        bool turned{};
        std::string stands;
        for (const auto& e : server.engine->dump().overworld().entities)
            if (e.kind == EntityKind::armor_stand) {
                turned |= e.mob().yaw == 45.f && e.position.y == -58. && e.mob().glowing;
                stands += std::format(" {} at {}, glowing {};", e.mob().yaw, e.position.y, e.mob().glowing);
            }
        require(turned, "the stored result turns the stand, and the edits before it stay:" + stands);
    }
}
} // namespace
} // namespace circuit::test::species
