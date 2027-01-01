# SPDX-License-Identifier: AGPL-3.0-only
"""An operator types each command in the chat. A row has the replies and the particle packets
as bytes. The block, item and registry numbers in them belong to the version. Without extra
arguments the particle stays at the place with no spread, no speed and count zero.
"""
from probekit.bare import Bare, Packets, text

PLAIN = ("flame", "flame{}", "flame{color:1}", "minecraft:flame{}", "FLAME", "flame{", "flame []", "lab:none", "lab:none{}")
OPTIONS = {
    "block": ("", "{}", '{block_state:"stone"}', '{block_state:"minecraft:oak_stairs"}', '{block_state:{Name:"stone"}}',
              '{block_state:{Name:"minecraft:oak_stairs",Properties:{facing:"east",half:"top"}}}',
              '{block_state:{Name:"oak_stairs",Properties:{facing:"up"}}}', '{block_state:{Name:"oak_stairs",Properties:{lab:"1"}}}',
              '{block_state:"oak_stairs[facing=east]"}', '{block_state:"lab:none"}', '{block_state:5}', '{block_state:{}}',
              '{block_state:"stone",lab:1}', '{Block_state:"stone"}', '{block_state:"air"}', " stone"),
    "block_crumble": ("", '{block_state:"stone"}'),
    "block_marker": ("", '{block_state:"barrier"}', '{block_state:"light"}'),
    "dust_pillar": ("", '{block_state:"stone"}'),
    "falling_dust": ("", '{block_state:"sand"}'),
    "dust": ("", "{}", "{color:[1.0,0.5,0.25],scale:1.0}", "{color:[1.0f,0.5f,0.25f],scale:1.0f}", "{color:[1,0,1],scale:2}",
             "{color:16711680,scale:1.5}", "{color:-1,scale:1}", "{color:[2.0,-1.0,0.0],scale:1}", "{color:[1.0,0.5],scale:1}",
             "{color:[1.0,0.5,0.25]}", "{scale:1}", "{color:[1.0,0.5,0.25],scale:0.001}", "{color:[1.0,0.5,0.25],scale:4.5}",
             "{color:[1.0,0.5,0.25],scale:4}", "{color:[1.0,0.5,0.25],scale:0.01}", '{color:"red",scale:1}',
             "{color:[0.1,0.2,0.3],scale:1}", "{color:[I;1,0,1],scale:1}", " 1 0 0 1"),
    "dust_color_transition": ("", "{from_color:[1.0,0.0,0.0],to_color:[0.0,0.0,1.0],scale:1}",
                              "{from_color:255,to_color:65280,scale:3.5}", "{from_color:[1.0,0.0,0.0],scale:1}",
                              "{from_color:[1.0,0.0,0.0],to_color:[0.0,0.0,1.0]}", "{from_color:1,to_color:2,scale:9}"),
    "entity_effect": ("", "{color:[1.0,0.5,0.25,0.5]}", "{color:-65536}", "{color:[1.0,0.5,0.25]}", "{color:16711680}",
                      "{color:[1.0,0.5,0.25,2.0]}", "{color:[0.1,0.2,0.3,0.4]}"),
    "tinted_leaves": ("", "{color:[1.0,0.5,0.25,0.5]}", "{color:-65536}", "{color:[1.0,0.5,0.25]}"),
    "item": ("", "{}", '{item:"stone"}', '{item:"minecraft:diamond_sword"}', '{item:{id:"stone"}}', '{item:{id:"stone",count:3}}',
             '{item:{id:"diamond_sword",components:{"minecraft:damage":5}}}', '{item:{id:"stone",count:0}}', '{item:{id:"stone",count:100}}',
             '{item:"air"}', '{item:"lab:none"}', '{item:{id:"stone",components:{"lab:none":1}}}', " stone"),
    "sculk_charge": ("", "{roll:1.0}", "{roll:0.5f}", "{roll:3}", "{}", '{roll:"1"}', " 1"),
    "shriek": ("", "{delay:5}", "{delay:-5}", "{delay:5.7}", "{}", "{delay:300b}"),
    "trail": ("", "{target:[1.0,2.0,3.0],color:255,duration:20}", "{target:[1,2,3],color:[1.0,0.0,0.0],duration:20}",
              "{target:[1.0,2.0,3.0],color:255}", "{target:[1.0,2.0,3.0],color:255,duration:0}",
              "{target:[1.0,2.0,3.0],color:255,duration:-4}", "{target:[1.0,2.0],color:255,duration:20}", "{color:255,duration:20}"),
    "vibration": ("", '{destination:{type:"block",pos:[I;1,-60,3]},arrival_in_ticks:20}',
                  '{destination:{type:"minecraft:block",pos:[1,-60,3]},arrival_in_ticks:20}',
                  '{destination:{type:"block",pos:[1.5,2.0,3.0]},arrival_in_ticks:20}',
                  '{destination:{type:"entity",source_entity:[I;1,2,3,4],y_offset:1.0},arrival_in_ticks:20}',
                  '{destination:{type:"lab"},arrival_in_ticks:20}', '{destination:{type:"block",pos:[I;1,-60,3]}}',
                  '{destination:{type:"block",pos:[I;1,-60,3]},arrival_in_ticks:-1}', "{arrival_in_ticks:20}"),
}
SHAPES = (" ~ ~1 ~", " 1 -59 1 .5 1 2 .25 7", " 1 -59 1 0 0 0 1 0 force", " 1 -59 1 0 0 0 1 3 normal @a")


def run(context):
    server = context.server
    packets = Packets(context.reports)
    client = Bare(server, packets, "alice")
    server.clients.append(client)
    server.ask("tp alice 0.5 -60 0.5")

    def say(command):
        begin = len(client.rows)
        client.send("chat_command", text(command))
        return client.result(begin, settle=0.06)

    for spelling in PLAIN:
        context.case(spelling, lambda: say("particle " + spelling))
    for name, options in OPTIONS.items():
        for option in options:
            context.case(name + option, lambda: say(f"particle {name}{option}"))
    for name, option in (("block", '{block_state:"stone"}'), ("dust", "{color:[1.0,0.5,0.25],scale:1.0}"),
                         ("item", '{item:"stone"}')):
        for shape in SHAPES:
            context.case(name + option + shape, lambda: say(f"particle {name}{option}{shape}"))
