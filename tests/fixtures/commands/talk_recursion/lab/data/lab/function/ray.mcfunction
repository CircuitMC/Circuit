scoreboard players add #n c 1
execute unless block ~ ~ ~ stone positioned ^ ^ ^0.5 if entity @s[distance=..40] run function lab:ray
execute if block ~ ~ ~ stone run setblock ~ ~1 ~ gold_block
