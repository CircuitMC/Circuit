'use strict'
// SPDX-License-Identifier: AGPL-3.0-only
// Two farmers on a flat world. They build machines that work alone, tend fields and herds, and count.
const { Player, Vec3, sleep, until, serve, note } = require('./play.cjs')

const start = JSON.parse(process.argv[2])
const [ann, ben] = start.names.map((name) => new Player(start, name))
const G = -60      // feet level of the flat ground
const DYES = ['white', 'red', 'blue', 'yellow', 'lime', 'black']

const box = (a, b, block) => `fill ${a.join(' ')} ${b.join(' ')} ${block}`
const set = (p, block) => `setblock ${p.join(' ')} ${block}`

// Six canes, each with its own observer and piston; water carries the pieces into a hopper and a chest.
function canes (x, z) {
  const lines = [box([x - 1, G, z - 3], [x + 9, G + 4, z + 2], 'air'), box([x - 1, G, z - 2], [x + 8, G, z + 2], 'stone'),
    box([x, G, z], [x + 5, G, z], 'dirt'), box([x, G, z + 1], [x + 7, G, z + 1], 'air'),
    set([x + 7, G - 1, z + 1], 'hopper[facing=east]'), set([x + 8, G - 1, z + 1], 'chest'), set([x + 8, G, z + 1], 'air'), set([x, G, z + 1], 'water'),
    box([x - 1, G + 1, z + 2], [x + 8, G + 3, z + 2], 'glass'), box([x - 1, G + 1, z], [x - 1, G + 3, z + 1], 'glass'), box([x + 6, G + 1, z], [x + 6, G + 3, z], 'glass'),
    box([x, G + 1, z - 2], [x + 5, G + 2, z - 2], 'stone'),
    box([x, G + 1, z - 1], [x + 5, G + 1, z - 1], 'stone'), box([x, G + 2, z - 1], [x + 5, G + 2, z - 1], 'piston[facing=south]'),
    box([x, G + 3, z - 1], [x + 5, G + 3, z - 1], 'observer[facing=south]'), box([x, G + 3, z - 2], [x + 5, G + 3, z - 2], 'redstone_wire'),
    box([x, G + 1, z], [x + 5, G + 1, z], 'sugar_cane')]
  return lines
}

// A hopper clock that lifts items around, and a sorter for sugar cane.
function belt (x, z) {
  return [box([x, G, z], [x + 6, G + 3, z + 2], 'air'), set([x, G, z], 'hopper[facing=east]'), set([x + 1, G, z], 'hopper[facing=south]'),
    set([x + 1, G, z + 1], 'hopper[facing=west]'), set([x, G, z + 1], 'hopper[facing=north]'),
    set([x + 2, G, z], 'comparator[facing=west]'), set([x + 3, G, z], 'redstone_wire'), set([x + 4, G, z], 'redstone_lamp'),
    `item replace block ${x} ${G} ${z} container.0 with sugar_cane 5`,
    set([x + 6, G + 1, z], 'dropper[facing=down]'), set([x + 6, G, z], 'hopper[facing=south]'), set([x + 6, G, z + 1], 'barrel')]
}

// An open cage: what it makes at night burns in the morning on a floor of hoppers.
function cage (x, z) {
  const lines = [box([x - 5, G, z - 5], [x + 5, G + 5, z + 5], 'air'), box([x - 5, G, z - 5], [x + 5, G + 2, z + 5], 'glass'), box([x - 4, G, z - 4], [x + 4, G + 2, z + 4], 'air')]
  for (let r = 4; r >= 1; r--) {
    lines.push(box([x - r, G - 1, z - r], [x + r, G - 1, z - r], 'hopper[facing=south]'), box([x - r, G - 1, z + r], [x + r, G - 1, z + r], 'hopper[facing=north]'),
      box([x - r, G - 1, z - r + 1], [x - r, G - 1, z + r - 1], 'hopper[facing=east]'), box([x + r, G - 1, z - r + 1], [x + r, G - 1, z + r - 1], 'hopper[facing=west]'))
  }
  lines.push(set([x, G - 1, z], 'chest'), set([x, G + 1, z], 'spawner{SpawnData:{entity:{id:"minecraft:zombie"}},SpawnPotentials:[],Delay:20}'))
  return lines
}

