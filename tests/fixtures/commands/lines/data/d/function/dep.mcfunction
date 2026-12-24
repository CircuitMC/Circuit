summon pig 3.5 -60 3.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}
tag @n[type=pig] add d1
tag @e[tag=d1] add d2
execute as @e[tag=d2] run scoreboard players add n S 1
kill @e[tag=d2]
execute unless entity @e[tag=d1] run scoreboard players add n S 10
