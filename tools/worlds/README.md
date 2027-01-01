# Comparing saved worlds

`compare_worlds.py` reads two Java Edition world directories and lists every field that is gone, new or changed. Use it to see what a conversion or a newer release does to a world. It only reads, and it needs nothing but Python 3.12.

```console
$ python3 tools/worlds/compare_worlds.py tests/fixtures/anvil/1.21.4 \
      tests/fixtures/anvil/1.21.4-opened-by-1.21.8 --part files --limit 1 --width 70
changed DIM-1/data/chunks.dat.DataVersion x1
    DIM-1/data/chunks.dat: 4189 -> 4440
gone DIM-1/data/chunks.dat.data.Forced x1
    DIM-1/data/chunks.dat: [L;0] -> -
...
```

- Values keep their NBT type: `1b` and `1` differ, and so do a list of numbers and an array.
- Chunks are matched by position, entities by UUID, block entities and scheduled ticks by position, and named list entries by their name. The order of these lists is not compared.
- Blocks and biomes are compared cell by cell, whatever their palettes look like.
- Chunks that are not finished in the first world are left out unless `--full` is given.
- `--skip 'chunk.LastUpdate'` leaves out a field and accepts `*`. `--part region` reads only one kind of file.

The exit status is 0 when nothing differs and 1 otherwise.
