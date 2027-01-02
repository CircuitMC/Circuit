'use strict'
// SPDX-License-Identifier: AGPL-3.0-only
// Many players at once who do ordinary things in no sensible order, in three dimensions.
const { Player, Vec3, sleep, note, until, dice, serve } = require('./play.cjs')

const start = JSON.parse(process.argv[2])
const players = start.names.map((name) => new Player(start, name))
const luck = new Map(players.map((p, n) => [p, dice(start.seed + 7919 * n)]))
const tally = {}
const count = (what) => { tally[what] = (tally[what] || 0) + 1 }
const KIT = ['diamond_sword', 'diamond_pickaxe', 'iron_axe', 'iron_shovel', 'bow', 'arrow 64', 'bread 32', 'cobblestone 64', 'oak_planks 64',
  'torch 32', 'ender_pearl 16', 'bucket', 'water_bucket', 'oak_boat', 'bone_meal 32', 'flint_and_steel', 'egg 16', 'shield', 'chest 8',
  'redstone 32', 'lever 8', 'piston 8', 'tnt 4', 'minecart', 'rail 32', 'hopper 8', 'wheat 32', 'fishing_rod', 'snowball 16', 'white_bed',
  'crafting_table 2', 'furnace 2', 'elytra', 'firework_rocket 32', 'scaffolding 16', 'sand 32', 'lava_bucket', 'oak_sapling 8']
const CREATURES = ['cow', 'sheep', 'pig', 'chicken', 'zombie', 'skeleton', 'spider', 'creeper', 'enderman', 'villager', 'horse', 'wolf', 'cat',
  'iron_golem', 'slime', 'witch', 'bee', 'fox', 'rabbit', 'llama', 'breeze', 'bogged', 'armadillo', 'camel', 'sniffer', 'allay', 'axolotl']

const anywhere = (p, d, r) => p.feet.offset(d.below(2 * r + 1) - r, d.below(5) - 2, d.below(2 * r + 1) - r)
const held = async (p, d) => { const i = d.of(p.bot.inventory.items()); if (i) await p.hold(i); return i }
const face = [new Vec3(0, 1, 0), new Vec3(0, -1, 0), new Vec3(1, 0, 0), new Vec3(-1, 0, 0), new Vec3(0, 0, 1), new Vec3(0, 0, -1)]
const clicks = (p, d) => async (window) => {
  for (let n = 0; n < 6; n++) {
    const mode = d.of([0, 0, 0, 1, 1, 2, 4, 6])
    await p.bot.clickWindow(d.below(window.slots.length), mode === 2 ? d.below(9) : d.below(2), mode).catch(() => {})
  }
  p.bot.closeWindow(window)
}

