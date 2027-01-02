// Runs the Worker on this computer with SQLite and a folder in place of D1 and R2, for tests and development:
//   node telemetry/local.mjs <folder> [port]
// Then start the game with VCMI_AI_TELEMETRY_URL=http://127.0.0.1:<port>/v1/events. Needs Node 24 or later.
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs'
import { createServer } from 'node:http'
import { dirname, join } from 'node:path'
import { DatabaseSync } from 'node:sqlite'
import { pathToFileURL } from 'node:url'
import worker from './worker.js'

export function localEnv(folder) {
  mkdirSync(folder, { recursive: true })
  const db = new DatabaseSync(join(folder, 'events.sqlite'))
  db.exec(readFileSync(new URL('schema.sql', import.meta.url), 'utf8'))
  return {
    db,
    DB: {
      prepare: sql => ({ bind: (...values) => ({ sql, values }) }),
      async batch(statements) {
        db.exec('BEGIN')
        for (const { sql, values } of statements) db.prepare(sql).run(...values)
        db.exec('COMMIT')
      },
    },
    LOGS: {
      async put(key, value) {
        const file = join(folder, key)
        mkdirSync(dirname(file), { recursive: true })
        writeFileSync(file, value)
      },
    },
  }
}

export function serve(env, port = 0) {
  const server = createServer(async (incoming, outgoing) => {
    const chunks = []
    for await (const chunk of incoming) chunks.push(chunk)
    const request = new Request('http://localhost' + incoming.url, {
      method: incoming.method,
      headers: incoming.headers,
      body: ['GET', 'HEAD'].includes(incoming.method) ? undefined : Buffer.concat(chunks),
    })
    request.cf = { country: 'ES' }
    const response = await worker.fetch(request, env)
    outgoing.writeHead(response.status).end(await response.text())
  })
  return new Promise(resolve => server.listen(port, '127.0.0.1', () => resolve(server)))
}

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  const [folder, port] = process.argv.slice(2)
  if (!folder) throw new Error('Usage: node telemetry/local.mjs <folder> [port]')
  const server = await serve(localEnv(folder), Number(port ?? 8788))
  console.log(`http://127.0.0.1:${server.address().port}/v1/events`)
}
