# Worlds saved by the official servers

Three small flat worlds (seed 1), recorded on 2026-12-24 with unmodified official dedicated servers. All blocks, items, entities and settings in them were placed with commands written for this project; the two players are offline test names. The files hold only saved world data and no part of a game program or its assets.

| Directory | Contents |
| --- | --- |
| `1.21.4` | Built and saved by Java Edition 1.21.4 (data version 4189) |
| `1.21.8` | The same contents, built and saved by Java Edition 1.21.8 (data version 4440) |
| `1.21.4-opened-by-1.21.8` | The first world after 1.21.8 opened and saved it once. Files that 1.21.8 did not rewrite keep data version 4189 |

Each world holds two of every block entity (one without data), about eighty kinds of item components, one of every entity that can be summoned and about eighty entities with data. `session.lock`, the point-of-interest files and unfinished outer columns are left out.

`*.losses.txt` lists what the importer changes or leaves out of each world; `tests/anvil/official_world_cases.cpp` compares it.
