'use strict'
// SPDX-License-Identifier: AGPL-3.0-only
// What a scripted player can do: walk, dig, build, craft, smelt and fight. Everything waits for
// what the server answers. When a player cannot find a way, `help` moves it with a command and counts it.
const mineflayer = require('mineflayer')
const { Vec3 } = require('vec3')

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms))
const note = (...words) => process.stdout.write(words.join(' ') + '\n')
const HOSTILE = new Set(['zombie', 'skeleton', 'spider', 'cave_spider', 'creeper', 'husk', 'stray', 'bogged', 'drowned',
  'zombie_villager', 'witch', 'slime', 'magma_cube', 'blaze', 'wither_skeleton', 'hoglin', 'piglin_brute', 'silverfish',
  'endermite', 'shulker', 'phantom', 'pillager', 'vindicator'])

async function until (test, what, timeout = 30000, every = 50) {
  const end = Date.now() + timeout
  for (;;) {
    const value = await test()
    if (value) return value
    if (Date.now() > end) throw new Error(`waited ${timeout / 1000} s for ${what}`)
    await sleep(every)
  }
}

// A seeded generator, so that a run can be repeated as far as the timing allows.
function dice (seed) {
  let s = seed >>> 0
  const next = () => {
    s = (s + 0x6D2B79F5) >>> 0
    let t = s
    t = Math.imul(t ^ (t >>> 15), t | 1)
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61)
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296
  }
  return { next, below: (n) => Math.floor(next() * n), of: (list) => list[Math.floor(next() * list.length)] }
}

class Player {
  constructor (start, name) {
    Object.assign(this, { start, name, helped: {}, deaths: 0, kicks: [], bot: null, messages: [] })
  }

  async join () {
    const bot = this.bot = mineflayer.createBot({
      host: this.start.host, port: this.start.port, username: this.name, version: this.start.version, auth: 'offline',
      hideErrors: true, viewDistance: this.start.view || 6, checkTimeoutInterval: 300000, physicsEnabled: true
    })
    this.gone = false
    bot.on('error', (e) => { this.failure = e; note(this.name, 'error', e.stack || e) })
    bot.on('kicked', (reason) => { this.kicks.push(JSON.stringify(reason)); note(this.name, 'kicked', JSON.stringify(reason)) })
    bot.on('end', () => { this.gone = true })
    bot.on('messagestr', (text) => {
      this.messages.push(text)
      if (this.messages.length > 400) this.messages.splice(0, 200)
    })
    // Breaking takes ticks. A player who counts seconds on a slow server lets go too early.
    const clock = []
    bot._client.on('update_time', () => { clock.push([Date.now(), Number(bot.time.age)]); if (clock.length > 12) clock.shift() })
    this.pace = () => {
      if (clock.length < 3) return 1.5
      const ticks = clock.at(-1)[1] - clock[0][1]
      return Math.min(20, Math.max(1, (clock.at(-1)[0] - clock[0][0]) / 50 / Math.max(1, ticks)))
    }
    bot.once('inject_allowed', () => {
      const time = bot.digTime
      // The client library knows no tool speed for blocks that ask for a better pickaxe, such as obsidian.
      const plain = (block) => {
        const speed = { wooden: 2, stone: 4, iron: 6, diamond: 8, netherite: 9, golden: 12 }[/^(\w+)_pickaxe$/.exec(bot.heldItem?.name)?.[1]]
        return speed && /^incorrect_for/.test(block.material) ? Math.min(time(block), Math.ceil(block.hardness * 30 / speed) * 50) : time(block)
      }
      bot.digTime = (block) => plain(block) * this.pace() * 1.1 + 100
    })
    bot.on('death', () => { this.deaths++; this.graveyard = bot.entity.position.clone(); this.grave = bot.game.dimension })
    bot._client.on('game_state_change', (packet) => {
      // The credits end when the player closes them.
      if (packet.reason === 4 || packet.reason === 'win_game') { this.credits = true; setTimeout(() => bot.respawn(), 500) }
    })
    await until(() => {
      if (this.gone) throw new Error(`${this.name} was refused: ${this.kicks.at(-1) || this.failure}`)
      return bot.entity && bot.entity.position && bot.health !== undefined
    }, `${this.name} to enter`, 240000)
    await this.settled()
  }

