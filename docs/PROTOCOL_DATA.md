# Protocol data

The sources of Circuit's numeric protocol data, the checks that guard them, and the wire differences between the two target versions. The packet layouts are in `src/server/wire.cpp` and the tables in `src/protocol/`.

Numeric protocol data is compiled from public documentation, and every table names its source.

| Data | Source | Tool |
| --- | --- | --- |
| Packet ids | minecraft.wiki "Java Edition protocol/Packets", revision 3258009 (1.21.8) and 2938097 (1.21.4) | `tools/extract_packet_ids.py` |
| Block states, items, entity types | PrismarineJS minecraft-data (MIT) at commit `095709f3`, which the wiki's protocol FAQ points to | `tools/compile_content_tables.py` |
| Registry entries, their data and the biome tags 1.21.4 needs | minecraft.wiki pages cited in `src/server/registries.cpp` | by hand |
| Item component schema and static registry sizes | PrismarineJS minecraft-data `protocol.json` and registry tables at the same commit | `tools/compile_components.py` |
| Sounds of blocks | What a bystander heard on both official servers (`tools/probe/topics/blocks/hearing`) | `tools/compile_block_sounds.py` |
| Outlines of block states | Lines of sight on both official servers (`tools/probe/topics/blocks/outlines`) | `tools/compile_block_outlines.py` |
| Map colors of block states | What held maps drew on both official servers for every state Circuit's probe placed (`tests/fixtures/maps/colors-*.txt`), with PrismarineJS minecraft-data's collision shapes at the same commit for the waterlogged rule | `tools/compile_map_colors.py` |
| Game rules | minecraft.wiki "Game rule" revision 3099622 | by hand, in `src/contracts/version.cpp` |
| Field layouts | minecraft.wiki protocol pages at the same revisions | by hand, in `src/server/wire.cpp` |

## Consistency checks

- **Packet ids:** where the two public sources name the same packet (83 packets), their ids agree. Per state and direction they list the same number of packets for 1.21.8.
- **1.21.4 packet count:** minecraft-data lists two more serverbound configuration packets for 1.21.4, `custom_report_details` and `server_links`. These are clientbound packets in the wiki's tables, so the server follows the wiki. The eight ids both sources share agree.
- The [block state comparison](#checking-the-block-state-reports) verifies the defaults and state IDs for every property combination in both releases.
- **Registries and game rules:** every synchronized registry has the same entries as the official server's configuration, and each bundle's game rules are the official server's `/gamerule` list (`tests/fixtures/registries/`, observed 2026-10-10). The check found the four element paintings missing from the painting table, now added. The official servers also send registries Circuit does not: enchantments (their definitions need item and enchantment tags), and in 1.21.8 dialogs and the game-test registries.

**1.21.4 differences.** The 1.21.4 wire protocol differs from 1.21.8 in what the server uses:
- **Chunk data:** heightmaps are an NBT compound, and paletted containers carry their data-array length.
- **Registries:** the cat, chicken, cow, frog, pig and wolf-sound variants are not synchronized, "Dennis" is not yet a painting, and the jukebox songs lack Tears and Lava Chicken.
- **Tags:** its wolf variants need the `is_badlands`, `is_jungle` and `is_savanna` biome tags, which the server sends.

The real client exercised the rest with the first generation's server.

## Checking the block state reports

Circuit builds its internal registry and protocol tables from public data. A separate test compares them with the block states in each official server's data report. The checked-in observations contain only counts and hashes. They cover names, property assignments, defaults and numeric state IDs. Block placement, collision shapes, light and other gameplay rules need separate tests.

To reproduce the observations, use Java 21 and the two official server jars listed in the [version manifests](../compatibility/versions/). Check each jar against the manifest's server SHA-256, then set the [jar variables](DEVELOPMENT.md) to their absolute paths. From the repository root, run each report in a fresh directory outside the checkout.

```sh
set -eu
reader="$PWD/tools/block_state_report.py"
for jar in "$CIRCUIT_VANILLA_JAR_1_21_4" "$CIRCUIT_VANILLA_JAR_1_21_8"
do
    dir=$(mktemp -d)
    (
        cd "$dir"
        java -DbundlerMainClass=net.minecraft.data.Main -jar "$jar" --reports
        python3 -B "$reader" generated/reports/blocks.json
    )
done
```

| Release | Blocks | States | SHA-256 of normalized states |
| --- | ---: | ---: | --- |
| 1.21.4 | 1,095 | 27,866 | `b40b69a8462e654fd454c333baeabe081aa4917d873fc8c2bb1106db9866c38a` |
| 1.21.8 | 1,105 | 27,946 | `7343f01df0abae387788c62411cf3ffdf329ae0651e35561c76bc7f13f2b6c37` |

The reader requires one default and every combination of property values for each block. It hashes ASCII lines in ascending order of contiguous state IDs starting at zero. Each line contains the decimal ID, a tab, the default flag (`0` or `1`), another tab, the full namespaced block notation and a line feed. Property keys are sorted. Blocks without properties omit the brackets.

[The registry test](../tests/content/block_state_report_cases.cpp) constructs the same stream from Circuit, checks both lookup directions and verifies the corresponding protocol defaults. The two releases share 27,854 states. Another 12 occur only in 1.21.4 and 92 only in 1.21.8. Among shared states, 25,803 have different wire IDs.
