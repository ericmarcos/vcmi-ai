// Receives the events of VCMI AI (lib/telemetry, docs/ai/TELEMETRY.md): one JSON object per line.
// Events go to D1, and the logs of turns, which are long, to R2. The address of the sender is never stored.

const TYPES = new Set([
  'open', 'close', 'ready', 'startup_error', 'setup_step', 'data_import', 'ai_cli',
  'game_start', 'game_load', 'game_finish', 'game_quit', 'turn',
])
const UUID = /^[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}$/
const MAX_BODY = 8 * 1024 * 1024
const MAX_DATA = 1_500_000 // a D1 row holds 2 MB
const text = (value, length) => typeof value === 'string' && value.length > 0 && value.length <= length

export function parse(body) {
  const events = []
  for (const line of body.split('\n')) {
    if (!line.trim()) continue
    const e = JSON.parse(line)
    const valid = e && typeof e === 'object' && UUID.test(e.id) && UUID.test(e.install) && UUID.test(e.session)
      && TYPES.has(e.type) && Number.isSafeInteger(e.time) && Number.isSafeInteger(e.seq)
      && text(e.app, 20) && text(e.version, 60) && e.data && typeof e.data === 'object'
      && (e.type !== 'turn' || (Number.isSafeInteger(e.data.game) && Number.isSafeInteger(e.data.first_line) && Array.isArray(e.data.log)))
    if (!valid) throw new Error('Not a telemetry event')
    events.push(e)
  }
  if (!events.length) throw new Error('No events')
  return events
}

// Named after the first turn in the file
export const logKey = e =>
  `turns/${e.install}/${e.session}/${String(e.seq).padStart(7, '0')}-${e.id}.jsonl`

// Returns null if the body, unpacked, is too large
async function read(request) {
  const packed = request.headers.get('Content-Encoding') === 'gzip'
  const stream = packed ? request.body?.pipeThrough(new DecompressionStream('gzip')) : request.body
  const decoder = new TextDecoder()
  let body = '', size = 0
  for await (const chunk of stream ?? []) {
    size += chunk.byteLength
    if (size > MAX_BODY) return null
    body += decoder.decode(chunk, { stream: true })
  }
  return body + decoder.decode()
}

async function store(events, country, env) {
  const received = Date.now()
  const rows = []
  // One file for all turns of a request, because the bucket takes about half a second for each file
  const turns = events.filter(e => e.type === 'turn')
  const logs = []
  for (const e of events) {
    const { log, ...data } = e.data
    if (e.type === 'turn') {
      data.lines = log.length
      data.log_key = logKey(turns[0])
      data.log_line = logs.length
      for (const entry of log) logs.push(JSON.stringify(entry) + '\n')
    }
    const json = JSON.stringify(e.type === 'turn' ? data : e.data)
    if (json.length > MAX_DATA) throw new RangeError('Event too large')
    rows.push([e.id, e.type, e.time, received, e.install, e.session, e.seq, e.app, e.version, country, json])
  }
  if (turns.length) await env.LOGS.put(logKey(turns[0]), logs.join(''))
  // The game sends a batch again if the answer got lost, so events that are already here are ignored
  const insert = env.DB.prepare('INSERT OR IGNORE INTO events (id, type, time, received, install, session, seq, app, version, country, data) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)')
  await env.DB.batch(rows.map(row => insert.bind(...row)))
}

export default {
  async fetch(request, env) {
    if (new URL(request.url).pathname !== '/v1/events') return new Response('Not found', { status: 404 })
    if (request.method !== 'POST') return new Response('Use POST', { status: 405, headers: { Allow: 'POST' } })
    if (Number(request.headers.get('Content-Length')) > MAX_BODY) return new Response('Too large', { status: 413 })
    // The game deletes events after 400 and 413, and keeps them for later after any other error
    let events
    try {
      const body = await read(request)
      if (body === null) return new Response('Too large', { status: 413 })
      events = parse(body)
    } catch (error) {
      return new Response(error.message, { status: 400 })
    }
    if (env.LIMIT && !(await env.LIMIT.limit({ key: events[0].install })).success)
      return new Response('Too many requests', { status: 429 })
    try {
      await store(events, request.cf?.country ?? null, env)
    } catch (error) {
      if (error instanceof RangeError) return new Response(error.message, { status: 413 })
      console.error(error.message)
      return new Response('Could not store the events', { status: 503 })
    }
    return new Response(null, { status: 204 })
  },
}
