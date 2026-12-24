// SPDX-License-Identifier: AGPL-3.0-only
// Generated: what the official servers 1.21.4 and 1.21.8 answer to `data get entity`
// for an entity of each kind that was summoned with nothing but a command tag in
// a frozen world (UUID, Pos and Tags left out). A line that starts with "=" holds
// what the following lines share: every entity, every living body, every mob.
#include "entity_defaults.hpp"

namespace circuit::server {
const std::string_view saved_769 = R"~(=entity {Air: 300s, FallDistance: 0.0f, Fire: 0s, Invulnerable: 0b, Motion: [0.0d, 0.0d, 0.0d], OnGround: 0b, PortalCooldown: 0, Rotation: [0.0f, 0.0f]}
=living {AbsorptionAmount: 0.0f, ArmorItems: [{}, {}, {}, {}], Brain: {memories: {}}, DeathTime: 0s, FallFlying: 0b, HandItems: [{}, {}], HurtByTimestamp: 0, HurtTime: 0s}
=mob {ArmorDropChances: [0.0f, 0.0f, 0.0f, 0.0f], CanPickUpLoot: 0b, HandDropChances: [0.0f, 0.0f], LeftHanded: 0b, PersistenceRequired: 0b, attributes: []}
acacia_boat entity {}
acacia_chest_boat entity {Items: []}
allay mob {CanDuplicate: 0b, DuplicationCooldown: 0L, Health: 20.0f, Inventory: [], listener: {selector: {tick: -1L}, event_delay: 0}}
area_effect_cloud entity {Age: 0, Duration: 0, DurationOnUse: 0, Particle: {color: -1, type: "minecraft:entity_effect"}, Radius: 0.0f, RadiusOnUse: 0.0f, RadiusPerTick: 0.0f, ReapplicationDelay: 0, WaitTime: 0}
armadillo mob {Age: 0, ForcedAge: 0, Health: 12.0f, InLove: 0, scute_time: 7237, state: "idle"}
armor_stand living {DisabledSlots: 0, Health: 20.0f, Invisible: 0b, NoBasePlate: 0b, Pose: {}, ShowArms: 0b, Small: 0b, attributes: []}
arrow entity {HasBeenShot: 0b, PierceLevel: 0b, SoundEvent: "minecraft:entity.arrow.hit", crit: 0b, damage: 2.0d, inGround: 0b, item: {count: 1, id: "minecraft:arrow"}, life: 0s, pickup: 0b, shake: 0b}
axolotl mob {Age: 0, Air: 6000s, ForcedAge: 0, FromBucket: 0b, Health: 14.0f, InLove: 0, Variant: 0}
bamboo_chest_raft entity {Items: []}
bamboo_raft entity {}
bat mob {BatFlags: 0b, Health: 6.0f}
bee mob {Age: 0, AngerTime: 0, CannotEnterHiveTicks: 0, CropsGrownSincePollination: 0, ForcedAge: 0, HasNectar: 0b, HasStung: 0b, Health: 10.0f, InLove: 0, TicksSincePollination: 0}
birch_boat entity {}
birch_chest_boat entity {Items: []}
blaze mob {Health: 20.0f}
block_display entity {billboard: "fixed", block_state: {Name: "minecraft:air"}, glow_color_override: -1, height: 0.0f, interpolation_duration: 0, shadow_radius: 0.0f, shadow_strength: 1.0f, teleport_duration: 0, transformation: {left_rotation: [0.0f, 0.0f, 0.0f, 1.0f], translation: [0.0f, 0.0f, 0.0f], right_rotation: [0.0f, 0.0f, 0.0f, 1.0f], scale: [1.0f, 1.0f, 1.0f]}, view_range: 1.0f, width: 0.0f}
bogged mob {Health: 16.0f, sheared: 0b}
breeze mob {Health: 30.0f}
breeze_wind_charge entity {HasBeenShot: 0b, acceleration_power: 0.0d}
camel mob {Age: 0, Bred: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 32.0f, InLove: 0, LastPoseTick: 0L, Tame: 1b, Temper: 0}
cat mob {Age: 0, CollarColor: 14b, ForcedAge: 0, Health: 10.0f, InLove: 0, Sitting: 0b, variant: "minecraft:black"}
cave_spider mob {Health: 12.0f}
cherry_boat entity {}
cherry_chest_boat entity {Items: []}
chest_minecart entity {FlippedRotation: 0b, HasTicked: 0b, Items: []}
chicken mob {Age: 0, EggLayTime: 8489, ForcedAge: 0, Health: 4.0f, InLove: 0, IsChickenJockey: 0b}
cod mob {FromBucket: 0b, Health: 3.0f}
command_block_minecart entity {Command: "", FlippedRotation: 0b, HasTicked: 0b, SuccessCount: 0, TrackOutput: 1b, UpdateLastExecution: 1b}
cow mob {Age: 0, ForcedAge: 0, Health: 10.0f, InLove: 0}
creaking mob {Health: 1.0f}
creeper mob {ExplosionRadius: 3b, Fuse: 30s, Health: 20.0f, ignited: 0b}
dark_oak_boat entity {}
dark_oak_chest_boat entity {Items: []}
dolphin mob {Age: 0, Air: 4800s, ForcedAge: 0, GotFish: 0b, Health: 10.0f, Moistness: 0, TreasurePosX: 0, TreasurePosY: 0, TreasurePosZ: 0}
donkey mob {Age: 0, Bred: 0b, ChestedHorse: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 53.0f, InLove: 0, Tame: 0b, Temper: 0}
dragon_fireball entity {HasBeenShot: 0b, acceleration_power: 0.1d}
drowned mob {CanBreakDoors: 0b, DrownedConversionTime: -1, Health: 20.0f, InWaterTime: -1, IsBaby: 0b, attributes: [{id: "minecraft:movement_speed", base: 0.23000000417232513d}]}
egg entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:egg"}}
elder_guardian mob {Health: 80.0f}
end_crystal entity {ShowBottom: 1b}
ender_dragon mob {DragonDeathTime: 0, DragonPhase: 10, Health: 200.0f}
ender_pearl entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:ender_pearl"}}
enderman mob {AngerTime: 0, Health: 40.0f}
endermite mob {Health: 8.0f, Lifetime: 0}
evoker mob {CanJoinRaid: 0b, Health: 24.0f, PatrolLeader: 0b, Patrolling: 0b, SpellTicks: 0, Wave: 0}
evoker_fangs entity {Warmup: 0}
experience_bottle entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:experience_bottle"}}
experience_orb entity {Age: 0s, Count: 1, Health: 0s, Value: 0s}
eye_of_ender entity {Item: {count: 1, id: "minecraft:ender_eye"}}
falling_block entity {BlockState: {Name: "minecraft:sand"}, CancelDrop: 0b, DropItem: 1b, FallHurtAmount: 0.0f, FallHurtMax: 40, HurtEntities: 0b, Time: 0}
fireball entity {ExplosionPower: 1b, HasBeenShot: 0b, Item: {count: 1, id: "minecraft:fire_charge"}, acceleration_power: 0.1d}
firework_rocket entity {FireworksItem: {count: 1, id: "minecraft:firework_rocket"}, HasBeenShot: 0b, Life: 0, LifeTime: 0, ShotAtAngle: 0b}
fox mob {Age: 0, Crouching: 0b, ForcedAge: 0, Health: 10.0f, InLove: 0, Sitting: 0b, Sleeping: 0b, Trusted: [], Type: "red"}
frog mob {Age: 0, ForcedAge: 0, Health: 10.0f, InLove: 0, variant: "minecraft:temperate"}
furnace_minecart entity {FlippedRotation: 0b, Fuel: 0s, HasTicked: 0b, PushX: 0.0d, PushZ: 0.0d}
ghast mob {ExplosionPower: 1b, Health: 10.0f}
giant mob {Health: 100.0f}
glow_item_frame entity {Facing: 0b, Fixed: 0b, Invisible: 0b, Rotation: [0.0f, 90.0f], TileX: 8, TileY: 80, TileZ: 8}
glow_squid mob {Age: 0, DarkTicksRemaining: 0, ForcedAge: 0, Health: 10.0f}
goat mob {Age: 0, ForcedAge: 0, HasLeftHorn: 0b, HasRightHorn: 0b, Health: 10.0f, InLove: 0, IsScreamingGoat: 0b}
guardian mob {Health: 30.0f}
hoglin mob {Age: 0, ForcedAge: 0, Health: 40.0f, InLove: 0, TimeInOverworld: 0}
hopper_minecart entity {Enabled: 1b, FlippedRotation: 0b, HasTicked: 0b, Items: []}
horse mob {Age: 0, Bred: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 53.0f, InLove: 0, Tame: 0b, Temper: 0, Variant: 0}
husk mob {CanBreakDoors: 0b, DrownedConversionTime: -1, Health: 20.0f, InWaterTime: -1, IsBaby: 0b, attributes: [{id: "minecraft:movement_speed", base: 0.23000000417232513d}]}
illusioner mob {CanJoinRaid: 0b, Health: 32.0f, PatrolLeader: 0b, Patrolling: 0b, SpellTicks: 0, Wave: 0}
interaction entity {height: 1.0f, response: 0b, width: 1.0f}
iron_golem mob {AngerTime: 0, Health: 100.0f, PlayerCreated: 0b}
item entity {Age: 0s, Health: 5s, PickupDelay: 0s}
item_display entity {billboard: "fixed", glow_color_override: -1, height: 0.0f, interpolation_duration: 0, item_display: "none", shadow_radius: 0.0f, shadow_strength: 1.0f, teleport_duration: 0, transformation: {left_rotation: [0.0f, 0.0f, 0.0f, 1.0f], translation: [0.0f, 0.0f, 0.0f], right_rotation: [0.0f, 0.0f, 0.0f, 1.0f], scale: [1.0f, 1.0f, 1.0f]}, view_range: 1.0f, width: 0.0f}
item_frame entity {Facing: 0b, Fixed: 0b, Invisible: 0b, Rotation: [0.0f, 90.0f], TileX: 8, TileY: 80, TileZ: 8}
jungle_boat entity {}
jungle_chest_boat entity {Items: []}
leash_knot entity {}
lightning_bolt entity {}
llama mob {Age: 0, Bred: 0b, ChestedHorse: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 53.0f, InLove: 0, Strength: 1, Tame: 0b, Temper: 0, Variant: 0}
llama_spit entity {HasBeenShot: 0b}
magma_cube mob {Health: 20.0f, Size: 0, attributes: [{id: "minecraft:attack_damage", base: 1.0d}, {id: "minecraft:max_health", base: 1.0d}, {id: "minecraft:movement_speed", base: 0.30000001192092896d}, {id: "minecraft:armor", base: 3.0d}], wasOnGround: 0b}
mangrove_boat entity {}
mangrove_chest_boat entity {Items: []}
marker entity {data: {}}
minecart entity {FlippedRotation: 0b, HasTicked: 0b}
mooshroom mob {Age: 0, ForcedAge: 0, Health: 10.0f, InLove: 0, Type: "red"}
mule mob {Age: 0, Bred: 0b, ChestedHorse: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 53.0f, InLove: 0, Tame: 0b, Temper: 0}
oak_boat entity {}
oak_chest_boat entity {Items: []}
ocelot mob {Age: 0, ForcedAge: 0, Health: 10.0f, InLove: 0, Trusting: 0b}
ominous_item_spawner entity {spawn_item_after_ticks: 0L}
painting entity {TileX: 8, TileY: 80, TileZ: 8, facing: 0b, variant: "minecraft:alban"}
pale_oak_boat entity {}
pale_oak_chest_boat entity {Items: []}
panda mob {Age: 0, ForcedAge: 0, Health: 20.0f, HiddenGene: "normal", InLove: 0, MainGene: "normal"}
parrot mob {Age: 0, ForcedAge: 0, Health: 6.0f, InLove: 0, Sitting: 0b, Variant: 0}
phantom mob {AX: 0, AY: 0, AZ: 0, Health: 20.0f, Size: 0}
pig mob {Age: 0, ForcedAge: 0, Health: 10.0f, InLove: 0, Saddle: 0b}
piglin mob {Health: 16.0f, Inventory: [], TimeInOverworld: 0, attributes: [{id: "minecraft:movement_speed", base: 0.3499999940395355d}]}
piglin_brute mob {Health: 50.0f, TimeInOverworld: 0}
pillager mob {CanJoinRaid: 0b, CanPickUpLoot: 1b, Health: 24.0f, Inventory: [], PatrolLeader: 0b, Patrolling: 0b, Wave: 0}
polar_bear mob {Age: 0, AngerTime: 0, ForcedAge: 0, Health: 30.0f, InLove: 0}
potion entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:splash_potion"}}
pufferfish mob {FromBucket: 0b, Health: 3.0f, PuffState: 0}
rabbit mob {Age: 0, ForcedAge: 0, Health: 3.0f, InLove: 0, MoreCarrotTicks: 0, RabbitType: 0, attributes: [{id: "minecraft:attack_damage", base: 3.0d}]}
ravager mob {AttackTick: 0, CanJoinRaid: 0b, Health: 100.0f, PatrolLeader: 0b, Patrolling: 0b, RoarTick: 0, StunTick: 0, Wave: 0}
salmon mob {FromBucket: 0b, Health: 3.0f, type: "medium"}
sheep mob {Age: 0, Color: 0b, ForcedAge: 0, Health: 8.0f, InLove: 0, Sheared: 0b}
shulker mob {AttachFace: 0b, Color: 16b, Health: 30.0f, Peek: 0b}
shulker_bullet entity {HasBeenShot: 0b, Steps: 0, TXD: 0.0d, TYD: 0.0d, TZD: 0.0d}
silverfish mob {Health: 8.0f}
skeleton mob {Health: 20.0f, StrayConversionTime: -1}
skeleton_horse mob {Age: 0, Bred: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 15.0f, InLove: 0, SkeletonTrap: 0b, SkeletonTrapTime: 0, Tame: 0b, Temper: 0}
slime mob {Health: 20.0f, Size: 0, attributes: [{id: "minecraft:attack_damage", base: 1.0d}, {id: "minecraft:max_health", base: 1.0d}, {id: "minecraft:movement_speed", base: 0.30000001192092896d}], wasOnGround: 0b}
small_fireball entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:fire_charge"}, acceleration_power: 0.1d}
sniffer mob {Age: 0, ForcedAge: 0, Health: 14.0f, InLove: 0}
snow_golem mob {Health: 4.0f, Pumpkin: 1b}
snowball entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:snowball"}}
spawner_minecart entity {Delay: 0s, FlippedRotation: 0b, HasTicked: 0b, MaxNearbyEntities: 6s, MaxSpawnDelay: 800s, MinSpawnDelay: 200s, RequiredPlayerRange: 16s, SpawnCount: 4s, SpawnPotentials: [{data: {entity: {}}, weight: 1}], SpawnRange: 4s}
spectral_arrow entity {Duration: 200, HasBeenShot: 0b, PierceLevel: 0b, SoundEvent: "minecraft:entity.arrow.hit", crit: 0b, damage: 2.0d, inGround: 0b, item: {count: 1, id: "minecraft:spectral_arrow"}, life: 0s, pickup: 0b, shake: 0b}
spider mob {Health: 16.0f}
spruce_boat entity {}
spruce_chest_boat entity {Items: []}
squid mob {Age: 0, ForcedAge: 0, Health: 10.0f}
stray mob {Health: 20.0f}
strider mob {Age: 0, ForcedAge: 0, Health: 20.0f, InLove: 0, Saddle: 0b}
tadpole mob {Age: 0, FromBucket: 1b, Health: 6.0f}
text_display entity {alignment: "center", background: 1073741824, billboard: "fixed", default_background: 0b, glow_color_override: -1, height: 0.0f, interpolation_duration: 0, line_width: 200, see_through: 0b, shadow: 0b, shadow_radius: 0.0f, shadow_strength: 1.0f, teleport_duration: 0, text: '""', text_opacity: -1b, transformation: {left_rotation: [0.0f, 0.0f, 0.0f, 1.0f], translation: [0.0f, 0.0f, 0.0f], right_rotation: [0.0f, 0.0f, 0.0f, 1.0f], scale: [1.0f, 1.0f, 1.0f]}, view_range: 1.0f, width: 0.0f}
tnt entity {block_state: {Properties: {unstable: "false"}, Name: "minecraft:tnt"}, fuse: 0s}
tnt_minecart entity {FlippedRotation: 0b, HasTicked: 0b, fuse: -1}
trader_llama mob {Age: 0, Bred: 0b, ChestedHorse: 0b, DespawnDelay: 47999, EatingHaystack: 0b, ForcedAge: 0, Health: 53.0f, InLove: 0, Strength: 1, Tame: 0b, Temper: 0, Variant: 0}
trident entity {DealtDamage: 0b, HasBeenShot: 0b, PierceLevel: 0b, SoundEvent: "minecraft:item.trident.hit_ground", crit: 0b, damage: 2.0d, inGround: 0b, item: {count: 1, id: "minecraft:trident"}, life: 0s, pickup: 0b, shake: 0b}
tropical_fish mob {FromBucket: 0b, Health: 3.0f, Variant: 0}
turtle mob {Age: 0, ForcedAge: 0, HasEgg: 0b, Health: 30.0f, HomePosX: 0, HomePosY: 0, HomePosZ: 0, InLove: 0, TravelPosX: 0, TravelPosY: 0, TravelPosZ: 0}
vex mob {Health: 14.0f}
villager mob {Age: 0, FoodLevel: 0b, ForcedAge: 0, Gossips: [], Health: 20.0f, Inventory: [], LastGossipDecay: 0L, LastRestock: 0L, RestocksToday: 0, VillagerData: {profession: "minecraft:none", level: 1, type: "minecraft:plains"}, Xp: 0}
vindicator mob {CanJoinRaid: 0b, Health: 24.0f, PatrolLeader: 0b, Patrolling: 0b, Wave: 0}
wandering_trader mob {Age: 0, DespawnDelay: 0, ForcedAge: 0, Health: 20.0f, Inventory: []}
warden mob {Health: 500.0f, anger: {suspects: []}, listener: {selector: {tick: -1L}, event_delay: 0}}
wind_charge entity {HasBeenShot: 0b, acceleration_power: 0.0d}
witch mob {CanJoinRaid: 0b, Health: 26.0f, PatrolLeader: 0b, Patrolling: 0b, Wave: 0}
wither mob {Health: 300.0f, Invul: 0}
wither_skeleton mob {Health: 20.0f}
wither_skull entity {HasBeenShot: 0b, acceleration_power: 0.1d, dangerous: 0b}
wolf mob {Age: 0, AngerTime: 0, CollarColor: 14b, ForcedAge: 0, Health: 8.0f, InLove: 0, Sitting: 0b, attributes: [{id: "minecraft:max_health", base: 8.0d}], variant: "minecraft:pale"}
zoglin mob {Health: 40.0f}
zombie mob {CanBreakDoors: 0b, DrownedConversionTime: -1, Health: 20.0f, InWaterTime: -1, IsBaby: 0b, attributes: [{id: "minecraft:movement_speed", base: 0.23000000417232513d}]}
zombie_horse mob {Age: 0, Bred: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 15.0f, InLove: 0, Tame: 0b, Temper: 0}
zombie_villager mob {CanBreakDoors: 0b, ConversionTime: -1, DrownedConversionTime: -1, Health: 20.0f, InWaterTime: -1, IsBaby: 0b, VillagerData: {profession: "minecraft:leatherworker", level: 1, type: "minecraft:plains"}, Xp: 0, attributes: [{id: "minecraft:movement_speed", base: 0.23000000417232513d}]}
zombified_piglin mob {AngerTime: 0, CanBreakDoors: 0b, DrownedConversionTime: -1, Health: 20.0f, InWaterTime: -1, IsBaby: 0b, attributes: [{id: "minecraft:movement_speed", base: 0.23000000417232513d}]}
)~";
const std::string_view saved_772 = R"~(=entity {Air: 300s, Fire: 0s, Invulnerable: 0b, Motion: [0.0d, 0.0d, 0.0d], OnGround: 0b, PortalCooldown: 0, Rotation: [0.0f, 0.0f], fall_distance: 0.0d}
=living {AbsorptionAmount: 0.0f, Brain: {memories: {}}, DeathTime: 0s, FallFlying: 0b, HurtByTimestamp: 0, HurtTime: 0s}
=mob {CanPickUpLoot: 0b, LeftHanded: 0b, PersistenceRequired: 0b, attributes: []}
acacia_boat entity {}
acacia_chest_boat entity {Items: []}
allay mob {DuplicationCooldown: 0L, Health: 20.0f, Inventory: [], listener: {selector: {tick: -1L}, event_delay: 0}}
area_effect_cloud entity {Age: 0, Duration: -1, DurationOnUse: 0, Radius: 3.0f, RadiusOnUse: 0.0f, RadiusPerTick: 0.0f, ReapplicationDelay: 20, WaitTime: 20}
armadillo mob {Age: 0, ForcedAge: 0, Health: 12.0f, InLove: 0, scute_time: 11389, state: "idle"}
armor_stand living {DisabledSlots: 0, Health: 20.0f, Invisible: 0b, NoBasePlate: 0b, Pose: {}, ShowArms: 0b, Small: 0b, attributes: []}
arrow entity {HasBeenShot: 0b, PierceLevel: 0b, SoundEvent: "minecraft:entity.arrow.hit", crit: 0b, damage: 2.0d, inGround: 0b, item: {count: 1, id: "minecraft:arrow"}, life: 0s, pickup: 0b, shake: 0b}
axolotl mob {Age: 0, Air: 6000s, ForcedAge: 0, FromBucket: 0b, Health: 14.0f, InLove: 0, Variant: 0}
bamboo_chest_raft entity {Items: []}
bamboo_raft entity {}
bat mob {BatFlags: 0b, Health: 6.0f}
bee mob {Age: 0, AngerTime: 0, CannotEnterHiveTicks: 0, CropsGrownSincePollination: 0, ForcedAge: 0, HasNectar: 0b, HasStung: 0b, Health: 10.0f, InLove: 0, TicksSincePollination: 0}
birch_boat entity {}
birch_chest_boat entity {Items: []}
blaze mob {Health: 20.0f}
block_display entity {billboard: "fixed", block_state: {Name: "minecraft:air"}, glow_color_override: -1, height: 0.0f, interpolation_duration: 0, shadow_radius: 0.0f, shadow_strength: 1.0f, teleport_duration: 0, transformation: {left_rotation: [0.0f, 0.0f, 0.0f, 1.0f], translation: [0.0f, 0.0f, 0.0f], right_rotation: [0.0f, 0.0f, 0.0f, 1.0f], scale: [1.0f, 1.0f, 1.0f]}, view_range: 1.0f, width: 0.0f}
bogged mob {Health: 16.0f, sheared: 0b}
breeze mob {Health: 30.0f}
breeze_wind_charge entity {HasBeenShot: 0b, acceleration_power: 0.1d}
camel mob {Age: 0, Bred: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 32.0f, InLove: 0, LastPoseTick: 0L, Tame: 1b, Temper: 0}
cat mob {Age: 0, CollarColor: 14b, ForcedAge: 0, Health: 10.0f, InLove: 0, Sitting: 0b, variant: "minecraft:black"}
cave_spider mob {Health: 12.0f}
cherry_boat entity {}
cherry_chest_boat entity {Items: []}
chest_minecart entity {FlippedRotation: 0b, HasTicked: 0b, Items: []}
chicken mob {Age: 0, EggLayTime: 11295, ForcedAge: 0, Health: 4.0f, InLove: 0, IsChickenJockey: 0b, variant: "minecraft:temperate"}
cod mob {FromBucket: 0b, Health: 3.0f}
command_block_minecart entity {Command: "", FlippedRotation: 0b, HasTicked: 0b, SuccessCount: 0, TrackOutput: 1b, UpdateLastExecution: 1b}
cow mob {Age: 0, ForcedAge: 0, Health: 10.0f, InLove: 0, variant: "minecraft:temperate"}
creaking mob {Health: 1.0f}
creeper mob {ExplosionRadius: 3b, Fuse: 30s, Health: 20.0f, ignited: 0b, powered: 0b}
dark_oak_boat entity {}
dark_oak_chest_boat entity {Items: []}
dolphin mob {Age: 0, Air: 4800s, ForcedAge: 0, GotFish: 0b, Health: 10.0f, Moistness: 2400}
donkey mob {Age: 0, Bred: 0b, ChestedHorse: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 53.0f, InLove: 0, Tame: 0b, Temper: 0}
dragon_fireball entity {HasBeenShot: 0b, acceleration_power: 0.1d}
drowned mob {CanBreakDoors: 0b, DrownedConversionTime: -1, Health: 20.0f, InWaterTime: -1, IsBaby: 0b, attributes: [{id: "minecraft:movement_speed", base: 0.23000000417232513d}]}
egg entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:egg"}}
elder_guardian mob {Health: 80.0f}
end_crystal entity {ShowBottom: 1b}
ender_dragon mob {DragonDeathTime: 0, DragonPhase: 10, Health: 200.0f}
ender_pearl entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:ender_pearl"}}
enderman mob {AngerTime: 0, Health: 40.0f}
endermite mob {Health: 8.0f, Lifetime: 0}
evoker mob {CanJoinRaid: 0b, Health: 24.0f, PatrolLeader: 0b, Patrolling: 0b, SpellTicks: 0, Wave: 0}
evoker_fangs entity {Warmup: 0}
experience_bottle entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:experience_bottle"}}
experience_orb entity {Age: 0s, Count: 1, Health: 5s, Value: 0s}
eye_of_ender entity {Item: {count: 1, id: "minecraft:ender_eye"}}
falling_block entity {BlockState: {Name: "minecraft:sand"}, CancelDrop: 0b, DropItem: 1b, FallHurtAmount: 0.0f, FallHurtMax: 40, HurtEntities: 0b, Time: 0}
fireball entity {ExplosionPower: 1b, HasBeenShot: 0b, Item: {count: 1, id: "minecraft:fire_charge"}, acceleration_power: 0.1d}
firework_rocket entity {FireworksItem: {count: 1, id: "minecraft:firework_rocket"}, HasBeenShot: 0b, Life: 0, LifeTime: 0, ShotAtAngle: 0b}
fox mob {Age: 0, Crouching: 0b, ForcedAge: 0, Health: 10.0f, InLove: 0, Sitting: 0b, Sleeping: 0b, Trusted: [], Type: "red"}
frog mob {Age: 0, ForcedAge: 0, Health: 10.0f, InLove: 0, variant: "minecraft:temperate"}
furnace_minecart entity {FlippedRotation: 0b, Fuel: 0s, HasTicked: 0b, PushX: 0.0d, PushZ: 0.0d}
ghast mob {ExplosionPower: 1b, Health: 10.0f}
giant mob {Health: 100.0f}
glow_item_frame entity {Facing: 0b, Fixed: 0b, Invisible: 0b, ItemDropChance: 1.0f, ItemRotation: 0b, Rotation: [0.0f, 90.0f], block_pos: [I; 8, 80, 8]}
glow_squid mob {Age: 0, DarkTicksRemaining: 0, ForcedAge: 0, Health: 10.0f}
goat mob {Age: 0, ForcedAge: 0, HasLeftHorn: 1b, HasRightHorn: 1b, Health: 10.0f, InLove: 0, IsScreamingGoat: 0b}
guardian mob {Health: 30.0f}
happy_ghast mob {Age: 0, ForcedAge: 0, Health: 20.0f, InLove: 0, still_timeout: 0}
hoglin mob {Age: 0, CannotBeHunted: 0b, ForcedAge: 0, Health: 40.0f, InLove: 0, IsImmuneToZombification: 0b, TimeInOverworld: 0}
hopper_minecart entity {Enabled: 1b, FlippedRotation: 0b, HasTicked: 0b, Items: []}
horse mob {Age: 0, Bred: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 53.0f, InLove: 0, Tame: 0b, Temper: 0, Variant: 0}
husk mob {CanBreakDoors: 0b, DrownedConversionTime: -1, Health: 20.0f, InWaterTime: -1, IsBaby: 0b, attributes: [{id: "minecraft:movement_speed", base: 0.23000000417232513d}]}
illusioner mob {CanJoinRaid: 0b, Health: 32.0f, PatrolLeader: 0b, Patrolling: 0b, SpellTicks: 0, Wave: 0}
interaction entity {height: 1.0f, response: 0b, width: 1.0f}
iron_golem mob {AngerTime: 0, Health: 100.0f, PlayerCreated: 0b}
item entity {Age: 0s, Health: 5s, PickupDelay: 0s}
item_display entity {billboard: "fixed", glow_color_override: -1, height: 0.0f, interpolation_duration: 0, item_display: "none", shadow_radius: 0.0f, shadow_strength: 1.0f, teleport_duration: 0, transformation: {left_rotation: [0.0f, 0.0f, 0.0f, 1.0f], translation: [0.0f, 0.0f, 0.0f], right_rotation: [0.0f, 0.0f, 0.0f, 1.0f], scale: [1.0f, 1.0f, 1.0f]}, view_range: 1.0f, width: 0.0f}
item_frame entity {Facing: 0b, Fixed: 0b, Invisible: 0b, ItemDropChance: 1.0f, ItemRotation: 0b, Rotation: [0.0f, 90.0f], block_pos: [I; 8, 80, 8]}
jungle_boat entity {}
jungle_chest_boat entity {Items: []}
leash_knot entity {}
lightning_bolt entity {}
lingering_potion entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:lingering_potion"}}
llama mob {Age: 0, Bred: 0b, ChestedHorse: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 53.0f, InLove: 0, Strength: 1, Tame: 0b, Temper: 0, Variant: 0}
llama_spit entity {HasBeenShot: 0b}
magma_cube mob {Health: 1.0f, Size: 0, attributes: [{id: "minecraft:attack_damage", base: 1.0d}, {id: "minecraft:max_health", base: 1.0d}, {id: "minecraft:movement_speed", base: 0.30000001192092896d}, {id: "minecraft:armor", base: 3.0d}], wasOnGround: 0b}
mangrove_boat entity {}
mangrove_chest_boat entity {Items: []}
marker entity {}
minecart entity {FlippedRotation: 0b, HasTicked: 0b}
mooshroom mob {Age: 0, ForcedAge: 0, Health: 10.0f, InLove: 0, Type: "red"}
mule mob {Age: 0, Bred: 0b, ChestedHorse: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 53.0f, InLove: 0, Tame: 0b, Temper: 0}
oak_boat entity {}
oak_chest_boat entity {Items: []}
ocelot mob {Age: 0, ForcedAge: 0, Health: 10.0f, InLove: 0, Trusting: 0b}
ominous_item_spawner entity {spawn_item_after_ticks: 0L}
painting entity {block_pos: [I; 8, 80, 8], facing: 0b, variant: "minecraft:alban"}
pale_oak_boat entity {}
pale_oak_chest_boat entity {Items: []}
panda mob {Age: 0, ForcedAge: 0, Health: 20.0f, HiddenGene: "normal", InLove: 0, MainGene: "normal"}
parrot mob {Age: 0, ForcedAge: 0, Health: 6.0f, InLove: 0, Sitting: 0b, Variant: 0}
phantom mob {Health: 20.0f, size: 0}
pig mob {Age: 0, ForcedAge: 0, Health: 10.0f, InLove: 0, variant: "minecraft:temperate"}
piglin mob {CanPickUpLoot: 1b, CannotHunt: 0b, Health: 16.0f, Inventory: [], IsBaby: 0b, IsImmuneToZombification: 0b, TimeInOverworld: 0, attributes: [{id: "minecraft:movement_speed", base: 0.3499999940395355d}]}
piglin_brute mob {CanPickUpLoot: 1b, Health: 50.0f, IsImmuneToZombification: 0b, TimeInOverworld: 0}
pillager mob {CanJoinRaid: 0b, CanPickUpLoot: 1b, Health: 24.0f, Inventory: [], PatrolLeader: 0b, Patrolling: 0b, Wave: 0}
polar_bear mob {Age: 0, AngerTime: 0, ForcedAge: 0, Health: 30.0f, InLove: 0}
pufferfish mob {FromBucket: 0b, Health: 3.0f, PuffState: 0}
rabbit mob {Age: 0, ForcedAge: 0, Health: 3.0f, InLove: 0, MoreCarrotTicks: 0, RabbitType: 0, attributes: [{id: "minecraft:attack_damage", base: 3.0d}]}
ravager mob {AttackTick: 0, CanJoinRaid: 0b, Health: 100.0f, PatrolLeader: 0b, Patrolling: 0b, RoarTick: 0, StunTick: 0, Wave: 0}
salmon mob {FromBucket: 0b, Health: 3.0f, type: "medium"}
sheep mob {Age: 0, Color: 0b, ForcedAge: 0, Health: 8.0f, InLove: 0, Sheared: 0b}
shulker mob {AttachFace: 0b, Color: 16b, Health: 30.0f, Peek: 0b}
shulker_bullet entity {HasBeenShot: 0b, Steps: 0, TXD: 0.0d, TYD: 0.0d, TZD: 0.0d}
silverfish mob {Health: 8.0f}
skeleton mob {Health: 20.0f, StrayConversionTime: -1}
skeleton_horse mob {Age: 0, Bred: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 15.0f, InLove: 0, SkeletonTrap: 0b, SkeletonTrapTime: 0, Tame: 0b, Temper: 0}
slime mob {Health: 1.0f, Size: 0, attributes: [{id: "minecraft:attack_damage", base: 1.0d}, {id: "minecraft:max_health", base: 1.0d}, {id: "minecraft:movement_speed", base: 0.30000001192092896d}], wasOnGround: 0b}
small_fireball entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:fire_charge"}, acceleration_power: 0.1d}
sniffer mob {Age: 0, ForcedAge: 0, Health: 14.0f, InLove: 0}
snow_golem mob {Health: 4.0f, Pumpkin: 1b}
snowball entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:snowball"}}
spawner_minecart entity {Delay: 20s, FlippedRotation: 0b, HasTicked: 0b, MaxNearbyEntities: 6s, MaxSpawnDelay: 800s, MinSpawnDelay: 200s, RequiredPlayerRange: 16s, SpawnCount: 4s, SpawnPotentials: [{data: {entity: {}}, weight: 1}], SpawnRange: 4s}
spectral_arrow entity {Duration: 200, HasBeenShot: 0b, PierceLevel: 0b, SoundEvent: "minecraft:entity.arrow.hit", crit: 0b, damage: 2.0d, inGround: 0b, item: {count: 1, id: "minecraft:spectral_arrow"}, life: 0s, pickup: 0b, shake: 0b}
spider mob {Health: 16.0f}
splash_potion entity {HasBeenShot: 0b, Item: {count: 1, id: "minecraft:splash_potion"}}
spruce_boat entity {}
spruce_chest_boat entity {Items: []}
squid mob {Age: 0, ForcedAge: 0, Health: 10.0f}
stray mob {Health: 20.0f}
strider mob {Age: 0, ForcedAge: 0, Health: 20.0f, InLove: 0}
tadpole mob {Age: 0, FromBucket: 1b, Health: 6.0f}
text_display entity {alignment: "center", background: 1073741824, billboard: "fixed", default_background: 0b, glow_color_override: -1, height: 0.0f, interpolation_duration: 0, line_width: 200, see_through: 0b, shadow: 0b, shadow_radius: 0.0f, shadow_strength: 1.0f, teleport_duration: 0, text: "", text_opacity: -1b, transformation: {left_rotation: [0.0f, 0.0f, 0.0f, 1.0f], translation: [0.0f, 0.0f, 0.0f], right_rotation: [0.0f, 0.0f, 0.0f, 1.0f], scale: [1.0f, 1.0f, 1.0f]}, view_range: 1.0f, width: 0.0f}
tnt entity {block_state: {Properties: {unstable: "false"}, Name: "minecraft:tnt"}, fuse: 80s}
tnt_minecart entity {FlippedRotation: 0b, HasTicked: 0b, fuse: -1}
trader_llama mob {Age: 0, Bred: 0b, ChestedHorse: 0b, DespawnDelay: 47999, EatingHaystack: 0b, ForcedAge: 0, Health: 53.0f, InLove: 0, Strength: 1, Tame: 0b, Temper: 0, Variant: 0}
trident entity {DealtDamage: 0b, HasBeenShot: 0b, PierceLevel: 0b, SoundEvent: "minecraft:item.trident.hit_ground", crit: 0b, damage: 2.0d, inGround: 0b, item: {count: 1, id: "minecraft:trident"}, life: 0s, pickup: 0b, shake: 0b}
tropical_fish mob {FromBucket: 0b, Health: 3.0f, Variant: 0}
turtle mob {Age: 0, ForcedAge: 0, Health: 30.0f, InLove: 0, has_egg: 0b, home_pos: [I; 0, 0, 0]}
vex mob {Health: 14.0f}
villager mob {Age: 0, FoodLevel: 0b, ForcedAge: 0, Gossips: [], Health: 20.0f, Inventory: [], LastGossipDecay: 0L, LastRestock: 0L, RestocksToday: 0, VillagerData: {profession: "minecraft:none", level: 1, type: "minecraft:plains"}, Xp: 0}
vindicator mob {CanJoinRaid: 0b, Health: 24.0f, PatrolLeader: 0b, Patrolling: 0b, Wave: 0}
wandering_trader mob {Age: 0, DespawnDelay: 0, ForcedAge: 0, Health: 20.0f, Inventory: []}
warden mob {Health: 500.0f, anger: {suspects: []}, listener: {selector: {tick: -1L}, event_delay: 0}}
wind_charge entity {HasBeenShot: 0b, acceleration_power: 0.1d}
witch mob {CanJoinRaid: 0b, Health: 26.0f, PatrolLeader: 0b, Patrolling: 0b, Wave: 0}
wither mob {Health: 300.0f, Invul: 0}
wither_skeleton mob {Health: 20.0f}
wither_skull entity {HasBeenShot: 0b, acceleration_power: 0.1d, dangerous: 0b}
wolf mob {Age: 0, AngerTime: 0, CollarColor: 14b, ForcedAge: 0, Health: 8.0f, InLove: 0, Sitting: 0b, attributes: [{id: "minecraft:max_health", base: 8.0d}], sound_variant: "minecraft:classic", variant: "minecraft:pale"}
zoglin mob {Health: 40.0f, IsBaby: 0b}
zombie mob {CanBreakDoors: 0b, DrownedConversionTime: -1, Health: 20.0f, InWaterTime: -1, IsBaby: 0b, attributes: [{id: "minecraft:movement_speed", base: 0.23000000417232513d}]}
zombie_horse mob {Age: 0, Bred: 0b, EatingHaystack: 0b, ForcedAge: 0, Health: 15.0f, InLove: 0, Tame: 0b, Temper: 0}
zombie_villager mob {CanBreakDoors: 0b, ConversionTime: -1, DrownedConversionTime: -1, Health: 20.0f, InWaterTime: -1, IsBaby: 0b, VillagerData: {profession: "minecraft:none", level: 1, type: "minecraft:plains"}, Xp: 0, attributes: [{id: "minecraft:movement_speed", base: 0.23000000417232513d}]}
zombified_piglin mob {AngerTime: 0, CanBreakDoors: 0b, DrownedConversionTime: -1, Health: 20.0f, InWaterTime: -1, IsBaby: 0b, attributes: [{id: "minecraft:movement_speed", base: 0.23000000417232513d}]}
)~";
} // namespace circuit::server