function field (x, z, crop) {
  return [box([x - 5, G, z - 5], [x + 5, G + 3, z + 5], 'air'), box([x - 5, G, z - 5], [x + 5, G, z + 5], 'oak_fence'), box([x - 4, G, z - 4], [x + 4, G, z + 4], 'air'),
    box([x - 4, G - 1, z - 4], [x + 4, G - 1, z + 4], 'farmland[moisture=7]'), set([x, G - 1, z], 'water'), set([x, G, z], 'lily_pad'),
    box([x - 4, G, z - 4], [x + 4, G, z + 4], `${crop} keep`)]
}

function pen (x, z, kinds) {
  return [box([x - 5, G, z - 5], [x + 5, G + 3, z + 5], 'air'), box([x - 5, G, z - 5], [x + 5, G, z + 5], 'oak_fence'), box([x - 4, G, z - 4], [x + 4, G, z + 4], 'air'),
    box([x - 4, G - 1, z - 4], [x + 4, G - 1, z + 4], 'grass_block'), box([x - 5, G + 1, z - 5], [x + 5, G + 1, z + 5], 'glass_pane'), box([x - 4, G + 1, z - 4], [x + 4, G + 1, z + 4], 'air'),
    ...kinds.flatMap((kind) => [`summon ${kind} ${x - 2}.5 ${G} ${z}.5`, `summon ${kind} ${x + 2}.5 ${G} ${z}.5`])]
}

// Six beds, a composter and two villagers: they farm, eat and multiply until the beds are taken.
function village (x, z) {
  const lines = [box([x - 7, G, z - 7], [x + 7, G + 3, z + 7], 'air'), box([x - 7, G, z - 7], [x + 7, G + 1, z + 7], 'glass'), box([x - 6, G, z - 6], [x + 6, G + 1, z + 6], 'air')]
  for (let n = 0; n < 6; n++) lines.push(set([x - 5 + 2 * n, G, z - 5], `${DYES[n]}_bed[facing=north,part=foot]`), set([x - 5 + 2 * n, G, z - 6], `${DYES[n]}_bed[facing=north,part=head]`))
  lines.push(box([x - 3, G - 1, z + 1], [x + 3, G - 1, z + 5], 'farmland[moisture=7]'), set([x, G - 1, z + 3], 'water'), box([x - 3, G, z + 1], [x + 3, G, z + 5], 'carrots keep'), set([x, G, z + 3], 'air'),
    set([x - 5, G, z], 'composter'), set([x + 5, G, z], 'bell'), `summon villager ${x}.5 ${G} ${z - 2}.5`, `summon villager ${x + 2}.5 ${G} ${z - 2}.5`)
  return lines
}

const places = { canes: [[20, 0], [20, 8], [20, 16]], belt: [40, 0], cage: [-20, 24], wheat: [0, 24], carrots: [14, 32], cattle: [0, 40], yard: [14, 46], village: [-22, 46] }
const HERDS = { cow: 'wheat', sheep: 'wheat', pig: 'carrot', chicken: 'wheat_seeds' }

async function order (player, lines) {
  player.messages.length = 0
  for (const line of lines) { player.bot.chat('/' + line); await sleep(60) }
  await sleep(500)
  const odd = player.messages.filter((m) => !/^(Changed|Successfully|Summoned|Replaced|No blocks were filled|Set the|Gave|Applied)/.test(m))
  if (odd.length) note(player.name, 'was told:', [...new Set(odd)].slice(0, 5).join(' | '))
}

async function chest (x, y, z) {
  const answer = await ann.command(`data get block ${x} ${y} ${z} Items`, /has the following block data|Found no elements/)
  const sum = {}
  for (const m of answer.matchAll(/count: (\d+)[^}]*?id: "minecraft:(\w+)"|id: "minecraft:(\w+)"[^}]*?count: (\d+)/g)) {
    const name = m[2] || m[3]; sum[name] = (sum[name] || 0) + Number(m[1] || m[4])
  }
  return sum
}

async function census () {
  const result = {}
  for (const kind of [...Object.keys(HERDS), 'zombie', 'villager', 'iron_golem', 'item', 'experience_orb']) {
    const answer = await ann.command(`execute if entity @e[type=${kind}]`, /Test (passed|failed)/)
    result[kind] = Number(/count: (\d+)/.exec(answer)?.[1] || (/passed/.test(answer) ? 1 : 0))
  }
  return result
}

