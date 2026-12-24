execute if entity @s[tag=seen] run return fail
tag @s add seen
scoreboard players add c S 1
execute positioned ~ ~ ~ run setblock ~ ~3 ~ stone
say marked
