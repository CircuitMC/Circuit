scoreboard players add #n c 1
execute if score #n c matches 5.. run return 3
function lab:ret_plain
scoreboard players add #after c 1
