execute summon pig run tag @s add fresh
execute as @e[tag=fresh] run scoreboard players add b S 1
execute at @s summon pig run function d:mark
kill @e[type=pig]