  async settled () {
    await until(() => this.bot.entity && this.bot.blockAt(this.bot.entity.position), 'the columns around a player', 240000)
    await sleep(300)
  }

  async leave () {
    if (!this.bot || this.gone) return
    this.bot.quit()
    await until(() => this.gone, `${this.name} to leave`, 30000).catch(() => this.bot.end())
  }

  get at () { return this.bot.entity.position }
  get feet () { return this.at.floored() }
  count (name) { return this.bot.inventory.items().filter((i) => i.name === name || (name instanceof RegExp && name.test(i.name))).reduce((n, i) => n + i.count, 0) }
  item (name) { return this.bot.inventory.items().find((i) => i.name === name || (name instanceof RegExp && name.test(i.name))) }
  id (name) { return this.bot.registry.itemsByName[name].id }

  // Commands. An answer is the first chat line from now on that matches.
  async command (line, answer, timeout = 240000) {
    const from = this.messages.length = 0
    this.bot.chat('/' + line)
    if (!answer) return sleep(150)
    return until(() => this.messages.slice(from).find((m) => answer.test(m)), `an answer to /${line}`, timeout)
      .catch((e) => { throw new Error(`${e.message}; the last of ${this.messages.length} lines: ${JSON.stringify(this.messages.slice(-3))}`) })
  }

  async help (why, ...lines) {
    this.helped[why] = (this.helped[why] || 0) + 1
    for (const line of lines) {
      if (!line.startsWith('give ')) { await this.command(line); continue }
      for (let n = 0; n < 5; n++) {
        const said = await this.command(line, /^(Gave|Player inventory|Unknown|No |Expected|Incorrect|Invalid)/, 120000).catch(String)
        if (/^Gave /.test(said)) break
        note(this.name, 'asked', line, 'and heard', said)
        await sleep(500)
      }
      await sleep(150)
    }
  }

  async move (x, y, z, dimension) {
    const before = this.bot.game.dimension
    const target = (dimension || before).replace('minecraft:', '')
    await this.command(`execute in minecraft:${target} run tp ${this.name} ${x} ${y} ${z}`)
    await until(() => this.bot.game.dimension.replace('minecraft:', '') === target &&
      Math.hypot(this.at.x - x, this.at.z - z) < 24, `${this.name} to arrive in ${target}`, 600000)
    await this.settled()
  }

  // Finding a way: steps of one block, up one, down three, and through diggable blocks for their price.
  open (block) { return block && (block.boundingBox === 'empty' || /_door$|_gate$/.test(block.name)) && !/lava|fire|cactus|web|berry|portal|powder/.test(block.name) }

