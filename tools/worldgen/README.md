# Comparing generated terrain with an official server

These tools treat the official server as a black box. They read only what it saves.

1. `record.py` starts an official server with ticks frozen, force-loads the requested areas, saves them and copies the region files, the entity files, `level.dat` and the console log into an output directory. A `manifest.json` holds the version, seed, areas and SHA-256 of every file. Pass `--collect` to copy the files of a run that saved but did not finish.
2. `terrain-dump` (`xmake build terrain-dump`) writes the generated columns of one area. It needs the same jar and the biome reports of its data generator. With `--survey=1` it lists the features and structures it refuses instead.
3. `compare.py` reports the differing blocks and biome cells, first by pair of blocks and then by group of touching cells. A second recording of the same seed (`--repeat`) separates the cells on which two official runs disagree. Leaves that differ in their distance alone are counted separately: a recording is taken before the first tick, when official leaves still hold their provisional distances.

The comparison does not cover block entities, heightmaps, light or scheduled ticks yet.

```console
python3 tools/worldgen/record.py --jar server.jar --version 1.21.8 --seed 1 --port 25700 \
    --work /tmp/run --out recordings/a --area overworld:0,0,15,15
terrain-dump --version=1.21.8 --jar=server.jar --reports=generated/reports --seed=1 \
    --dimension=overworld --area=0,0,15,15 --out=/tmp/area.bin
python3 tools/worldgen/compare.py --official recordings/a/overworld --terrain /tmp/area.bin
```

Recordings contain output of the official server. Keep them out of the repository.
