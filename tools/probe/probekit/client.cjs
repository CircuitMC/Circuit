'use strict'
// SPDX-License-Identifier: AGPL-3.0-only
// A scripted protocol client for one server. It decides nothing by itself: every
// version dependent value arrives in the start record or in a request.
//   argv: <start record, JSON {host, port, version, name, record, quiet, loaded}>
//   stdin: one JSON request per line; stdout: one JSON reply per request
//   record: JSON lines [n, kind, packet, params]; kind is rx, tx or status
const fs = require('node:fs')
const mc = require('minecraft-protocol')

const start = JSON.parse(process.argv[2])
const out = fs.openSync(start.record, 'w')
const quiet = new Set(start.quiet)
let n = 0
const epoch = process.hrtime.bigint()
const offset = start.timed ? Date.now() - start.origin : 0
let entity = null
let place = null
let respawn = false
let joined = false
let settling = 0

const plain = (key, value) => {
  if (typeof value === 'bigint') return String(value)
  if (value && value.type === 'Buffer' && Array.isArray(value.data)) return 'hex:' + Buffer.from(value.data).toString('hex')
  return value
}
const stamp = () => start.timed ? offset + Number((process.hrtime.bigint() - epoch) / 1000000n) : ++n
const write = (kind, packet, params) => fs.writeSync(out, JSON.stringify([stamp(), kind, packet, params], plain) + '\n')
const reply = (record) => process.stdout.write(JSON.stringify(record, plain) + '\n')

const client = mc.createClient({
  host: start.host, port: start.port, username: start.name, version: start.version,
  auth: 'offline', hideErrors: true, checkTimeoutInterval: 900000,
  ...(start.heartbeat ? { keepAlive: false } : {})
})

// Hold login start for replacement timing, or the final configuration acknowledgement
// while admission policy changes. Only the latter switches encoder before release.
let release
if (start.hold || start.selection || start.pack || start.deferSelection || start.transfer) {
  const send = client.write.bind(client)
  client.write = (packet, params) => {
    if (start.transfer && packet === 'set_protocol') {
      const handshake = { ...params, nextState: 3 }
      write('tx', packet, handshake)
      return send(packet, handshake)
    }
    if ((start.selection || start.deferSelection) && ['select_known_packs', 'known_packs'].includes(packet)) {
      if (start.deferSelection) return write('status', 'waiting', packet)
      write('tx', 'select_known_packs', start.selection)
      return client.writeRaw(Buffer.from(start.selection, 'hex'))
    }
    if (start.pack && packet.includes('resource_pack')) return
    if (packet !== start.hold) return send(packet, params)
    release = packet === 'login_start' ? () => send(packet, params) : () => client.writeRaw(Buffer.from([start.finish]))
    write('status', 'held', packet)
    reply({ ok: 'held' })
  }
}

client.on('packet', (params, meta) => {
  const play = meta.state === 'play'
  if (play && meta.name === 'position') {
    client.write('teleport_confirm', { teleportId: params.teleportId })
    place = { x: params.x, y: params.y, z: params.z }
  }
  if (play && meta.name === 'login') entity = params.entityId
  if (play && meta.name === 'chunk_batch_finished') client.write('chunk_batch_received', { chunksPerTick: 20 })
  if (play && meta.name === 'update_health' && params.health <= 0 && respawn) {
    setTimeout(() => client.write('client_command', { actionId: 'perform_respawn' }), 50)
  }
  if (play && meta.name === 'tab_complete' && params.transactionId === settling) {
    reply({ ok: 'settle' })
    return
  }
  if (!quiet.has(meta.name)) write('rx', (play ? '' : meta.state + ':') + meta.name, params)
  if (start.pack && meta.name.includes('resource_pack') && !/remove|pop/.test(meta.name)) {
    for (const packet of start.pack) {
      write('tx', 'resource_pack', packet)
      client.writeRaw(Buffer.from(packet, 'hex'))
    }
  }
  if (start.heartbeat && meta.name === 'keep_alive') {
    const { delay, mode } = start.heartbeat
    if (mode === 'missing') return
    const answer = () => {
      const fields = mode === 'wrong' ? { [Object.keys(params)[0]]: 0n } : params
      write('tx', 'keep_alive', fields)
      client.write('keep_alive', fields)
    }
    setTimeout(() => {
      answer()
      if (mode === 'duplicate') answer()
    }, delay)
  }
})
client.on('login', () => {
  if (joined) return
  joined = true
  setTimeout(() => {
    if (start.loaded) client.write('player_loaded', {})
    reply({ ok: 'joined', entity })
  }, 400)
})
client.on('error', (error) => write('status', 'error', String((error && error.stack) || error)))
client.on('end', (reason) => {
  write('status', 'end', String(reason))
  reply({ ok: 'end', reason: String(reason) })
  setTimeout(() => process.exit(0), 50)
})
process.on('uncaughtException', (error) => write('status', 'uncaught', String(error.stack)))

require('node:readline').createInterface({ input: process.stdin }).on('line', (line) => {
  const request = JSON.parse(line)
  try {
    if (request.op === 'send') {
      write('tx', request.packet, request.params)
      client.write(request.packet, request.params)
    } else if (request.op === 'many') { // [packet, params] each; the record keeps their number alone
      write('tx', 'many', request.packets.length)
      for (const [packet, params] of request.packets) client.write(packet, params)
    } else if (request.op === 'batch') { // nothing that arrives is answered in between
      for (const [packet, params] of request.packets) {
        write('tx', packet, params)
        client.write(packet, params)
      }
    } else if (request.op === 'release' && release) {
      write('tx', start.hold, {})
      release()
      release = undefined
      return // the reply is joined or end
    } else if (request.op === 'raw') {
      client.writeRaw(Buffer.from(request.hex, 'hex'))
    } else if (request.op === 'settle') { // a question that the game thread answers after everything sent before it
      client.write('tab_complete', { transactionId: ++settling, text: '/' })
      return
    } else if (request.op === 'respawn') {
      respawn = request.value
    } else if (request.op === 'place') {
      reply({ ok: 'place', place, entity })
      return
    } else if (request.op === 'quit') {
      client.end('quit')
      return
    } else throw new Error('unknown request ' + request.op)
    reply({ ok: request.op })
  } catch (error) {
    write('status', 'throw', String(error.stack))
    reply({ error: String(error) })
  }
})
process.stdin.on('end', () => client.end('quit'))