  route (goal, range, dig, limit) {
    const bot = this.bot
    const key = (p) => `${p.x},${p.y},${p.z}`
    const start = this.feet
    const cost = (p) => {
      const b = bot.blockAt(p, false)
      if (!b) return Infinity
      if (this.open(b)) return 0
      if (!dig || !b.diggable || b.hardness < 0 || b.hardness > 5 || /lava|water|chest|spawner|portal|log|table|furnace/.test(b.name)) return Infinity
      for (const [x, y, z] of [[1, 0, 0], [-1, 0, 0], [0, 0, 1], [0, 0, -1], [0, 1, 0]]) {
        const near = bot.blockAt(p.offset(x, y, z), false)
        if (!near || /lava|water/.test(near.name)) return Infinity
      }
      return 2 + 2 * b.hardness
    }
    const floor = (p) => {
      const b = bot.blockAt(p.offset(0, -1, 0), false)
      return b && (b.boundingBox === 'block' || b.name === 'water') && !/magma|campfire|cactus/.test(b.name)
    }
    const guess = (p) => Math.abs(p.x - goal.x) + Math.abs(p.z - goal.z) + Math.abs(p.y - goal.y)
    const seen = new Map([[key(start), { g: 0, from: null, p: start }]])
    const heap = [[guess(start), start]]
    const push = (f, p) => {
      let i = heap.push([f, p]) - 1
      while (i) { const u = (i - 1) >> 1; if (heap[u][0] <= heap[i][0]) break; [heap[u], heap[i]] = [heap[i], heap[u]]; i = u }
    }
    const pop = () => {
      const top = heap[0]; const last = heap.pop()
      if (heap.length) {
        heap[0] = last
        for (let i = 0; ;) {
          let m = i
          for (const c of [2 * i + 1, 2 * i + 2]) if (c < heap.length && heap[c][0] < heap[m][0]) m = c
          if (m === i) break
          ;[heap[m], heap[i]] = [heap[i], heap[m]]; i = m
        }
      }
      return top[1]
    }
    const done = new Set()
    for (let n = 0; heap.length && n < limit; n++) {
      const p = pop(); const k = key(p)
      if (done.has(k)) continue
      done.add(k)
      if (p.distanceTo(goal) <= range) {
        const way = []
        for (let s = seen.get(k); s.from; s = seen.get(s.from)) way.unshift(s.p)
        return way
      }
      const here = seen.get(k).g
      const reach = (q, price) => {
        if (price === Infinity) return
        const old = seen.get(key(q))
        if (!old || here + price < old.g) { seen.set(key(q), { g: here + price, from: k, p: q }); push(here + price + guess(q), q) }
      }
      for (const [dx, dz] of [[1, 0], [-1, 0], [0, 1], [0, -1]]) {
        const q = p.offset(dx, 0, dz)
        const level = cost(q) + cost(q.offset(0, 1, 0))
        if (floor(q)) reach(q, 1 + level)
        else {
          for (let down = 1; down <= 3; down++) {
            const d = q.offset(0, -down, 0)
            if (cost(d) === Infinity) break
            if (floor(d)) { let sum = level + 1 + down; for (let y = 0; y < down; y++) sum += cost(q.offset(0, -y - 1, 0)); reach(d, sum); break }
          }
        }
        // A stair down through solid ground.
        const under = q.offset(0, -1, 0)
        if (dig && floor(q) && floor(under)) reach(under, 2 + level + cost(under))
        const up = q.offset(0, 1, 0)
        if (floor(up)) reach(up, 2 + cost(up) + cost(up.offset(0, 1, 0)) + cost(p.offset(0, 2, 0)))
      }
    }
    return null
  }

  async walk (goal, range = 1.5, options = {}) {
    goal = new Vec3(Math.floor(goal.x), Math.floor(goal.y), Math.floor(goal.z))
    for (let n = 0; n < (options.tries || 3); n++) {
      if (this.feet.distanceTo(goal) <= range) return true
      const way = this.route(goal, range, options.dig, options.limit || 20000)
      if (!way) break
      if (await this.follow(way)) return true
    }
    if (options.optional) return false
    note(this.name, 'finds no way from', this.feet, 'to', goal)
    await this.help('no way on foot')
    // The nearest place beside the goal where a player fits.
    for (let r = 1; r < 6; r++) {
      for (let dx = -r; dx <= r; dx++) {
        for (let dz = -r; dz <= r; dz++) {
          for (let dy = -2; dy <= 2; dy++) {
            const p = goal.offset(dx, dy, dz)
            const below = this.bot.blockAt(p.offset(0, -1, 0))
            if (p.distanceTo(goal) <= Math.max(range, 3) && this.open(this.bot.blockAt(p)) && this.open(this.bot.blockAt(p.offset(0, 1, 0))) &&
                below && below.boundingBox === 'block') {
              await this.move(p.x + 0.5, p.y, p.z + 0.5)
              return true
            }
          }
        }
      }
    }
    await this.help('a place dug by command', `fill ${goal.x + 1} ${goal.y} ${goal.z} ${goal.x + 2} ${goal.y + 1} ${goal.z} air`,
      `setblock ${goal.x + 1} ${goal.y - 1} ${goal.z} stone keep`)
    await this.move(goal.x + 1.5, goal.y, goal.z + 0.5)
    return true
  }

