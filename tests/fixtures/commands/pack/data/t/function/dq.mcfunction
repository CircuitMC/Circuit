execute store result storage t:t g int 1 run time query gametime
execute store result storage t:t d int 1 run time query daytime
tellraw @a [{"nbt":"g","storage":"t:t"}," ",{"nbt":"d","storage":"t:t"}]
