summon pig 3.5 -60 3.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}
tag @n[type=pig] add d1
tag @e[tag=none] add x
tp @e[tag=d1] 3.5 -60 9.5
execute positioned 3.5 -60 9.5 as @e[tag=d1,distance=..1] run scoreboard players add f S 1
kill @e[tag=d1]
