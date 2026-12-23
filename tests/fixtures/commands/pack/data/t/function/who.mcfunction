execute unless entity @s run tellraw @a "nobody"
execute positioned ~ ~ ~ summon marker run tellraw @a {"nbt":"Pos","entity":"@s"}
kill @e[type=marker]
