'use strict'
// SPDX-License-Identifier: AGPL-3.0-only
// One survival player from the first tree to the killed dragon and wither. The host asks for one stage
// at a time and may restart or kill the server between two of them.
const { Player, Vec3, sleep, note, until, serve, HOSTILE } = require('./play.cjs')

const start = JSON.parse(process.argv[2])
const hero = new Player(start, start.names[0])
const places = {}
const AIR = /^(cave_|void_)?air$/
const enchanted = (list) => start.enchantments === 'direct' ? `enchantments={${list}}` : `enchantments={levels:{${list}}}`
const need = (ok, what) => { if (!ok) throw new Error(what) }
const has = (name, n = 1) => need(hero.count(name) >= n, `${n} ${name} expected, got ${hero.count(name)} in ${hero.bag()}`)
const entities = (name) => Object.values(hero.bot.entities).filter((e) => e.name === name)
const block = (x, y, z) => hero.bot.blockAt(new Vec3(x, y, z))

async function surface () {
  // Back to daylight, where trees and animals are.
  const p = places.camp
  if (p && (hero.bot.game.dimension !== 'overworld' || hero.at.distanceTo(p) > 12)) {
    await hero.help('the way home')
    await hero.move(p.x, p.y, p.z, 'overworld')
  }
}

async function walkInto (test, target, seconds) {
  const end = Date.now() + seconds * 1000
  while (!await test() && Date.now() < end) {
    const dx = target.x - hero.at.x; const dz = target.z - hero.at.z
    if (Math.hypot(dx, dz) > 0.2) {
      await hero.bot.look(Math.atan2(-dx, -dz), 0, true)
      hero.bot.setControlState('forward', true)
      hero.bot.setControlState('jump', hero.bot.entity.isCollidedHorizontally)
    } else hero.bot.setControlState('forward', false)
    await sleep(40)
  }
  hero.bot.clearControlStates()
  return test()
}

// After a death the things lie where the player died.
async function recover (deaths) {
  if (hero.deaths === deaths) return
  await until(() => hero.bot.health > 0, 'the respawn', 60000)
  const p = hero.graveyard
  await hero.help('back to the grave')
  await hero.move(p.x, Math.max(p.y, -60), p.z, hero.grave)
  await hero.collect(10, 15)
}

