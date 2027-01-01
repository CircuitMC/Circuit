# SPDX-License-Identifier: AGPL-3.0-only
"""Each answer of datapack create with the files below datapacks afterwards."""
from probekit.exchange import Exchange

NAMES = ("a_b", "a-b", "a.b", "1", "A", "a:b", "minecraft:x", "a/b", "é", "a+b", ".", "..", ".a", "a.", "-", "_", "", "con", "x" * 64)
DESCRIPTIONS = ('Plain', '"two words"', "'single'", '{text:"x",color:"red",bold:true}', '["a",{text:"b"}]', '{translate:"item.minecraft.stick",with:["a"]}',
                '{selector:"@s"}', '{score:{name:"@s",objective:"o"}}', '{text:"x",click_event:{action:"open_url",url:"https://example.invalid/"}}',
                '{text:"x",hover_event:{action:"show_text",value:"y"}}', '5', 'true', '{}', '[]', '"\\u00e9<&\\"\\\\\\n"', 'a b', '{text:"x",odd:1}')


def run(context):
    server = context.server
    client = server.join("alice")
    server.setup("op alice", "tick rate 50")
    exchange = Exchange(context, client, create=True)

    def tree():
        root = server.world / "datapacks"
        return {p.relative_to(root).as_posix(): p.read_bytes().hex() if p.is_file() else "directory"
                for p in sorted(root.rglob("*"))}

    def create(words):
        before = tree()
        result = exchange.say("datapack create " + words)
        return {**result, "files": {name: data for name, data in tree().items() if before.get(name) != data}}

    for name in NAMES:
        context.case(f"name {name}", lambda: create(f'"{name}" "x"'))
    context.case("name without quotes", lambda: create('un_quoted "x"'))
    for number, words in enumerate(DESCRIPTIONS):
        context.case(f"description {words}", lambda: create(f"d{number} {words}"))
    for words in ("", "only", "only "):
        context.case(f"missing {words!r}", lambda: create(words))
    context.case("listing", lambda: exchange.say("datapack list available"))
