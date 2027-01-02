// node --test telemetry/worker.test.mjs
import assert from 'node:assert/strict'
import { randomUUID } from 'node:crypto'
import { mkdtempSync, readFileSync, rmSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { after, test } from 'node:test'
import { gzipSync } from 'node:zlib'
import { localEnv } from './local.mjs'
import worker, { logKey } from './worker.js'

const folder = mkdtempSync(join(tmpdir(), 'vcmi-telemetry-'))
const env = localEnv(folder)
after(() => { env.db.close(); rmSync(folder, { recursive: true }) })

const install = randomUUID(), session = randomUUID()
let seq = 0
const event = (type, data = {}, more = {}) =>
  ({ id: randomUUID(), type, time: Date.now(), install, session, seq: seq++, app: 'client', version: '1.8.0', data, ...more })
const post = (events, use = env, country = 'ES') => {
  const body = typeof events === 'string' ? events : events.map(e => JSON.stringify(e)).join('\n') + '\n'
  const request = new Request('https://t/v1/events', { method: 'POST', body, headers: { 'CF-Connecting-IP': '203.0.113.7' } })
  request.cf = { country }
  return worker.fetch(request, use)
}
const count = () => env.db.prepare('SELECT count(*) AS n FROM events').get().n

test('events get a country and no address, and a repeated batch is stored once', async () => {
  const batch = [event('open', { os: 'macos', heroes3: 'complete' }), event('game_start', { game: 1 })]
  assert.equal((await post(batch)).status, 204)
  assert.equal((await post(batch)).status, 204)
  assert.equal(count(), 2)
  const row = env.db.prepare("SELECT * FROM events WHERE type = 'open'").get()
  assert.equal(row.country, 'ES')
  assert.equal(row.install, install)
  assert(!JSON.stringify(row).includes('203.0.113.7'))
})

test('the log of a turn goes to the bucket and its summary to the table', async () => {
  const turn = event('turn', { game: 1798061716, day: 3, player: 'red', first_line: 40, log: [{ request: 'MoveHero' }, { request: 'EndTurn' }] })
  const before = event('turn', { game: 1798061716, day: 2, player: 'blue', first_line: 39, log: [{ request: 'DigWithHero' }] })
  assert.equal((await post([before, turn])).status, 204)
  assert.equal(readFileSync(join(folder, logKey(before)), 'utf8'), '{"request":"DigWithHero"}\n{"request":"MoveHero"}\n{"request":"EndTurn"}\n')
  const data = JSON.parse(env.db.prepare('SELECT data FROM events WHERE id = ?').get(turn.id).data)
  assert.deepEqual(data, { game: 1798061716, day: 3, player: 'red', first_line: 40, lines: 2, log_key: logKey(before), log_line: 1 })
})

test('compressed requests are unpacked, up to a limit', async () => {
  const send = body => worker.fetch(new Request('https://t/v1/events', { method: 'POST', body: gzipSync(body), headers: { 'Content-Encoding': 'gzip' } }), env)
  const sent = event('ready', { note: 'ñ' })
  assert.equal((await send(JSON.stringify(sent))).status, 204)
  assert.equal(JSON.parse(env.db.prepare('SELECT data FROM events WHERE id = ?').get(sent.id).data).note, 'ñ')
  assert.equal((await send('x'.repeat(9 * 1024 * 1024))).status, 413)
})

test('bad input is refused for good and stores nothing', async () => {
  const before = count()
  const turn = event('turn', { game: '../../secret', first_line: 0, log: [] })
  for (const bad of ['', 'hello', [event('other')], [event('open'), event('open', {}, { install: 'me' })], [turn]])
    assert.equal((await post(bad)).status, 400)
  assert.equal(count(), before)
})

test('a problem of the server makes the game keep the events', async () => {
  const broken = { ...env, DB: { ...env.DB, batch: async () => { throw new Error('down') } } }
  assert.equal((await post([event('open')], broken)).status, 503)
  const busy = { ...env, LIMIT: { limit: async () => ({ success: false }) } }
  assert.equal((await post([event('open')], busy)).status, 429)
})

test('the funnel shows how far each installation got', async () => {
  const other = { install: randomUUID(), session: randomUUID(), app: 'launcher' }
  await post([event('open', { os: 'windows', heroes3: 'none' }, other), event('setup_step', { step: 'game_data' }, other),
    event('data_import', { source: 'folder', result: 'hd_edition' }, other)])
  const headless = { install: randomUUID(), session: randomUUID() }
  await post([event('open', { os: 'linux', headless: true }, headless), event('game_start', { game: 2 }, headless)])
  const rows = Object.fromEntries(env.db.prepare('SELECT * FROM funnel').all().map(row => [row.install, row]))
  assert.equal(rows[headless.install], undefined)
  assert.equal(rows[install].played_turn, 1)
  const stuck = rows[other.install]
  assert.deepEqual([stuck.os, stuck.reached_game_data, stuck.import_failed, stuck.has_heroes3, stuck.opened_game], ['windows', 1, 1, 0, 0])
})