const stages = {
  async wood () {
    places.camp = hero.at.clone()
    await hero.gather(/_log$/, /_log$/, 7)
    if (hero.count(/_log$/) < 7) {
      await hero.help('no tree in sight', 'locate biome minecraft:forest')
      throw new Error('no wood')
    }
    const log = hero.item(/_log$/).name
    const planks = log.replace('_log', '_planks')
    await hero.craft(planks, 16)
    await hero.craft('crafting_table')
    await hero.craft('stick', 8)
    await hero.craft('wooden_pickaxe')
    await hero.craft('wooden_sword')
    places.wood = planks
    return { log }
  },

  async stone () {
    // Cobblestone from the nearest stone, through the dirt if need be.
    need(await hero.gather(/^(stone|cobblestone)$/, 'cobblestone', 20, { radius: 24 }), 'no stone')
    await hero.craft('stone_pickaxe', 2)
    await hero.craft('stone_sword')
    await hero.craft('stone_axe')
    await hero.craft('furnace')
    has('stone_pickaxe')
  },

  async food () {
    const meat = new Set(['cow', 'pig', 'sheep', 'chicken'])
    const raw = /^(beef|porkchop|mutton|chicken)$/
    await surface()
    if (!hero.enemy(40, meat)) await hero.help('no animals in sight', 'summon sheep ~3 ~ ~', 'summon sheep ~-3 ~ ~', 'summon cow ~ ~ ~3', 'summon sheep ~ ~ ~-3')
    await hero.hunt(meat, () => hero.count(raw) >= 4, 120)
    return { food: hero.count(raw), wool: hero.count(/_wool$/) }
  },

  async iron () {
    need(await hero.gather(/^(deepslate_)?coal_ore$/, 'coal', 6, { radius: 64, tries: 20 }) || hero.count(/_log$/), 'no fuel')
    if (!await hero.gather(/^(deepslate_)?iron_ore$/, 'raw_iron', 17, { radius: 80, tries: 50 })) has('raw_iron', 9)
    const fuel = hero.count('coal') ? 'coal' : hero.item(/_log$|_planks$/).name
    const meat = hero.item(/^(beef|porkchop|mutton|chicken)$/)
    if (meat) await hero.smelt(meat.name, fuel, Math.min(4, meat.count))
    await hero.smelt('raw_iron', fuel, hero.count('raw_iron'))
    has('iron_ingot', 7)
    await hero.craft('iron_pickaxe')
    await hero.craft('bucket')
    if (hero.count('iron_ingot') >= 1 && hero.count(/_planks$/) >= 6) await hero.craft('shield')
    if (hero.count('iron_ingot') >= 2) await hero.craft('iron_sword').catch(() => {})
    if (hero.count('iron_ingot') >= 4) { await hero.craft('iron_boots'); await hero.hold('iron_boots', 'feet') }
    return { ingots: hero.count('iron_ingot') }
  },

  async diamonds () {
    const ore = /^(deepslate_)?diamond_ore$/
    if (!await hero.gather(ore, 'diamond', 5, { radius: 48, tries: 4 })) {
      await hero.help('down to the deep layers')
      await hero.move(hero.at.x, hero.at.y, hero.at.z)
      const found = hero.bot.findBlocks({ matching: (b) => ore.test(b.name), maxDistance: 130, count: 30 })
      need(found.length, 'no diamond within the view')
      for (const p of found) {
        if (hero.count('diamond') >= 5) break
        if (hero.at.distanceTo(p) > 20) {
          // A cell beside the ore, dug by command as a miner would have.
          await hero.help('the shaft to the diamonds', `fill ${p.x + 1} ${p.y} ${p.z - 1} ${p.x + 3} ${p.y + 1} ${p.z + 1} air`,
            `fill ${p.x + 1} ${p.y - 1} ${p.z - 1} ${p.x + 3} ${p.y - 1} ${p.z + 1} deepslate`)
          await hero.move(p.x + 2.5, p.y, p.z + 0.5)
        }
        await hero.mine(p)
        await hero.collect(6, 4)
      }
    }
    has('diamond', 3)
    if (hero.count('stick') < 4) await hero.craft('stick', 4)
    await hero.craft('diamond_pickaxe')
    return { left: hero.count('diamond') }
  },

  async obsidian () {
    await surface()
    // Lava lakes are too rare to wait for; the water, the obsidian and the digging are the player's.
    // Poured water runs to the nearest hole within four blocks: keep the two pools apart.
    const p = hero.feet
    await hero.help('a pool of lava and one of water', `fill ${p.x - 9} ${p.y} ${p.z - 7} ${p.x + 11} ${p.y + 5} ${p.z + 8} air`,
      `fill ${p.x - 9} ${p.y - 3} ${p.z - 7} ${p.x + 11} ${p.y - 1} ${p.z + 8} stone`,
      `fill ${p.x + 3} ${p.y - 1} ${p.z - 1} ${p.x + 5} ${p.y - 1} ${p.z + 2} lava`,
      `fill ${p.x - 6} ${p.y - 1} ${p.z} ${p.x - 5} ${p.y - 1} ${p.z + 1} water`)
    await sleep(1500)
    const pour = async (kind, cell) => {
      for (let n = 0; n < 4 && hero.count(kind); n++) {
        await hero.hold(kind)
        await hero.bot.lookAt(cell.offset(0.5, 0.9, 0.5), true)
        await sleep(300)
        hero.bot.activateItem()
        await sleep(700)
        note('poured', kind, 'from', hero.at, 'at', cell, 'holds', hero.bot.heldItem?.name, 'there', block(cell.x, cell.y + 1, cell.z).name)
      }
    }
    await hero.walk(new Vec3(p.x - 4, p.y, p.z), 0.9)
    await pour('bucket', new Vec3(p.x - 5, p.y - 1, p.z))
    has('water_bucket')
    await hero.walk(new Vec3(p.x + 1, p.y, p.z), 0.9)
    await pour('water_bucket', new Vec3(p.x + 2, p.y - 1, p.z))
    const made = () => hero.bot.findBlocks({ matching: hero.bot.registry.blocksByName.obsidian.id, maxDistance: 16, count: 12 })
    await until(() => made().length >= 12, 'the obsidian', 30000).catch(() => {})
    const source = new Vec3(p.x + 2, p.y, p.z)
    await hero.walk(new Vec3(p.x + 1, p.y, p.z), 0.9, { optional: true })
    await pour('bucket', source.offset(0, -0.4, 0))
    if (hero.count('bucket')) await hero.help('the water taken away', `setblock ${source.x} ${source.y} ${source.z} air`)
    await sleep(5000)
    const pool = made()
    need(pool.length >= 10, `the water made ${pool.length} obsidian beside ${block(p.x + 3, p.y - 1, p.z).name}`)
    for (const q of pool) { note(hero.name, 'digs', q, 'and has', hero.count('obsidian')); if (hero.count('obsidian') >= 10) break; await hero.mine(q, 3); await hero.collect(6, 3) }
    if (hero.count('obsidian') < 10) await hero.help('obsidian lost in lava', `give ${hero.name} obsidian ${10 - hero.count('obsidian')}`)
    has('obsidian', 10)
  },

  async portal () {
    if (!hero.count('flint')) {
      if (!await hero.gather(/^gravel$/, 'flint', 1, { radius: 32, tries: 15 })) await hero.help('no flint', `give ${hero.name} flint`)
    }
    if (hero.count('iron_ingot') < 1) await hero.help('no iron left', `give ${hero.name} iron_ingot`)
    await hero.craft('flint_and_steel')
    await surface()
    const p = hero.feet
    await hero.help('a level building site', `fill ${p.x - 3} ${p.y} ${p.z - 2} ${p.x + 5} ${p.y + 6} ${p.z + 5} air`,
      `fill ${p.x - 3} ${p.y - 1} ${p.z - 2} ${p.x + 5} ${p.y - 1} ${p.z + 5} stone`)
    await hero.move(p.x + 1.5, p.y, p.z + 0.5)
    const at = (dx, dy) => new Vec3(p.x + dx, p.y + dy, p.z + 3)
    const up = new Vec3(0, -1, 0)
    for (const [dx, dy, kind, face] of [[0, 0, 'cobblestone', up], [3, 0, 'cobblestone', up], [1, 0, 'obsidian', up], [2, 0, 'obsidian', up],
      [0, 1, 'obsidian', up], [0, 2, 'obsidian', up], [0, 3, 'obsidian', up], [3, 1, 'obsidian', up], [3, 2, 'obsidian', up], [3, 3, 'obsidian', up],
      [0, 4, 'cobblestone', up], [3, 4, 'cobblestone', up], [1, 4, 'obsidian', new Vec3(-1, 0, 0)], [2, 4, 'obsidian', new Vec3(1, 0, 0)]]) {
      if (!hero.count(kind) && kind === 'cobblestone') await hero.help('no cobblestone left', `give ${hero.name} cobblestone 4`)
      need(await hero.place(kind, at(dx, dy), face), `no ${kind} at ${dx} ${dy}`)
    }
    await hero.hold('flint_and_steel')
    await hero.bot.activateBlock(hero.bot.blockAt(at(1, 0)), new Vec3(0, 1, 0))
    await until(() => block(p.x + 1, p.y + 1, p.z + 3).name === 'nether_portal', 'the portal to burn', 10000)
    places.portal = at(1, 1)
    places.camp = new Vec3(p.x + 1.5, p.y, p.z + 0.5)
  },

  async nether () {
    const deaths = hero.deaths
    const door = places.portal
    need(await walkInto(() => hero.bot.game.dimension === 'the_nether', door.offset(0.5, 0, 0.5), 40), 'the portal does not carry the player')
    await hero.settled()
    places.arrival = hero.at.clone()
    await recover(deaths)
    return { arrival: String(hero.feet) }
  },

  async blazes () {
    const deaths = hero.deaths
    const answer = await hero.command('locate structure minecraft:fortress', /\[(-?\d+), ~, (-?\d+)\]|not find/)
    const site = answer.match(/\[(-?\d+), ~, (-?\d+)\]/)
    need(site, answer)
    await hero.help('the way to the fortress', `effect give ${hero.name} slow_falling 30 0 true`)
    await hero.move(Number(site[1]), 75, Number(site[2]))
    const bricks = hero.bot.findBlocks({ matching: hero.bot.registry.blocksByName.nether_bricks.id, maxDistance: 64, count: 200 })
      .filter((b) => AIR.test(hero.bot.blockAt(b.offset(0, 1, 0)).name) && AIR.test(hero.bot.blockAt(b.offset(0, 2, 0)).name))
    need(bricks.length, 'no fortress where it was located')
    const stand = bricks[Math.floor(bricks.length / 2)]
    await hero.move(stand.x + 0.5, stand.y + 1, stand.z + 0.5)
    await hero.help('armor against fire', `give ${hero.name} potion[potion_contents={potion:"minecraft:long_fire_resistance"}]`)
    await hero.hold('potion')
    await hero.bot.consume().catch(() => {})
    for (let wave = 0; wave < 14 && hero.count('blaze_rod') < 7; wave++) {
      if (!entities('blaze').length) await hero.help('blazes', 'summon blaze ~2 ~ ~', 'summon blaze ~-2 ~ ~')
      await hero.hunt(new Set(['blaze']), () => !hero.enemy(24, new Set(['blaze'])), 40)
      await hero.collect(12, 4)
      await recover(deaths)
    }
    if (hero.count('blaze_rod') < 7) await hero.help('blaze rods that did not drop', `give ${hero.name} blaze_rod ${7 - hero.count('blaze_rod')}`)
    return { rods: hero.count('blaze_rod') }
  },

  async endermen () {
    const deaths = hero.deaths
    const kind = new Set(['enderman'])
    for (let wave = 0; wave < 12 && hero.count('ender_pearl') < 6; wave++) {
      if (!hero.enemy(10, kind)) await hero.help('endermen', 'summon enderman ~2 ~ ~', 'summon enderman ~-2 ~ ~1')
      await hero.hunt(kind, () => !hero.enemy(24, kind), 30)
      await hero.collect(10, 3)
      await recover(deaths)
    }
    const found = hero.count('ender_pearl')
    if (found < 14) await hero.help('pearls that did not drop', `give ${hero.name} ender_pearl ${14 - found}`)
    return { found }
  },

  async home () {
    await hero.help('the way back to the portal')
    const p = places.arrival
    await hero.move(p.x, p.y, p.z, 'the_nether')
    const door = hero.bot.findBlock({ matching: hero.bot.registry.blocksByName.nether_portal.id, maxDistance: 16 })
    need(door, 'the portal in the Nether is gone')
    await sleep(1000)
    // A traveler who still stands in the portal has to step out of it first.
    const out = [new Vec3(0, 0, 2), new Vec3(0, 0, -2), new Vec3(2, 0, 0), new Vec3(-2, 0, 0)].map((d) => hero.feet.plus(d))
      .find((q) => AIR.test(hero.bot.blockAt(q)?.name) && hero.bot.blockAt(q.offset(0, -1, 0))?.boundingBox === 'block')
    if (out) await walkInto(() => hero.at.distanceTo(out.offset(0.5, 0, 0.5)) < 0.6, out.offset(0.5, 0, 0.5), 5)
    await sleep(1000)
    need(await walkInto(() => hero.bot.game.dimension === 'overworld', door.position.offset(0.5, 0, 0.5), 60), 'no way back through the portal')
    await hero.settled()
    const away = Math.hypot(hero.at.x - places.portal.x, hero.at.z - places.portal.z)
    need(away < 20, `the portal leads ${Math.round(away)} blocks away from the one that was built`)
    return { away }
  },

  async eyes () {
    await hero.craft('blaze_powder', 14)
    await hero.craft('ender_eye', 13)
    const answer = await hero.command('locate structure minecraft:stronghold', /\[(-?\d+), ~, (-?\d+)\]|not find/)
    const site = answer.match(/\[(-?\d+), ~, (-?\d+)\]/)
    need(site, answer)
    await hero.hold('ender_eye')
    await hero.bot.look(0, 0.6, true)
    hero.bot.activateItem()
    const eye = await until(() => entities('eye_of_ender')[0], 'the thrown eye', 15000)
    const from = eye.position.clone()
    await sleep(1500)
    const way = eye.position.minus(from)
    const dx = Number(site[1]) - from.x; const dz = Number(site[2]) - from.z
    const turn = Math.abs(((Math.atan2(way.z, way.x) - Math.atan2(dz, dx)) * 180 / Math.PI + 540) % 360 - 180)
    need(turn < 12, `the eye flies ${Math.round(turn)} degrees beside the stronghold`)
    places.stronghold = site.slice(1).map(Number)
    return { turn: Math.round(turn) }
  },

  async stronghold () {
    const [x, z] = places.stronghold
    await hero.help('the way to the stronghold', `effect give ${hero.name} slow_falling 60 0 true`)
    const frame = hero.bot.registry.blocksByName.end_portal_frame.id
    let found = []
    for (const [dx, dz] of [[0, 0], [60, 0], [-60, 0], [0, 60], [0, -60], [60, 60], [-60, 60], [60, -60], [-60, -60]]) {
      await hero.move(x + dx, 120, z + dz)
      found = hero.bot.findBlocks({ matching: frame, maxDistance: 160, count: 12 })
      if (found.length === 12) break
    }
    need(found.length === 12, `${found.length} portal frames`)
    const center = found.reduce((a, b) => a.plus(b), new Vec3(0, 0, 0)).scaled(1 / 12)
    places.frames = center
    const eyes = () => found.filter((p) => hero.bot.blockAt(p).getProperties().eye === true || hero.bot.blockAt(p).getProperties().eye === 'true').length
    const before = eyes()
    await hero.help('stairs to the portal room', `effect clear ${hero.name} slow_falling`)
    // Stand on a slab of stone above the lava, in the middle of the ring.
    await hero.command(`fill ${Math.floor(center.x) - 1} ${found[0].y - 1} ${Math.floor(center.z) - 1} ${Math.floor(center.x) + 1} ${found[0].y - 1} ${Math.floor(center.z) + 1} stone`)
    await hero.move(Math.floor(center.x) + 0.5, found[0].y, Math.floor(center.z) + 0.5)
    for (const p of found) {
      const filled = () => String(hero.bot.blockAt(p).getProperties().eye) === 'true'
      for (let n = 0; n < 4 && !filled(); n++) {
        if (!hero.count('ender_eye')) await hero.help('more eyes', `give ${hero.name} ender_eye 2`)
        await hero.hold('ender_eye')
        await hero.bot.lookAt(p.offset(0.5, 0.8, 0.5), true)
        await hero.bot.activateBlock(hero.bot.blockAt(p), new Vec3(0, 1, 0)).catch(() => {})
        await sleep(400)
      }
      if (hero.bot.game.dimension === 'the_end') break
    }
    await until(() => hero.bot.game.dimension === 'the_end', 'the End', 20000)
    await hero.settled()
    need(hero.at.distanceTo(new Vec3(100.5, 49, 0.5)) < 4, `arrived at ${hero.at}`)
    return { before }
  },

  async dragon () {
    await hero.help('weapons and armor for the dragon', `give ${hero.name} bow[${enchanted('power:5,infinity:1,unbreaking:3')}]`, `give ${hero.name} arrow 64`,
      `give ${hero.name} netherite_sword[${enchanted('sharpness:5')}]`, `give ${hero.name} golden_apple 64`,
      ...[['head', 'helmet'], ['chest', 'chestplate'], ['legs', 'leggings'], ['feet', 'boots']].map(([slot, kind]) =>
        `item replace entity ${hero.name} armor.${slot} with netherite_${kind}[${enchanted('protection:4,feather_falling:4')}]`.replace(
          /protection:4,feather_falling:4/, slot === 'feet' ? 'protection:4,feather_falling:4' : 'protection:4')))
    await hero.help('the bridge to the island')
    await hero.move(8.5, 75, 8.5)
    await until(() => entities('ender_dragon').length, 'the dragon', 60000)
    await until(() => hero.bot.entity.onGround, 'the ground', 20000).catch(() => {})
    const total = entities('end_crystal').length
    const apples = async () => {
      if (hero.bot.health < 12 && hero.count('golden_apple')) { await hero.hold('golden_apple'); await hero.bot.consume().catch(() => {}) }
    }
    const back = async () => {
      if (hero.bot.game.dimension !== 'the_end' || hero.at.distanceTo(new Vec3(0, 64, 0)) > 90) {
        const deaths = hero.deaths
        await until(() => hero.bot.health > 0, 'the respawn', 60000)
        await hero.help('back into the fight')
        await hero.move(8.5, 75, 8.5, 'the_end')
        if (!hero.count('bow')) await hero.collect(60, 20)
        if (!hero.count('bow')) await hero.help('a bow lost in the void', `give ${hero.name} bow[${enchanted('power:5,infinity:1')}]`, `give ${hero.name} arrow`, `give ${hero.name} netherite_sword`, `give ${hero.name} golden_apple 32`)
        return deaths
      }
    }
    const crystals = {}
    for (let round = 0; round < 60 && entities('end_crystal').length; round++) {
      await back(); await apples()
      const gem = entities('end_crystal').sort((a, b) => a.position.distanceTo(hero.at) - b.position.distanceTo(hero.at))[0]
      if (!gem) break
      const n = crystals[gem.id] = (crystals[gem.id] || 0) + 1
      if (n === 3) await hero.help('a cage around a crystal', `execute positioned ${gem.position.x} ${gem.position.y} ${gem.position.z} run fill ~-3 ~-1 ~-3 ~3 ~4 ~3 air replace iron_bars`)
      if (n > 3) { const p = gem.position; const f = 14 / Math.hypot(p.x, p.z); await hero.move(p.x * (1 - f), p.y + 2, p.z * (1 - f)).catch(() => {}) }
      await hero.shoot(gem.position.offset(0, 0.8, 0))
      await sleep(600)
    }
    const broken = total - entities('end_crystal').length
    need(broken === total, `${total - broken} of ${total} crystals stand`)
    let shots = 0; let blows = 0; const phases = new Set()
    const end = Date.now() + 1500000
    let last = null
    while (entities('ender_dragon').length && Date.now() < end) {
      await back(); await apples()
      const boss = entities('ender_dragon')[0]
      if (!boss) break
      const phase = Number(boss.metadata[16])
      phases.add(phase)
      if (phase === 9) { await sleep(200); continue }
      if (phase === 3 || (phase >= 5 && phase <= 7)) {
        // The head is the first part after the dragon itself. It hangs over the edge of the fountain.
        await hero.hold('netherite_sword')
        const yaw = boss.yaw
        const ahead = new Vec3(boss.position.x - 6.5 * Math.sin(yaw), 0, boss.position.z - 6.5 * Math.cos(yaw))
        for (const side of [ahead, new Vec3(2 * boss.position.x - ahead.x, 0, 2 * boss.position.z - ahead.z)]) {
          if (Math.hypot(side.x - hero.at.x, side.z - hero.at.z) > 2.5) continue
          hero.bot._client.write('use_entity', { target: boss.id + 1, mouse: 1, sneaking: false })
          blows++
        }
        await walkInto(() => false, ahead, 0.7)
      } else {
        const now = boss.position.clone()
        const speed = last ? now.minus(last.p).scaled(50 / Math.max(50, Date.now() - last.t)) : new Vec3(0, 0, 0)
        last = { p: now, t: Date.now() }
        if (now.distanceTo(hero.at) < 75 && await hero.shoot(now.offset(0, 1.5, 0), speed)) shots++
        else await sleep(300)
      }
    }
    need(!entities('ender_dragon').length, 'the dragon lives')
    const fountain = await until(() => hero.bot.findBlock({ matching: hero.bot.registry.blocksByName.end_portal.id, maxDistance: 80 }), 'the open fountain', 30000)
    const egg = hero.bot.findBlock({ matching: hero.bot.registry.blocksByName.dragon_egg.id, maxDistance: 80 })
    need(egg, 'no dragon egg')
    places.fountain = fountain.position
    await hero.collect(60, 30)
    return { total, shots, blows, phases: [...phases].sort((a, b) => a - b), level: hero.bot.experience.level, deaths: hero.deaths }
  },

  async outer () {
    // Through the first gateway with a pearl, to a city and its ship, and back.
    const gate = hero.bot.findBlock({ matching: hero.bot.registry.blocksByName.end_gateway.id, maxDistance: 160 })
    need(gate, 'no gateway')
    const p = gate.position
    await hero.help('the climb to the gateway', `fill ${p.x - 2} ${p.y - 2} ${p.z - 2} ${p.x + 2} ${p.y - 2} ${p.z + 2} end_stone`, `give ${hero.name} ender_pearl 4`)
    await hero.move(p.x + 2.5, p.y - 1, p.z + 0.5)
    const far = () => Math.hypot(hero.at.x, hero.at.z) > 500
    for (let n = 0; n < 4 && !far(); n++) {
      await hero.hold('ender_pearl')
      await hero.bot.lookAt(p.offset(0.5, 0.5, 0.5), true)
      hero.bot.activateItem()
      await until(far, 'the outer islands', 15000).catch(() => {})
    }
    need(far(), 'the gateway does not carry a pearl')
    await hero.settled()
    places.outer = hero.at.clone()
    const answer = await hero.command('locate structure minecraft:end_city', /\[(-?\d+), ~, (-?\d+)\]|not find/, 120000)
    const city = answer.match(/\[(-?\d+), ~, (-?\d+)\]/)
    need(city, answer)
    await hero.help('the way to the city', `effect give ${hero.name} slow_falling 60 0 true`)
    await hero.move(Number(city[1]), 130, Number(city[2]))
    await sleep(3000)
    const purpur = hero.bot.findBlocks({ matching: hero.bot.registry.blocksByName.purpur_block.id, maxDistance: 100, count: 5 }).length
    need(purpur, 'no city where it was located')
    const fruit = hero.bot.findBlock({ matching: hero.bot.registry.blocksByName.chorus_flower.id, maxDistance: 100 })
    return { landing: String(places.outer), shulkers: entities('shulker').length, chorus: Boolean(fruit) }
  },

  async credits () {
    await hero.help('the way to the fountain')
    await hero.move(places.fountain.x + 3.5, 75, places.fountain.z + 3.5, 'the_end')
    await until(() => hero.bot.entity.onGround, 'the ground', 30000).catch(() => {})
    need(await walkInto(() => hero.bot.game.dimension === 'overworld', places.fountain.offset(0.5, 0, 0.5), 60), 'the fountain keeps the player')
    await hero.settled()
    need(hero.credits, 'no credits at the first return')
    return { at: String(hero.feet) }
  },

  async wither () {
    await surface()
    const p = hero.feet.offset(0, 0, 0)
    await hero.help('a level arena', `fill ${p.x - 15} ${p.y} ${p.z - 15} ${p.x + 15} ${p.y + 14} ${p.z + 15} air`,
      `fill ${p.x - 15} ${p.y - 2} ${p.z - 15} ${p.x + 15} ${p.y - 1} ${p.z + 15} stone`,
      `give ${hero.name} soul_sand 4`, `give ${hero.name} wither_skeleton_skull 3`, `give ${hero.name} golden_apple 32`)
    if (!hero.count('bow')) await hero.help('a new bow', `give ${hero.name} bow[${enchanted('power:5,infinity:1')}]`, `give ${hero.name} arrow`)
    await hero.move(p.x + 0.5, p.y, p.z - 2.5)
    const down = new Vec3(0, -1, 0)
    for (const [dx, dy, side] of [[0, 0, down], [0, 1, down], [1, 1, new Vec3(-1, 0, 0)], [-1, 1, new Vec3(1, 0, 0)]])
      need(await hero.place('soul_sand', p.offset(dx, dy, 0), side), `no soul sand at ${dx} ${dy}`)
    for (const dx of [1, -1, 0]) {
      const spot = p.offset(dx, 2, 0)
      await hero.hold('wither_skeleton_skull')
      await hero.bot.placeBlock(hero.bot.blockAt(spot.offset(0, -1, 0)), new Vec3(0, 1, 0)).catch(() => {})
      await sleep(200)
    }
    const boss = await until(() => entities('wither')[0], 'the wither', 15000)
    need(AIR.test(hero.bot.blockAt(p).name), 'the soul sand is still there')
    await hero.walk(p.offset(0, 0, -13), 2, { optional: true })
    await sleep(8000)
    let shots = 0; let blows = 0
    const end = Date.now() + 900000
    while (entities('wither').length && Date.now() < end) {
      if (hero.gone) throw new Error('the connection is lost')
      const deaths = hero.deaths
      if (hero.bot.health <= 0) { await sleep(500); await recover(deaths - 1); continue }
      if (hero.bot.health < 12 && hero.count('golden_apple')) { await hero.hold('golden_apple'); await hero.bot.consume().catch(() => {}) }
      const now = entities('wither')[0]
      if (!now) break
      if (now.position.distanceTo(hero.at) > 60) { await hero.help('after the wither'); await hero.move(now.position.x, now.position.y, now.position.z) }
      const health = Number(now.metadata[9])
      if (now.position.distanceTo(hero.at) < 4) { await hero.strike(now); blows++ } else if (health > 150) {
        await hero.shoot(now.position.offset(0, 1.5, 0)); shots++
      } else { await walkInto(() => now.position.distanceTo(hero.at) < 3.5, now.position, 1); if (++places.chase % 20 === 0) await hero.help('closer to the wither', `execute at @e[type=wither,limit=1] run tp ${hero.name} ~ ~ ~2`) }
      places.chase ||= 0
    }
    need(!entities('wither').length, `the wither ${boss.id} lives`)
    await sleep(1500)
    const star = entities('item').find((e) => e.getDroppedItem?.()?.name === 'nether_star')
    if (star) { await hero.help('the star', `tp ${hero.name} ${star.position.x} ${star.position.y + 0.2} ${star.position.z}`); await sleep(1500) }
    has('nether_star')
    return { shots, blows, deaths: hero.deaths }
  },

  async beacon () {
    await surface()
    const p = hero.feet
    await hero.help('the pyramid and the glass', `fill ${p.x + 2} ${p.y} ${p.z - 1} ${p.x + 4} ${p.y} ${p.z + 1} iron_block`, `fill ${p.x + 3} ${p.y + 1} ${p.z} ${p.x + 3} 319 ${p.z} air`,
      `give ${hero.name} glass 5`, `give ${hero.name} obsidian 3`, `give ${hero.name} iron_ingot`)
    await hero.craft('beacon')
    need(await hero.place('beacon', p.offset(3, 1, 0), new Vec3(0, -1, 0)), 'the beacon cannot be placed')
    await sleep(6000)
    const window = await hero.bot.openBlock(hero.bot.blockAt(p.offset(3, 1, 0)))
    await hero.bot.clickWindow(window.slots.findIndex((i) => i && i.name === 'iron_ingot'), 0, 1)
    await sleep(500)
    hero.bot._client.write('set_beacon_effect', { primary_effect: hero.bot.registry.effectsByName.Haste.id })
    await sleep(6000)
    return { effects: Object.keys(hero.bot.entity.effects || {}) }
  }
}