const acts = {
  async walk (p, d) {
    p.bot.look(d.next() * 6.28 - 3.14, 0, true)
    p.bot.setControlState('forward', true); p.bot.setControlState('sprint', d.below(2) === 0); p.bot.setControlState('jump', d.below(2) === 0)
    await sleep(500 + d.below(2500)); p.bot.clearControlStates()
  },
  async route (p, d) { await p.walk(anywhere(p, d, 8), 2, { optional: true, tries: 1, limit: 1500 }) },
  async dig (p, d) { const b = p.bot.blockAt(anywhere(p, d, 3)); if (b && b.name !== 'air' && b.diggable && p.bot.digTime(b) < 4000) await p.bot.dig(b, true) },
  async place (p, d) { const i = await held(p, d); const b = p.bot.blockAt(anywhere(p, d, 3)); if (i && b && b.name !== 'air') await p.bot.placeBlock(b, d.of(face)).catch(() => {}) },
  async use (p, d) { await held(p, d); await p.bot.look(d.next() * 6.28, d.next() * 3 - 1.5, true); p.bot.activateItem(d.below(4) === 0); await sleep(d.below(1500)); p.bot.deactivateItem() },
  async useOn (p, d) { await held(p, d); const b = p.bot.blockAt(anywhere(p, d, 3)); if (b && b.name !== 'air') await p.bot.activateBlock(b, d.of(face)) },
  async hit (p, d) { const e = d.of(Object.values(p.bot.entities).filter((e) => e !== p.bot.entity && e.position.distanceTo(p.at) < 5)); if (e) { await p.bot.lookAt(e.position); p.bot.attack(e) } },
  async touch (p, d) { await held(p, d); const e = d.of(Object.values(p.bot.entities).filter((e) => e !== p.bot.entity && e.position.distanceTo(p.at) < 5)); if (e) { await p.bot.lookAt(e.position); p.bot.activateEntity(e) } },
  async shoot (p, d) { const e = d.of(Object.values(p.bot.entities).filter((e) => e !== p.bot.entity && e.position.distanceTo(p.at) < 30)); if (e && p.item('bow') && p.item('arrow')) await p.shoot(e.position) },
  async eat (p) { const i = p.item('bread'); if (i && p.bot.food < 20) { await p.hold(i); await p.bot.consume() } },
  async inventory (p, d) { await clicks(p, d)(p.bot.inventory) },
  async open (p, d) {
    const b = p.bot.findBlock({ matching: (b) => /chest|furnace|table|hopper|barrel|dispenser/.test(b.name), maxDistance: 4 })
    if (b) await clicks(p, d)(await p.bot.openBlock(b))
  },
  async toss (p, d) { const i = d.of(p.bot.inventory.items()); if (i) await p.bot.tossStack(i) },
  async dismount (p) { if (p.bot.vehicle) p.bot.dismount() },
  async glide (p, d) {
    const wings = p.item('elytra')
    if (wings) await p.hold(wings, 'torso')
    if (p.bot.game.dimension === 'the_nether') return
    await p.command(`tp ${p.name} ~ ~40 ~`)
    await p.bot.look(d.next() * 6.28, 0.1, true)
    await p.bot.elytraFly().catch(() => {})
    if (p.item('firework_rocket')) { await p.hold('firework_rocket'); p.bot.activateItem() }
    await sleep(4000)
  },
  async sneak (p, d) { p.bot.setControlState('sneak', true); await sleep(d.below(800)); p.bot.setControlState('sneak', false) },
  async chat (p, d) { p.bot.chat(d.of(['hello', 'who has iron?', 'over here!', 'ü 漢 🐉', 'x'.repeat(200)])) },
  async respawn (p) { if (p.bot.health <= 0) p.bot.respawn() }
}
// What only the host of a game would do.
const orders = {
  kit: (p, d) => `give ${p.name} ${d.of(KIT)}`,
  creature: (p, d) => `summon ${d.of(CREATURES)} ~${d.below(9) - 4} ~1 ~${d.below(9) - 4}`,
  away: (p, d) => `execute in ${d.of(['overworld', 'overworld', 'the_nether', 'the_end'])} run tp ${p.name} ${d.below(500) - 250} ${80 + d.below(30)} ${d.below(500) - 250}`,
  together: (p, d) => `tp ${p.name} ${d.of(players).name}`,
  effect: (p, d) => `effect give ${p.name} ${d.of(['speed', 'regeneration', 'slow_falling', 'levitation', 'poison', 'invisibility', 'fire_resistance', 'infested', 'wind_charged'])} ${1 + d.below(20)}`,
  weather: (p, d) => `weather ${d.of(['clear', 'rain', 'thunder'])}`,
  time: (p, d) => `time add ${d.below(6000)}`,
  mode: (p, d) => `gamemode ${d.of(['survival', 'survival', 'survival', 'creative', 'adventure', 'spectator'])} ${p.name}`,
  boom: () => 'summon tnt ~5 ~ ~5 {fuse:30}',
  clear: (p) => `kill @e[type=!player,distance=40..]`,
  heal: (p) => `effect give ${p.name} instant_health 1 2`
}

