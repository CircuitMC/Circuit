$scoreboard players set #m c $(x)
scoreboard players add #n c 1
execute if score #n c matches ..30 store result storage lab:s x int 1 run scoreboard players get #n c
execute if score #n c matches ..30 run function lab:macro with storage lab:s
