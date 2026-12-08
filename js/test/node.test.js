import assert from 'node:assert/strict'
import { spawn, spawnSync } from 'node:child_process'
import { once } from 'node:events'
import { cp, mkdtemp, rm, stat } from 'node:fs/promises'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'

import { Node } from '../index.js'

const topic = Buffer.alloc(32, 7)

// readAll reads a stream to its end without destroying it, as node:stream/consumers would, so its send side stays open.
function readAll(stream) {
  return new Promise((resolve, reject) => {
    const chunks = []
    stream.on('data', (c) => chunks.push(c))
    stream.on('end', () => resolve(Buffer.concat(chunks)))
    stream.on('error', reject)
  })
}

async function connected(node) {
  for await (const ev of node) if (ev.kind === 'connected') return ev
  throw new Error('node closed')
}

// pair opens two nodes on 127.0.0.1 with no network and connects the first to the second.
async function pair(t) {
  const a = await Node.open({ listen: '127.0.0.1:0' })
  const b = await Node.open({ listen: '127.0.0.1:0' })
  t.after(() => Promise.all([a.close(), b.close()]))
  await a.join(topic, { announce: false })
  await b.join(topic, { announce: false })
  await a.connect(topic, b.publicKey, b.address, '127.0.0.1')
  const [ea, eb] = await Promise.all([connected(a), connected(b)])
  return { a, b, ea, eb }
}

test('two nodes connect and exchange a stream both ways', async (t) => {
  const { a, b, ea, eb } = await pair(t)
  assert.deepEqual(ea.publicKey, b.publicKey)
  assert.deepEqual(eb.publicKey, a.publicKey)
  assert.equal(ea.address, b.address)
  assert.equal(ea.direct, true)

  // A peer learns of a stream when its first data arrives, so accept follows the write.
  const out = await a.openStream(b.publicKey)
  const big = Buffer.alloc(1 << 20, 'kolo ')
  out.end(big)
  const inc = await b.acceptStream(a.publicKey)
  const got = await readAll(inc)
  assert.equal(Buffer.compare(got, big), 0)

  inc.end('thanks')
  assert.equal((await readAll(out)).toString(), 'thanks')
})

test('closing a node ends next and accept', async (t) => {
  const { a, b } = await pair(t)
  const next = b.next()
  const accept = assert.rejects(b.acceptStream(a.publicKey), { code: 'KOLO_ERR_CLOSED' })
  await b.close()
  assert.equal(await next, null)
  await accept
  await assert.rejects(b.join(topic), { code: 'KOLO_ERR_CLOSED' })
  assert.equal(b.address, null)
})

test('a peer that is not connected', async (t) => {
  const n = await Node.open({ listen: '127.0.0.1:0' })
  t.after(() => n.close())
  await assert.rejects(n.openStream(Buffer.alloc(32)), { code: 'KOLO_ERR_NOT_CONNECTED' })
})

test('invalid arguments', async (t) => {
  await assert.rejects(Node.open({ listen: '[::1]:0' }), { code: 'KOLO_ERR_INVALID' })
  const n = await Node.open({ listen: '127.0.0.1:0' })
  t.after(() => n.close())
  await assert.rejects(async () => n.join(Buffer.alloc(31)), TypeError)
  await assert.rejects(n.connect(topic, n.publicKey, 'not an address'), { code: 'KOLO_ERR_INVALID' })
  for (const maxPeers of [2 ** 32, -1, 1.5, NaN]) assert.throws(() => n.join(topic, { maxPeers }), TypeError)
})

test('the identity file keeps the key', async (t) => {
  const dir = await mkdtemp(join(tmpdir(), 'kolo-'))
  t.after(() => rm(dir, { recursive: true }))
  const identity = join(dir, 'node.key')
  const n1 = await Node.open({ listen: '127.0.0.1:0', identity })
  const key = n1.publicKey
  await n1.close()
  // Windows has no mode bits: the file takes its folder's access rules.
  if (process.platform !== 'win32') assert.equal((await stat(identity)).mode & 0o777, 0o600)
  const n2 = await Node.open({ listen: '127.0.0.1:0', identity })
  t.after(() => n2.close())
  assert.deepEqual(n2.publicKey, key)
})

