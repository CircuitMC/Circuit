scoreboard players add #n c 1
scoreboard players remove @s d 1
execute if score @s d matches 1.. run function lab:twice_until
execute if score @s d matches 1.. run function lab:twice_until
scoreboard players add @s d 1
