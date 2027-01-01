# SPDX-License-Identifier: AGPL-3.0-only
"""A player whose game has not yet said that it has loaded the world. `turn` is the play time of
that player, which runs on in a frozen world. In `harm` the first row with less health gives the
turn on which protection ends without a word from the game. The same blow is tried before and after
that word. In `deeds` compare the lists: an input that changes nothing before the word and works
after it is ignored while the game loads. Each deed uses a new player. Seed 1729.
"""
from probekit.scene import body, fields, load, passed
from probekit.scene import data as value

AT = "0.5 -60 0.5"
FLAGS = {"onGround": True, "hasHorizontalCollision": False}


def run(context):
    s = context.server
    s.setup("scoreboard objectives add turn minecraft.custom:minecraft.play_time", "setworldspawn 0 -60 0",
            "fill -2 -61 -2 12 -61 12 stone")
    load(s, "the_nether", -16, -16, 15, 15)
    load(s, "the_end", -16, -16, 15, 15)
    s.setup("execute in the_nether run fill -2 99 -2 2 99 2 stone", "execute in the_nether run fill -2 100 -2 2 104 2 air")
    names = (f"guest{i}" for i in range(100))

    def turn(name):
        row = s.ask(f"scoreboard players get {name} turn")[0]
        return int(row.split(" has ")[1].split()[0]) if " has " in row else 0

    def health(name):
        return float(value(s.ask(f"data get entity {name} Health")))

    def blows(name, until, blow="damage {} 1 generic"):
        """Strike once per turn. Keep the turns at which something changed."""
        rows, last = [], None
        for _ in range(3 * until):
            now, answer = turn(name), s.ask(blow.format(name))[0]
            state = [answer.split(" ")[0], health(name)]
            if state != last:
                rows.append([now, *state])
                last = state
            if now > until or state[1] <= 0:
                break
        return rows

    def harm(way, word):
        name = next(names)
        c = s.join(name, settled=way != "join" or word == "at once")
        s.setup(f"tp {name} {AT}")
        if way != "join":
            s.step(2)
            if way == "respawn":
                s.setup(f"kill {name}")
                c.respawn(word == "at once")
            else:
                s.setup(f"execute in the_nether run tp {name} 0.5 100 0.5")
                c.request(op="settle")
                if word == "at once":
                    c.settled()
        start = turn(name)
        rows = []
        if word == "later":
            rows = blows(name, start + 15)
            c.settled()
            rows.append("word")
        rows += blows(name, start + 90)
        c.quit()
        return {"start": start, "rows": rows}
    for way in ("join", "respawn", "level"):
        for word in ("at once", "later", "never"):
            context.case(f"harm after {way}, word {word}", lambda: [harm(way, word) for _ in range(2)])

    def unsettled(way):
        """What a further change does to a protection that still runs."""
        name = next(names)
        c = s.join(name, settled=way == "credits")
        s.setup(f"tp {name} {AT}")
        s.step(20 if way == "level" else 2)
        before = turn(name)
        if way == "level":
            s.setup(f"execute in the_nether run tp {name} 0.5 100 0.5")
        elif way == "again":
            c.quit()
            s.step(2)
            c = s.join(name, settled=False)
        else:
            s.setup(f"execute in the_end run tp {name} 0.5 150 0.5", "execute in the_end run fill -1 149 -1 1 149 1 stone",
                    "execute in the_end run setblock 0 150 0 end_portal")
            s.step(4)
            c.respawn(False)
        c.request(op="settle")
        start = turn(name)
        rows = blows(name, start + 90)
        where = body(s, name, "Dimension")
        c.quit()
        s.setup("?execute in the_end run setblock 0 150 0 air")
        return {"before": before, "start": start, "rows": rows, **where}
    for way in ("level", "again", "credits"):
        context.case(f"protected and then {way}", lambda: unsettled(way))

    def patience():
        """A game that never says the word is heard after as many turns."""
        name = next(names)
        c = s.join(name, settled=False)
        s.setup(f"tp {name} {AT} 0 30", "setblock 2 -60 2 lever[face=floor,facing=north,powered=false]")
        for _ in range(200):
            now = turn(name)
            c.use_on(2, -60, 2)
            c.request(op="settle")
            if passed(s.ask("execute if block 2 -60 2 lever[powered=true]")) or now > 100:
                break
        c.quit()
        return now
    context.case("first use without a word", patience)

    def kinds(blow):
        name = next(names)
        c = s.join(name, settled=False)
        s.setup(f"tp {name} {AT}")
        before = blows(name, turn(name) + 10, blow)
        c.settled()
        after = blows(name, turn(name) + 10, blow)
        c.quit()
        return [before, after]
    for blow in ("kill {}", "damage {} 3 out_of_world", "damage {} 3 in_fire", "damage {} 3 generic_kill", "effect give {} instant_damage"):
        context.case(f"harm by {blow.replace('{}', 'them')}", lambda: kinds(blow))

    def around(block):
        """What the surroundings do: a fire, a pool of lava, a portal."""
        name = next(names)
        c = s.join(name, settled=False)
        s.setup(f"tp {name} 6.5 -60 6.5", f"setblock 6 -60 6 {block}")
        rows = []
        for word in (False, True):
            if word:
                c.settled()
            begin = turn(name)
            for _ in range(40):
                s.step()
                if turn(name) >= begin + 12:
                    break
            rows.append(fields(s, f"entity {name}", "Health Fire Air fall_distance FallDistance Dimension Pos", optional=True))
        c.quit()
        s.setup("?setblock 6 -60 6 air")
        return rows
    for block in ("fire", "lava", "campfire", "water", "end_portal"):
        context.case(f"inside {block}", lambda: around(block))

    def deed(act, read, before=(), mode="survival"):
        name = next(names)
        c = s.join(name, settled=False)
        s.setup(f"gamemode {mode} {name}", f"tp {name} {AT} 0 30", *(line.replace("$", name) for line in before))
        s.step()
        start = turn(name)
        rows = [read(name)]
        for word in (False, True):
            if word:
                c.settled()
            act(c, name)
            c.request(op="settle")
            s.step(2)
            rows.append(read(name))
        rows.append({"turns": turn(name) - start})
        c.quit()
        return rows

    def seen(*tests):
        return lambda name: [passed(row) for row in s.answers([test.replace("$", name) for test in tests], asking=True)]

    def player(paths):
        return lambda name: body(s, name, paths, optional=True)

    def dig(c, name, status, face=1):
        c.sequence += 1
        c.send("block_dig", status=status, location={"x": 2, "y": -60, "z": 2}, face=face, sequence=c.sequence)
    stone = "setblock 2 -60 2 {}".format
    deeds = {
        "walk": (lambda c, n: c.send("position", x=body(s, n, "Pos")["Pos"][0] + .3, y=-60, z=.5, flags=FLAGS), player("Pos"), ()),
        "turn": (lambda c, n: c.look(body(s, n, "Rotation")["Rotation"][0] + 40, 10), player("Rotation"), ()),
        "lever": (lambda c, n: c.use_on(2, -60, 2), seen("execute if block 2 -60 2 lever[powered=true]"),
                  (stone("lever[face=floor,facing=north,powered=false]"),)),
        "place": (lambda c, n: c.use_on(2, -61, 2 if passed(s.ask("execute if block 2 -60 2 air")) else 3),
                  seen("execute if block 2 -60 2 dirt", "execute if block 2 -60 3 dirt"),
                  ("?fill 2 -60 2 2 -60 3 air", "give $ dirt 9")),
        "throw": (lambda c, n: c.use(0, 30), player("SelectedItem"), ("give $ snowball 9",)),
        "drop": (lambda c, n: dig(c, n, 4, 0), player("SelectedItem"), ("give $ diamond 9",)),
        "swap": (lambda c, n: dig(c, n, 6, 0), player("SelectedItem"), ("give $ diamond 9",)),
        "slot": (lambda c, n: c.send("held_item_slot", slotId=body(s, n, "SelectedItemSlot")["SelectedItemSlot"] + 1), player("SelectedItemSlot"), ()),
        "command": (lambda c, n: c.send("chat_command", command="trigger go add 1"), lambda n: s.ask(f"scoreboard players get {n} go"),
                    ("?scoreboard objectives add go trigger", "scoreboard players enable $ go")),
        "break": (lambda c, n: dig(c, n, 0), seen("execute if block 2 -60 2 air"), ("?" + stone("short_grass"),)),
        "sneak": (lambda c, n: c.sneak(True), lambda n: " 0 " in (s.ask(f"scoreboard players get {n} crouch") + [" 0 "])[0],
                  ("?scoreboard objectives add crouch minecraft.custom:minecraft.sneak_time", "scoreboard players set $ crouch 0")),
    }
    for name, (act, read, before) in deeds.items():
        context.case(f"deed {name}", lambda: deed(act, read, before))
    context.case("deed break in creative", lambda: deed(lambda c, n: dig(c, n, 0), seen("execute if block 2 -60 2 air"), ("?" + stone("stone"),), "creative"))

    def strike(mouse):
        name = next(names)
        s.setup("?kill @e[type=cow]", "?kill @e[type=villager]")
        kind = "cow" if mouse else "villager"
        c = s.join(name, settled=False)
        s.setup(f"tp {name} {AT} 0 30", f"summon {kind} 0.5 -60 2.5 {{NoAI:1b}}")
        s.step(2)
        ids = [p["entityId"] for way, packet, p in c.rows() if packet == "spawn_entity"
               and context.reports.names("entity_type")[p["type"]] == kind]
        if not ids:
            return "the creature was not shown"
        rows = []
        for word in (False, True):
            if word:
                c.settled()
            c.send("use_entity", target=ids[-1], mouse=mouse, hand=0, sneaking=False)
            c.request(op="settle")
            s.step(2)
            rows.append([body(s, f"@e[type={kind},limit=1]", "Health"),
                         [p for _, p, _ in c.rows() if p in ("open_window", "trade_list")]])
        c.quit()
        return rows
    context.case("deed strike", lambda: strike(1))
    context.case("deed talk", lambda: strike(0))
