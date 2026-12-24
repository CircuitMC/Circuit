summon cow 5.5 -60 3.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}
summon cow 7.5 -60 3.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}
execute as @e[type=cow] at @s run function d:mark
execute if entity @e[type=cow,tag=seen] run scoreboard players add c S 100
kill @e[type=cow]