async function live (p, end) {
  const d = luck.get(p)
  while (Date.now() < end && !p.gone) {
    const list = Object.keys(acts)
    const order = d.below(7) === 0
    const name = order ? d.of(Object.keys(orders)) : d.of(list)
    let timer
    try {
      await Promise.race([order ? p.command(orders[name](p, d)) : acts[name](p, d),
        new Promise((resolve, reject) => { timer = setTimeout(() => reject(new Error('slow')), 12000) })])
      count(name)
    } catch (e) { count(`${name}: ${String(e.message).replace(/\d+/g, '#').slice(0, 50)}`) } finally { clearTimeout(timer) }
    if (p.bot.health <= 0) { await sleep(400); p.bot.respawn() }
    await sleep(50 + d.below(250))
  }
  p.bot.clearControlStates?.()
}

serve({
  async join ({ every = 300 }) {
    await Promise.all(players.map(async (p, n) => { await sleep(n * every); await p.join() }))
    return players.length
  },
  async leave () { await Promise.all(players.map((p) => p.leave())) },
  // A player who was refused or lost the connection comes back; the host judges the reasons.
  async play ({ seconds, churn = false }) {
    const end = Date.now() + seconds * 1000
    const before = { ...tally }
    const kicks = []
    await Promise.all(players.map(async (p, n) => {
      const d = luck.get(p)
      while (Date.now() < end) {
        const part = churn ? Math.min(end, Date.now() + 20000 + d.below(60000)) : end
        await live(p, part)
        if (p.gone) { kicks.push(`${p.name}: ${p.kicks.at(-1) || p.failure || 'the connection ended'}`); await sleep(1000); await p.join() } else if (churn && Date.now() < end) { await p.leave(); await sleep(500 + d.below(4000)); await p.join(); count('return') }
      }
    }))
    return { did: Object.fromEntries(Object.entries(tally).map(([k, v]) => [k, v - (before[k] || 0)]).filter(([, v]) => v)), kicks, deaths: players.reduce((n, p) => n + p.deaths, 0) }
  },
  // Everybody on solid ground, in survival, alive and awake, so that a restart changes nothing.
  async rest () {
    for (const [n, p] of players.entries()) {
      if (p.bot.health <= 0) { p.bot.respawn(); await until(() => p.bot.health > 0, 'a respawn', 60000) }
      p.bot.clearControlStates()
      if (p.bot.currentWindow) p.bot.closeWindow(p.bot.currentWindow)
      await p.command(`gamemode creative ${p.name}`)
      await p.command(`effect clear ${p.name}`)
      const at = p.bot.game.dimension.replace('minecraft:', ''); const x = 8 * n
      await p.command(`execute in ${at} run fill ${x - 2} 200 -2 ${x + 2} 203 2 air`)
      await p.command(`execute in ${at} run fill ${x - 2} 199 -2 ${x + 2} 199 2 stone`)
      for (let n = 0; n < 3; n++) {
        await p.move(x + 0.5, 200, 0.5)
        if (await until(() => p.bot.entity.onGround && Math.abs(p.at.y - 200) < 0.1, 'solid ground', 10000).catch(() => false)) break
      }
    }
  },
  async survey () {
    await sleep(2000)
    const seen = {}
    for (const p of players) seen[p.name] = await p.survey()
    return seen
  },
  async order ({ lines }) { for (const line of lines) await players[0].command(line) },
  // Every player has a line of its own, and a place along it for every second.
  async fly ({ places, lane }) {
    const begin = Date.now()
    for (const [second, x] of places.entries()) {
      for (const [n, p] of players.entries()) p.bot.chat(`/execute in overworld run tp @s ${x} 130 ${n * lane}`)
      await sleep(Math.max(0, begin + (second + 1) * 1000 - Date.now()))
    }
    return Date.now() - begin
  },
  // How many of these places are loaded.
  async loaded ({ places }) {
    let found = 0
    for (const [x, z] of places) found += /passed/.test(await players[0].command(`execute in overworld if loaded ${x} 64 ${z}`, /^Test (passed|failed)/))
    return found
  },
  async ask ({ line, answer }) { return players[0].command(line, new RegExp(answer)) }
})
note('ready')