  async follow (way) {
    const bot = this.bot
    try {
      for (const p of way) {
        const up = p.y > this.feet.y
        const blocks = [p.offset(0, 1, 0), p]
        if (up) blocks.unshift(this.feet.offset(0, 2, 0))
        for (let y = Math.floor(this.at.y) - p.y; y > 0; y--) blocks.unshift(p.offset(0, y + 1, 0))
        for (const q of blocks) {
          const b = bot.blockAt(q)
          if (b && !this.open(b) && b.boundingBox === 'block') { bot.clearControlStates(); if (!await this.dig(q)) return false }
        }
        const target = p.offset(0.5, 0, 0.5)
        const end = Date.now() + 6000
        for (;;) {
          if (this.gone) throw new Error(`${this.name} lost the connection`)
          const dx = target.x - this.at.x; const dz = target.z - this.at.z
          if (Math.hypot(dx, dz) < 0.35 && Math.abs(this.at.y - p.y) < 1.1 && (bot.entity.onGround || bot.entity.isInWater)) break
          if (Date.now() > end || bot.health <= 0) return false
          bot.look(Math.atan2(-dx, -dz), 0, true)
          bot.setControlState('forward', Math.hypot(dx, dz) > 0.15)
          bot.setControlState('jump', (p.y > this.at.y + 0.3 && Math.hypot(dx, dz) < 1.6) || (bot.entity.isInWater && this.at.y <= p.y + 0.3))
          await sleep(25)
        }
      }
      return true
    } finally { bot.clearControlStates() }
  }

  async hold (name, where = 'hand') {
    const item = typeof name === 'string' || name instanceof RegExp ? this.item(name) : name
    if (!item) throw new Error(`${this.name} has no ${name}`)
    // A click that the server never answers would hold the player forever.
    for (let n = 0; n < 3; n++) {
      const good = await Promise.race([this.bot.equip(item, where).then(() => true, () => false), sleep(6000).then(() => null)])
      if (good) return item
      if (good === null) note(this.name, 'got no answer when taking', item.name, 'into', where, 'from slot', item.slot)
    }
    throw new Error(`${this.name} cannot take ${item.name} into ${where}`)
  }

  async tool (block) {
    const kind = /log|planks|wood|table|chest|pumpkin|melon|ladder|fence|door/.test(block.name) ? 'axe'
      : /dirt|grass_block|sand|gravel|clay|snow|mud|soul|podzol|mycelium|path/.test(block.name) ? 'shovel' : 'pickaxe'
    for (const metal of ['netherite', 'diamond', 'iron', 'stone', 'wooden']) {
      const item = this.item(`${metal}_${kind}`)
      if (item) { if (this.bot.heldItem?.name !== item.name) await this.hold(item); return }
    }
    if (this.bot.heldItem && /pickaxe|_axe|shovel|sword/.test(this.bot.heldItem.name) && kind !== 'pickaxe') {
      const free = this.bot.inventory.items().find((i) => !/pickaxe|_axe|shovel|sword|bow/.test(i.name))
      if (free) await this.hold(free)
    }
  }

  // True when the server took the block away.
  async dig (p) {
    const gone = () => { const b = this.bot.blockAt(p); return !b || b.boundingBox === 'empty' }
    for (let n = 0; n < 3; n++) {
      const block = this.bot.blockAt(p)
      if (gone()) return true
      if (!block.diggable) return false
      await this.tool(block)
      await this.bot.lookAt(p.offset(0.5, 0.5, 0.5), true)
      // The packets alone: the world of this player changes only when the server says so.
      const sent = Date.now(); const time = this.bot.digTime(block)
      const send = (status) => this.bot._client.write('block_dig', { status, location: p, face: 1, sequence: this.sequence = (this.sequence || 0) + 1 })
      if (time > 20000) note(this.name, 'needs', time, 'ms for', block.name, 'at', p, 'with', this.bot.heldItem?.name, 'from', this.at,
        this.bot.entity.isInWater ? 'in water' : '', this.bot.entity.onGround ? '' : 'falling', 'in', this.bot.blockAt(this.feet)?.name)
      send(0)
      while (Date.now() < sent + time && !gone()) { this.bot.swingArm(); await sleep(Math.min(250, Math.max(10, sent + time - Date.now()))) }
      if (gone()) return true
      send(2)
      if (await until(gone, 'a broken block', 4000).catch(() => false)) return true
      note(this.name, 'did not break', block.name, 'at', p, 'in', time, 'ms with', this.bot.heldItem?.name, 'pace', this.pace().toFixed(2),
        'from', this.bot.entity.position, this.bot.entity.onGround ? 'standing' : 'falling')
    }
    return false
  }

