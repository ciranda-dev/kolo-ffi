import http2 from 'node:http2'
import { connect as netConnect } from 'node:net'
import { createClient } from '@connectrpc/connect'
import { createConnectTransport } from '@connectrpc/connect-node'
import { NodeService } from './gen/kolo/v1/node_pb.js'

export * from './gen/kolo/v1/node_pb.js'

/** The version byte each side of a kolo-ipc connection sends first. */
export const VERSION = 1

/** Returns a client of the node listening on the kolo-ipc socket at path; it connects on the first call. */
export function connect(path) {
  const sessions = new IpcSessionManager(path)
  const transport = createConnectTransport({ baseUrl: sessions.authority, httpVersion: '2', sessionManager: sessions })
  return { client: createClient(NodeService, transport), close: () => sessions.close() }
}

/** Connects to the kolo-ipc socket at path, sends VERSION and checks the node's byte. */
export function ipcConnect(path) {
  return new Promise((resolve, reject) => {
    const socket = netConnect({ path })
    const closed = () => reject(new Error('kolo: the node closed the connection before its version byte'))
    socket.once('error', reject)
    socket.once('close', closed)
    socket.write(Uint8Array.of(VERSION))
    socket.on('readable', function check() {
      const head = socket.read(1)
      if (head === null) return
      socket.off('readable', check)
      socket.off('error', reject)
      socket.off('close', closed)
      if (head[0] !== VERSION) {
        socket.destroy()
        reject(new Error(`kolo: version mismatch: the node sent ${head[0]}, this side speaks ${VERSION}`))
        return
      }
      resolve(socket)
    })
  })
}

// IpcSessionManager keeps one HTTP/2 session on a kolo-ipc socket, opened again after it ends. The session gets the
// socket itself, after the version bytes, so Node reads it natively.
class IpcSessionManager {
  authority = 'http://kolo'
  #path
  #session

  constructor(path) {
    this.#path = path
  }

  async request(method, path, headers, options) {
    const session = await this.#connect()
    const stream = session.h2.request({ ...headers, ':method': method, ':path': path }, options)
    // Only a session with calls in progress keeps the process running.
    if (session.open++ === 0) session.h2.ref()
    stream.once('close', () => {
      if (--session.open === 0) session.h2.unref()
    })
    return stream
  }

  notifyResponseByteRead() {}

  close() {
    const session = this.#session
    this.#session = undefined
    session?.then((s) => s.h2.destroy()).catch(() => {})
  }

  #connect() {
    if (this.#session) return this.#session
    const session = ipcConnect(this.#path).then((socket) => {
      const h2 = http2.connect(this.authority, { createConnection: () => socket })
      h2.unref()
      const forget = () => {
        if (this.#session === session) this.#session = undefined
      }
      h2.on('close', forget)
      h2.on('goaway', forget)
      h2.on('error', forget)
      return { h2, open: 0 }
    })
    session.catch(() => {
      if (this.#session === session) this.#session = undefined
    })
    this.#session = session
    return session
  }
}