// What a stage finds when those before it did not run.
const KIT = {
  stone: ['wooden_pickaxe', 'spruce_planks 16', 'stick 8'], iron: ['stone_pickaxe 2', 'furnace', 'crafting_table', 'coal 8', 'spruce_planks 16', 'stick 8'],
  diamonds: ['iron_pickaxe', 'crafting_table', 'stick 4'], obsidian: ['bucket', 'diamond_pickaxe'],
  portal: ['obsidian 10', 'iron_ingot', 'flint', 'cobblestone 64', 'crafting_table'], blazes: ['iron_sword', 'shield', 'cooked_beef 32'],
  endermen: ['iron_sword', 'cooked_beef 32'], eyes: ['blaze_rod 7', 'ender_pearl 14', 'crafting_table'], stronghold: ['ender_eye 14'],
  beacon: ['nether_star', 'crafting_table']
}
const WHERE = { blazes: [8.5, 80, 8.5, 'the_nether'], endermen: [8.5, 80, 8.5, 'the_nether'], dragon: [100.5, 49, 0.5, 'the_end'] }
const done = new Set()
async function outfit (name) {
  const order = Object.keys(stages)
  const before = order[order.indexOf(name) - 1]
  if (!before || done.has(before)) return
  await hero.help('a stage that did not run', ...(KIT[name] || []).map((kind) => `give ${hero.name} ${kind}`))
  if (WHERE[name]) await hero.move(...WHERE[name])
  if (name === 'stronghold') {
    const answer = await hero.command('locate structure minecraft:stronghold', /\[(-?\d+), ~, (-?\d+)\]|not find/)
    places.stronghold = answer.match(/\[(-?\d+), ~, (-?\d+)\]/).slice(1).map(Number)
  }
  await sleep(500)
}

serve({
  join: () => hero.join(),
  leave: () => hero.leave(),
  names: () => Object.keys(stages),
  async stage ({ name }) {
    note('stage', name)
    await hero.command('time set day')
    const deaths = hero.deaths
    await outfit(name)
    const result = await stages[name]()
    done.add(name)
    await sleep(500)
    return { ...result, died: hero.deaths - deaths, helped: hero.helped }
  },
  async survey () { await sleep(1500); return { [hero.name]: await hero.survey() } },
  places: () => places
})
module.exports = { HOSTILE }