  async mine (p, range = 3.5) {
    if (this.at.offset(0, 1.6, 0).distanceTo(p.offset(0.5, 0.5, 0.5)) > 4.3) await this.walk(p, range, { dig: true })
    return this.dig(p)
  }

  async collect (radius = 8, seconds = 6) {
    const end = Date.now() + seconds * 1000
    const skip = new Set()
    while (Date.now() < end) {
      const drop = this.bot.nearestEntity((e) => e.name === 'item' && !skip.has(e.id) && e.position.distanceTo(this.at) < radius)
      if (!drop) { if (!skip.size) await sleep(300); if (!this.bot.nearestEntity((e) => e.name === 'item' && !skip.has(e.id) && e.position.distanceTo(this.at) < radius)) return; continue }
      const way = this.route(drop.position.floored(), 1, true, 3000)
      if (!way || !await this.follow(way)) skip.add(drop.id)
      else { await sleep(250); if (this.bot.entities[drop.id]) skip.add(drop.id) }
    }
  }

  async gather (test, wanted, amount, options = {}) {
    for (let n = 0; this.count(wanted) < amount; n++) {
      if (n > (options.tries || 60)) return false
      await this.eat()
      const found = this.bot.findBlocks({ matching: (b) => test.test(b.name), maxDistance: options.radius || 64, count: 24 })
        .filter((p) => !(options.skip ||= new Set()).has(String(p)))
      if (!found.length) return false
      const near = this.at
      found.sort((a, b) => a.distanceTo(near) + 2 * Math.abs(a.y - near.y) - b.distanceTo(near) - 2 * Math.abs(b.y - near.y))
      options.skip.add(String(found[0]))
      note(this.name, 'at', this.feet, 'goes for', found[0], this.bot.blockAt(found[0]).name, 'and has', this.count(wanted))
      if (await this.mine(found[0])) { options.skip.delete(String(found[0])); await this.collect(6, 4) }
    }
    return true
  }

  // Puts the held or named item against a neighbor of an empty cell.
  async place (name, p, face) {
    for (let n = 0; n < 3; n++) {
      await this.hold(name)
      const sides = face ? [face] : [new Vec3(0, -1, 0), new Vec3(1, 0, 0), new Vec3(-1, 0, 0), new Vec3(0, 0, 1), new Vec3(0, 0, -1), new Vec3(0, 1, 0)]
      for (const side of sides) {
        const support = this.bot.blockAt(p.plus(side))
        if (!support || support.boundingBox !== 'block') continue
        const before = this.bot.blockAt(p).stateId
        try { await this.bot.placeBlock(support, side.scaled(-1)) } catch (e) { /* read the block below */ }
        await sleep(100)
        if (this.bot.blockAt(p).stateId !== before) return true
      }
      await sleep(300)
    }
    return false
  }

  spot (radius = 3) {
    const base = this.feet
    for (let r = 1; r <= radius; r++) {
      for (let dx = -r; dx <= r; dx++) {
        for (let dz = -r; dz <= r; dz++) {
          if (Math.max(Math.abs(dx), Math.abs(dz)) !== r) continue
          for (const dy of [0, 1, -1]) {
            const p = base.offset(dx, dy, dz)
            const b = this.bot.blockAt(p); const below = this.bot.blockAt(p.offset(0, -1, 0))
            if (b && b.name === 'air' && below && below.boundingBox === 'block' && !/table|furnace|chest/.test(below.name)) return p
          }
        }
      }
    }
    return null
  }

  async station (name) {
    let found = this.bot.findBlock({ matching: this.bot.registry.blocksByName[name].id, maxDistance: 5 })
    if (!found) {
      if (!this.item(name)) {
        const log = this.item(/_log$/)
        if (name === 'crafting_table' && this.count(/_planks$/) < 4 && log) await this.craft(log.name.replace('_log', '_planks'), 4)
        await this.craft(name)
      }
      let p = this.spot()
      if (!p) { p = this.feet.offset(1, 1, 0); await this.dig(p) }
      if (!await this.place(name, p)) {
        const below = this.bot.blockAt(p.offset(0, -1, 0))
        note(this.name, 'cannot place', name, 'at', p, 'on', below.name, 'holding', this.bot.heldItem?.name, 'from', this.at, 'bodies',
          Object.values(this.bot.entities).filter((e) => e !== this.bot.entity && e.position.distanceTo(p) < 2).map((e) => e.name).join(' '))
        await this.help(`a place for the ${name}`, `setblock ${p.x} ${p.y} ${p.z} ${name}`)
        await until(() => this.bot.blockAt(p).name === name, `${name} at ${p}`, 20000)
      }
      found = this.bot.blockAt(p)
    }
    return found
  }

