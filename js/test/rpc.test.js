import assert from 'node:assert/strict'
import { execFileSync, spawn } from 'node:child_process'
import { mkdtempSync, rmSync } from 'node:fs'
import { createServer } from 'node:net'
import { tmpdir } from 'node:os'
import { basename, join, resolve } from 'node:path'
import { createInterface } from 'node:readline'
import { after, before, test } from 'node:test'

import { connect, EventKind } from '../rpc/index.js'

const dir = mkdtempSync(join(tmpdir(), 'krpc'))
const children = []
const command = join(dir, process.platform === 'win32' ? 'kolo-rpc.exe' : 'kolo-rpc')

// Node.js reaches only named pipes on Windows.
const socketPath = (name) => (process.platform === 'win32' ? `\\\\.\\pipe\\${basename(dir)}-${name}` : join(dir, `${name}.sock`))

// The kolo-rpc command is built from the kolo-rpc checkout in KOLO_RPC, by default next to kolo-ffi.
before(() => {
  const repo = resolve(process.env.KOLO_RPC ?? join(import.meta.dirname, '../../../kolo-rpc'))
  execFileSync('go', ['build', '-o', command, './cmd/kolo-rpc'], { cwd: repo, stdio: 'inherit' })
})

// Windows removes neither a running program nor a file it holds open, so the nodes must have exited first.
after(async () => {
  const running = children.filter((c) => c.exitCode === null && c.signalCode === null)
  const exited = running.map((c) => new Promise((resolve) => c.once('exit', resolve)))
  for (const c of running) c.kill()
  await Promise.all(exited)
  // On Windows the new kolo-rpc.exe can stay locked for a moment after the nodes exit.
  rmSync(dir, { recursive: true, force: true, maxRetries: 20 })
})

async function startNode(name) {
  const socket = socketPath(name)
  const args = ['-socket', socket, '-identity', join(dir, `${name}.key`), '-listen', '127.0.0.1:0', '-no-bootstrap']
  const child = spawn(command, args, { stdio: ['ignore', 'pipe', 'inherit'] })
  children.push(child)
  for await (const line of createInterface({ input: child.stdout })) {
    const m = / node (\S+), socket /.exec(line)
    if (m) return { addr: m[1], rpc: connect(socket) }
  }
  throw new Error(`${name} exited before it was ready`)
}

const bytes = (s) => new TextEncoder().encode(s)
const text = (b) => new TextDecoder().decode(b)

// feed is a request stream the test fills by hand; end() closes the request side.
function feed() {
  const items = []
  let wake
  let done = false
  return {
    push(item) {
      items.push(item)
      wake?.()
    },
    end() {
      done = true
      wake?.()
    },
    async *[Symbol.asyncIterator]() {
      for (;;) {
        while (items.length > 0) yield items.shift()
        if (done) return
        await new Promise((resolve) => (wake = resolve))
      }
    }
  }
}

test('two nodes connect and exchange a stream through their kolo-rpc sockets', async () => {
  const a = await startNode('a')
  const b = await startNode('b')
  try {
    const { publicKey: aKey } = await a.rpc.client.identity({})
    const { publicKey: bKey } = await b.rpc.client.identity({})
    assert.equal(aKey.length, 32)

    const events = new AbortController()
    const connected = (async () => {
      for await (const r of b.rpc.client.events({}, { signal: events.signal })) {
        if (r.event?.kind === EventKind.CONNECTED) return r.event.peer?.publicKey
      }
    })()

    const topic = new Uint8Array(32).fill(9)
    await a.rpc.client.join({ topic, lookup: true })
    await b.rpc.client.join({ topic, lookup: true })
    await a.rpc.client.connect({ topic, publicKey: bKey, addr: b.addr, from: '127.0.0.1' })
    assert.deepEqual(await connected, aKey)
    events.abort()

    const peers = await b.rpc.client.peers({})
    assert.equal(peers.peers.length, 1)
    assert.deepEqual(peers.peers[0].publicKey, aKey)

    const acceptReq = feed()
    const accepted = (async () => {
      let from
      let got = ''
      for await (const r of b.rpc.client.acceptStream(acceptReq)) {
        if (r.publicKey.length > 0) from = r.publicKey
        got += text(r.data)
        if (got === 'hello there') {
          acceptReq.push({ data: bytes('bye') })
          acceptReq.end()
        }
      }
      return { from, got }
    })()

    const openReq = feed()
    openReq.push({ publicKey: bKey, data: bytes('hello ') })
    openReq.push({ data: bytes('there') })
    openReq.end()
    let back = ''
    for await (const r of a.rpc.client.openStream(openReq)) back += text(r.data)

    assert.equal(back, 'bye')
    const { from, got } = await accepted
    assert.deepEqual(from, aKey)
    assert.equal(got, 'hello there')
  } finally {
    a.rpc.close()
    b.rpc.close()
  }
})

test('a node of another version is refused', async () => {
  const path = socketPath('old')
  const server = createServer((c) => {
    c.write(Uint8Array.of(2))
    c.on('error', () => {})
  })
  await new Promise((resolve) => server.listen(path, resolve))
  const rpc = connect(path)
  try {
    await assert.rejects(rpc.client.identity({}), /version mismatch/)
  } finally {
    rpc.close()
    server.close()
  }
})

test('a node that closes before its version byte is an error, not a wait', async () => {
  const path = socketPath('mute')
  const server = createServer((c) => c.end())
  await new Promise((resolve) => server.listen(path, resolve))
  const rpc = connect(path)
  try {
    await assert.rejects(rpc.client.identity({}), /closed the connection before its version byte/)
  } finally {
    rpc.close()
    server.close()
  }
})

test('the rpc entry does not load the native addon', async () => {
  const out = execFileSync(process.execPath, [
    '--input-type=module',
    '-e',
    "await import('@ciranda-dev/kolo/rpc'); console.log(process.report.getReport().sharedObjects.some((o) => o.endsWith('.node')))"
  ], { cwd: join(import.meta.dirname, '..') })
  assert.equal(out.toString().trim(), 'false')
})
