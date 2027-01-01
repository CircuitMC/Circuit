# Comparing generated terrain with an official server

These tools treat the official server as a black box. They read only what it saves.

1. `record.py` starts an official server with ticks frozen, force-loads the requested areas, saves them and copies the region files, the entity files, `level.dat` and the console log into an output directory. A `manifest.json` holds the version, seed, areas and SHA-256 of every file. Pass `--collect` to copy the files of a run that saved but did not finish. `--pack` adds a data pack: a pack that leaves a biome one feature, next to one that leaves it none, shows what that feature does without the order of its neighbours.
2. `terrain-dump` (`xmake build terrain-dump`) writes the generated columns of one area. `--revision=3` generates as an earlier generator revision did, and `--digest=1` prints the sum of each column that the revision cases expect. It needs the same jar and the biome reports of its data generator. With `--survey=1` it lists the features and structures it refuses instead.
3. `compare.py` reports the differing blocks and biome cells, first by pair of blocks and then by group of touching cells. A second recording of the same seed (`--repeat`) separates the cells on which two official runs disagree. Leaves that differ in their distance alone are counted separately: a recording is taken before the first tick, when official leaves still hold their provisional distances.
4. `packs.py` writes data packs for `record.py --pack`. A `sparse` pack keeps a few features and tries them in few columns, so that one feature rarely meets another: what still differs is a fault of its rule. A `dense` pack fills a flat dimension with one structure.
5. `rooms.py` learns from such a dense world what each kind of structure piece writes. Use one world that is solid around the pieces, where an unwritten cell still shows the ground, and one with air below them (`--hollow`) for the supports. The tables of `src/server/fortress_plans.cpp` come from it:

   ```console
   python3 tools/worldgen/rooms.py --name fortress --form code --structure minecraft:fortress \
       --dimension the_nether --ground netherrack --skip chest --skip spawner \
       --hollow recordings/fortress-low recordings/fortress-solid
   ```

Compare stages from the first one on: noise, carvers and surface do not depend on the order of the columns, so a pack without features must leave no difference. With features, count the cells on which two official runs in opposite order agree.

The comparison does not cover block entities, heightmaps, light or scheduled ticks yet.

```console
python3 tools/worldgen/record.py --jar server.jar --version 1.21.8 --seed 1 --port 25700 \
    --work /tmp/run --out recordings/a --area overworld:0,0,15,15
terrain-dump --version=1.21.8 --jar=server.jar --reports=generated/reports --seed=1 \
    --dimension=overworld --area=0,0,15,15 --out=/tmp/area.bin
python3 tools/worldgen/compare.py --official recordings/a/overworld --terrain /tmp/area.bin
```

Recordings contain output of the official server. Keep them out of the repository.
