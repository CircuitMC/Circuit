# Empty flat terrain in Anvil

The Anvil conversion API can preserve a feature-free overworld with zero terrain layers and a fixed `minecraft:the_void` biome. Existing blocks in saved columns remain part of the world. A nonempty layer list with the same biome still describes normal flat terrain.

## Reading

Set both `ImportOptions::read_flat_biome` and `ImportOptions::read_empty_flat`. An empty flat generator requires both flags under either unsupported-content policy. An older caller could otherwise turn a missing generator into a stone floor.

A recognized generator has an empty `layers` list. Features, lakes, structure generation and the bonus chest must be disabled. The structure override list may be absent or explicitly empty. `ImportReport::void_preset` records which form the file used. The spawn angle must be absent or zero. The feet coordinate in `SpawnY` equals the overworld minimum height. The reported ground position is one block below it.

## Writing

Pass the reported preset, biome and spawn to `ExportOptions` and leave `flat_layers` empty. The floor value must retain its default or equal the reported ground height. A caller that accepts explicit floor settings must reject a request for both a floor and an empty generator before conversion.

Without a preset, an empty layer vector keeps the legacy floor behavior. This conversion API does not activate a server preset or change simulation rules.
