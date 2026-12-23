execute unless entity @s run tellraw @a "nobody"
summon armor_stand ~ ~ ~ {NoGravity:1b,Tags:["who"]}
tellraw @a {"nbt":"Pos","entity":"@e[tag=who]"}
kill @e[tag=who]
