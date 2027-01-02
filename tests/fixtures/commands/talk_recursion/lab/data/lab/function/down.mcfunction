scoreboard players remove #n c 1
execute if score #n c matches 1.. run function lab:down
scoreboard players add #after c 1