  async craft (name, amount = 1) {
    const goal = this.count(name) + amount
    for (let n = 0; n < 6 && this.count(name) < goal; n++) {
      let table = null
      let recipe = this.bot.recipesFor(this.id(name), null, 1, null)[0]
      if (!recipe) { table = await this.station('crafting_table'); recipe = this.bot.recipesFor(this.id(name), null, 1, table)[0] }
      if (!recipe && await this.whittle(name)) continue
      if (!recipe) throw new Error(`${this.name} lacks the materials of ${name}: ${this.bag()}`)
      const times = Math.ceil((goal - this.count(name)) / recipe.result.count)
      try { await this.bot.craft(recipe, times, table) } catch (e) { note(this.name, 'craft', name, e.message); await sleep(500) }
      await sleep(300)
    }
    if (this.count(name) < goal) throw new Error(`${this.name} could not craft ${name}: ${this.bag()}`)
  }

  // Planks and sticks from the logs at hand, for whatever lacks them.
  async whittle (name) {
    if (/_planks$|^stick$/.test(name)) return false
    const log = this.item(/_log$/)
    if (log && this.count(/_planks$/) < 6) await this.craft(log.name.replace('_log', '_planks'), 4)
    else if (this.count('stick') < 2 && this.count(/_planks$/) >= 2) await this.craft('stick', 4)
    else return false
    return true
  }

  // A click can get lost while this player still slides to a stop.
  async again (act, times = 3) {
    for (let n = 1; ; n++) {
      try { return await act() } catch (e) { if (n === times) throw e; note(this.name, e.message); await sleep(500) }
    }
  }

  async smelt (input, fuel, amount) {
    const block = await this.station('furnace')
    const furnace = await this.again(() => this.bot.openFurnace(block))
    const output = []
    await furnace.putFuel(this.id(fuel), null, Math.min(this.count(fuel), Math.ceil(amount / (/coal/.test(fuel) ? 8 : 1.5))))
    await furnace.putInput(this.id(input), null, amount)
    const end = Date.now() + amount * 20000 + 60000
    while (Date.now() < end && furnace.inputItem()) await sleep(500)
    await sleep(500)
    if (furnace.outputItem()) output.push((await furnace.takeOutput())?.count)
    furnace.close()
    await sleep(300)
    return output
  }

  bag () { return this.bot.inventory.items().map((i) => `${i.count} ${i.name}`).join(', ') }

  async eat () {
    if (this.bot.food > 16) return
    const food = this.item(/^(cooked_|bread|apple|golden_|baked_|porkchop|beef|mutton|chicken|rotten_flesh|sweet_berries)/)
    if (!food) return
    try { await this.hold(food); await this.bot.consume() } catch (e) { /* interrupted */ }
  }

  enemy (range = 4, names = HOSTILE) {
    return this.bot.nearestEntity((e) => names.has(e.name) && e.position.distanceTo(this.at) < range)
  }

  async strike (enemy) {
    const sword = this.item(/sword$/) || this.item(/_axe$/)
    if (sword && this.bot.heldItem?.name !== sword.name) await this.hold(sword)
    await this.bot.lookAt(enemy.position.offset(0, (enemy.height || 1.8) * 0.7, 0), true)
    this.bot.attack(enemy)
    await sleep(640)
  }

  // Fights one kind until the test holds. Creatures that keep away are followed.
  async hunt (names, test, seconds) {
    const end = Date.now() + seconds * 1000
    while (!await test()) {
      if (Date.now() > end || this.gone) return false
      if (this.bot.health <= 0) { await sleep(500); continue }
      await this.eat()
      const prey = this.enemy(40, names)
      if (!prey) { await this.collect(8, 2); await sleep(200); continue }
      if (prey.position.distanceTo(this.at) < 3.6) await this.strike(prey)
      else {
        const way = this.route(prey.position.floored(), 2, false, 4000)
        if (!way || !way.length || !await this.follow(way.slice(0, 4))) { await this.bot.lookAt(prey.position.offset(0, 1, 0), true); this.bot.setControlState('forward', true); await sleep(300); this.bot.clearControlStates() }
      }
    }
    return true
  }