serve({
  async join () { await ann.join(); await ben.join() },
  async leave () { await ann.leave(); await ben.leave() },
  async build () {
    await order(ann, ['gamerule randomTickSpeed 3', 'gamerule doMobSpawning false', `tp ${ann.name} 10 ${G} 12`, `tp ${ben.name} 8 ${G} 12`, 'difficulty normal', 'forceload add -32 -16 63 63'])
    for (const [x, z] of places.canes) await order(ann, canes(x, z))
    await order(ann, [...belt(...places.belt), ...cage(...places.cage), ...field(...places.wheat, 'wheat'), ...field(...places.carrots, 'carrots'),
      ...pen(...places.cattle, ['cow', 'sheep']), ...pen(...places.yard, ['pig', 'chicken']), ...village(...places.village)])
    for (const p of [ann, ben]) {
      await order(p, ['diamond_hoe', 'diamond_sword', 'shears', 'wheat 64', 'wheat 64', 'wheat_seeds 64', 'carrot 64', 'carrot 64', 'bread 64'].map((i) => `give ${p.name} ${i}`))
    }
    return census()
  },
  // One round of work: harvest and sow, feed the herds, slaughter down to a dozen, feed the villagers.
  async work () {
    const done = { harvested: 0, fed: 0, slaughtered: 0, shorn: 0 }
    for (const [name, crop, seed] of [['wheat', 'wheat', 'wheat_seeds'], ['carrots', 'carrots', 'carrot']]) {
      const [x, z] = places[name]
      await ben.move(x + 0.5, G + 1, z + 1.5)
      for (const p of ben.bot.findBlocks({ matching: (b) => b.name === crop && Number(b.getProperties().age) === 7, maxDistance: 7, count: 100 })) {
        if (p.distanceTo(ben.at) > 4) await ben.move(p.x + 0.5, G, p.z + 0.5)
        if (!await ben.dig(p)) continue
        done.harvested++
        if (ben.count(seed)) await ben.place(seed, p, new Vec3(0, -1, 0))
      }
      await ben.collect(8, 8)
    }
    for (const [x, z] of [places.cattle, places.yard]) {
      await ann.move(x + 0.5, G, z + 0.5)
      await sleep(500)
      for (const [kind, food] of Object.entries(HERDS)) {
        const herd = Object.values(ann.bot.entities).filter((e) => e.name === kind && e.position.distanceTo(ann.at) < 9)
        for (const e of herd.slice(0, 12)) {
          if (!ann.count(food)) await ann.command(`give ${ann.name} ${food} 64`)
          await ann.hold(food)
          if (e.position.distanceTo(ann.at) > 3) await ann.move(e.position.x, G, e.position.z)
          await ann.bot.lookAt(e.position, true)
          await ann.bot.activateEntity(e)
          done.fed++
          await sleep(120)
          if (kind === 'sheep' && ann.item('shears')) { await ann.hold('shears'); await ann.bot.activateEntity(e); done.shorn++ }
        }
        for (const e of herd.slice(12)) {
          for (let n = 0; n < 6 && ann.bot.entities[e.id]; n++) { if (e.position.distanceTo(ann.at) > 3) await ann.move(e.position.x, G, e.position.z); await ann.strike(e) }
          done.slaughtered++
        }
      }
      await ann.collect(8, 8)
    }
    const [x, z] = places.village
    await ben.move(x + 0.5, G, z - 1.5)
    const bread = ben.item('bread')
    if (bread) await ben.bot.toss(bread.type, null, Math.min(24, bread.count))
    else await ben.command(`give ${ben.name} bread 64`)
    await ann.move(10.5, G, 12.5)
    await ben.move(-10.5, G, 34.5)
    return done
  },
  async count () {
    const stock = {}
    for (const [n, [x, z]] of places.canes.entries()) stock[`canes ${n}`] = (await chest(x + 8, G - 1, z + 1)).sugar_cane || 0
    const [cx, cz] = places.cage
    stock.flesh = (await chest(cx, G - 1, cz)).rotten_flesh || 0
    const [bx, bz] = places.belt
    stock.belt = 0
    for (const [dx, dz] of [[0, 0], [1, 0], [1, 1], [0, 1]]) stock.belt += (await chest(bx + dx, G, bz + dz)).sugar_cane || 0
    return { census: await census(), stock }
  },
  async survey () { await sleep(1500); return { [ann.name]: await ann.survey(), [ben.name]: await ben.survey() } },
  async tidy () { for (const p of [ann, ben]) { await p.command(`effect give ${p.name} saturation 1 20`); await until(() => p.bot.health > 0, 'life') } }
})
