tag @s add me
execute as @e[tag=me] run scoreboard players add m S 1
execute if entity @s[tag=me] run tellraw @a "tagged"
tag @s remove me
return 7