  // Draws a bow for a second at a moving target; the aim counts with the fall of an arrow.
  async shoot (target, lead = new Vec3(0, 0, 0)) {
    await this.hold('bow')
    const from = this.at.offset(0, 1.52, 0)
    let to = target.clone()
    let pitch = 0
    for (let n = 0; n < 3; n++) {
      const flat = Math.hypot(to.x - from.x, to.z - from.z)
      let best = Infinity
      for (let a = -1.5; a < 1.5; a += 0.01) {
        let x = 0; let y = 0; let vx = 3 * Math.cos(a); let vy = 3 * Math.sin(a); let t = 0
        while (x < flat && t < 120) { x += vx; y += vy; vx *= 0.99; vy = vy * 0.99 - 0.05; t++ }
        if (x < flat) continue
        const miss = Math.abs(y - (x - flat) * vy / vx - (to.y - from.y)) + t * 0.01
        if (miss < best) { best = miss; pitch = a; this.flight = t }
      }
      if (best === Infinity) return false
      to = target.plus(lead.scaled(this.flight))
    }
    await this.bot.look(Math.atan2(-(to.x - from.x), -(to.z - from.z)), pitch, true)
    this.bot.activateItem()
    await sleep(1150)
    await this.bot.look(Math.atan2(-(to.x - from.x), -(to.z - from.z)), pitch, true)
    this.bot.deactivateItem()
    await sleep(100)
    return true
  }

  // What a player finds again after a restart.
  // What this player sees around, with the inventory as the server holds it.
  async survey () {
    const held = await this.command(`data get entity ${this.name} Inventory`, new RegExp(`^${this.name} has the following`))
    return { ...this.view(), inventory: held.replace(/^.*?data: /, '') }
  }

  view () {
    const bot = this.bot
    const near = {}
    const base = this.feet
    for (let x = -4; x <= 4; x++) {
      for (let y = -3; y <= 4; y++) {
        for (let z = -4; z <= 4; z++) {
          const p = base.offset(x, y, z); const b = bot.blockAt(p)
          if (b && !/water|lava|fire|air|grass|leaves|vine|kelp|snow$|redstone_ore/.test(b.name)) near[`${p.x} ${p.y} ${p.z}`] = b.name
        }
      }
    }
    return {
      dimension: bot.game.dimension.replace('minecraft:', ''), mode: bot.game.gameMode,
      position: [this.at.x, this.at.y, this.at.z].map((v) => Math.round(v * 100) / 100),
      level: bot.experience.level, points: bot.experience.points, food: bot.food, health: Math.round(bot.health), near
    }
  }
}

// Reads requests from the host and answers each with one line.
function serve (operations) {
  // A connection that ends while this process does not get to run is not the server's fault.
  let last = Date.now()
  setInterval(() => { if (Date.now() - last > 4000) note('the players stood still for', Date.now() - last, 'ms'); last = Date.now() }, 500).unref()
  let chain = Promise.resolve()
  let rest = ''
  const answer = (value) => process.stdout.write(JSON.stringify(value) + '\n')
  process.stdin.on('data', (data) => {
    rest += data
    const lines = rest.split('\n')
    rest = lines.pop()
    for (const line of lines.filter(Boolean)) {
      chain = chain.then(async () => {
        const request = JSON.parse(line)
        try { answer({ result: (await operations[request.op](request)) ?? null }) } catch (e) {
          note('failed', request.op, e.stack || e)
          answer({ error: String(e.message || e) })
        }
      })
    }
  })
  process.stdin.on('end', () => process.exit(0))
  process.on('unhandledRejection', (e) => note('unhandled', e && (e.stack || e)))
  process.on('uncaughtException', (e) => note('uncaught', e.stack || e))
}

module.exports = { Player, Vec3, sleep, note, until, dice, serve, HOSTILE }