test('SIGINT and SIGTERM still end the process', async () => {
  const index = new URL('../index.js', import.meta.url).href
  const script = `const { Node } = await import(${JSON.stringify(index)}); const n = await Node.open({ listen: '127.0.0.1:0' }); n.next(); console.log('ready')`
  for (const signal of ['SIGINT', 'SIGTERM']) {
    const child = spawn(process.execPath, ['--input-type=module', '-e', script], { stdio: ['ignore', 'pipe', 'inherit'] })
    await once(child.stdout, 'data')
    child.kill(signal)
    const [code, got] = await once(child, 'exit')
    assert.equal(got, signal, `exit code ${code}`)
  }
})

test('closing a node destroys its streams without an error', async (t) => {
  const { a, b } = await pair(t)
  const out = await a.openStream(b.publicKey)
  out.write('x')
  const inc = await b.acceptStream(a.publicKey)
  inc.on('error', () => {}) // for b the peer went away: its stream is lost
  inc.resume()
  out.resume()
  const closed = once(out, 'close')
  await a.close()
  await closed
  assert.equal(out.errored, null)
})

test('on Windows the addon loads from a folder outside the ANSI code page, and without its DLL it throws', { skip: process.platform !== 'win32' }, async () => {
  const prebuild = fileURLToPath(new URL(`../prebuilds/${process.platform}-${process.arch}/`, import.meta.url))
  const dir = await mkdtemp(join(tmpdir(), 'kolo-汉字-'))
  try {
    const load = (addon) => spawnSync(process.execPath, ['-e', `try { console.log(require(${JSON.stringify(addon)}).abiVersion()) } catch (err) { console.log(err.message) }`], { encoding: 'utf8' })
    await cp(prebuild, join(dir, 'with'), { recursive: true })
    const ok = load(join(dir, 'with', 'ciranda-dev__kolo.node'))
    assert.equal(ok.status, 0, ok.stderr)
    assert.equal(ok.stdout.trim(), '1')
    await cp(join(prebuild, 'ciranda-dev__kolo.node'), join(dir, 'without', 'ciranda-dev__kolo.node'), { recursive: true })
    const missing = load(join(dir, 'without', 'ciranda-dev__kolo.node'))
    assert.equal(missing.status, 0, missing.stderr)
    assert.match(missing.stdout, /cannot load libkolo\.dll/)
  } finally {
    await rm(dir, { recursive: true, force: true })
  }
})

test('a Worker that loads the addon and ends with a call in flight closes its node', async () => {
  const addon = fileURLToPath(new URL(`../prebuilds/${process.platform}-${process.arch}/ciranda-dev__kolo.node`, import.meta.url))
  const worker = `const { parentPort } = require('node:worker_threads')
const b = require(${JSON.stringify(addon)})
b.nodeNew('127.0.0.1:0', null, null).then((h) => { b.nodeNext(h); parentPort.postMessage(h) })`
  const script = `import { Worker } from 'node:worker_threads'
import { once } from 'node:events'
import { createRequire } from 'node:module'
const w = new Worker(${JSON.stringify(worker)}, { eval: true, execArgv: [] })
const [h] = await once(w, 'message')
await w.terminate()
const b = createRequire(import.meta.url)(${JSON.stringify(addon)})
await b.nodeClose(h).then(() => console.log('still open'), (err) => console.log(err.code))`
  const child = spawn(process.execPath, ['--input-type=module', '-e', script], { stdio: ['ignore', 'pipe', 'inherit'] })
  let out = ''
  child.stdout.on('data', (d) => (out += d))
  const timer = setTimeout(() => child.kill('SIGKILL'), 20_000)
  const [code, signal] = await once(child, 'exit')
  clearTimeout(timer)
  assert.equal(signal, null)
  assert.equal(code, 0)
  assert.equal(out.trim(), 'KOLO_ERR_CLOSED')
})
