schedule function t:say 1t append
execute store result storage t:t g int 1 run schedule function t:say2 1t append
tellraw @a {"nbt":"g","storage":"t:t"}
function t:tq
