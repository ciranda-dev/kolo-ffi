import { createRequire } from 'node:module'
import { Duplex } from 'node:stream'

const require = createRequire(import.meta.url)
const binding = require(`./prebuilds/${process.platform}-${process.arch}/ciranda-dev__kolo.node`)

if (binding.abiVersion() !== 1) throw new Error('kolo: the addon does not match this package')

const READ_SIZE = 64 * 1024

const unclosed = new FinalizationRegistry((handle) => binding.nodeClose(handle).catch(() => {}))

/** A Kolo node: a swarm of peers found by topic, and byte streams to them. */
export class Node {
  #handle
  #closing = null
  #streams = new Set()

  constructor(handle) {
    this.#handle = handle
    unclosed.register(this, handle, this)
  }

  /**
   * Opens a node. listen is a UDP address ("127.0.0.1:0"; default "0.0.0.0:0"), identity a key file created when
   * missing (default: a new key for this run), bootstrap the entry nodes "host:port,..." (default: the public network).
   */
  static async open({ listen, identity, bootstrap } = {}) {
    return new Node(await binding.nodeNew(listen ?? null, identity ?? null, bootstrap ?? null))
  }

  /** The node's 32-byte public key. */
  get publicKey() {
    return binding.nodePublicKey(this.#handle)
  }

  /** The node's UDP address, or null once closed. */
  get address() {
    return binding.nodeAddr(this.#handle)
  }

  /** Joins the network of the entry nodes, within 30 seconds. */
  bootstrap() {
    return binding.nodeBootstrap(this.#handle)
  }

  /** Announces the 32-byte topic, looks it up, or both, and connects to the peers found. */
  join(topic, { announce = true, lookup = true, maxPeers = 0 } = {}) {
    if (!Number.isInteger(maxPeers) || maxPeers < 0 || maxPeers > 0x7fffffff) {
      throw new TypeError('maxPeers must be an integer from 0 to 2147483647')
    }
    return binding.nodeJoin(this.#handle, topic, announce ? 1 : 0, lookup ? 1 : 0, maxPeers)
  }

  /** Stops announcing and looking up the topic, and closes the peers that share only it. */
  leave(topic) {
    binding.nodeLeave(this.#handle, topic)
  }

  /** Dials publicKey at address ("a.b.c.d:port") for topic; from is the address of the peer that gave it. */
  connect(topic, publicKey, address, from = null) {
    return binding.nodeConnect(this.#handle, topic, publicKey, address, from)
  }

  /** Resolves the next event, or null once the node is closed. */
  async next() {
    try {
      return await binding.nodeNext(this.#handle)
    } catch (err) {
      if (err.code === 'KOLO_ERR_CLOSED') return null
      throw err
    }
  }

  async *[Symbol.asyncIterator]() {
    for (let ev = await this.next(); ev !== null; ev = await this.next()) yield ev
  }

  /** Opens a stream to a connected peer: one whose "connected" event next returned. */
  async openStream(publicKey) {
    return this.#track(await binding.nodeOpenStream(this.#handle, publicKey))
  }

  /** Waits for the next stream the connected peer opens. */
  async acceptStream(publicKey) {
    return this.#track(await binding.nodeAcceptStream(this.#handle, publicKey))
  }

  #track(handle) {
    const stream = new Stream(handle)
    if (this.#closing) {
      stream.destroy()
      return stream
    }
    this.#streams.add(stream)
    stream.once('close', () => this.#streams.delete(stream))
    return stream
  }

  /** Closes the node, its streams (destroyed without an error) and its connections; pending calls end (next resolves null). */
  close() {
    if (this.#closing) return this.#closing
    unclosed.unregister(this)
    for (const stream of this.#streams) stream.destroy()
    this.#closing = binding.nodeClose(this.#handle).catch((err) => {
      if (err.code !== 'KOLO_ERR_CLOSED') throw err
    })
    return this.#closing
  }
}

/** A byte stream to a peer, as a Node.js Duplex: end() ends the send side, destroy() resets it. */
export class Stream extends Duplex {
  #handle

  constructor(handle) {
    super()
    this.#handle = handle
  }

  _read(size) {
    binding.streamRead(this.#handle, Math.max(size, READ_SIZE)).then(
      (data) => this.push(data),
      (err) => this.destroy(err)
    )
  }

  _write(chunk, encoding, callback) {
    binding.streamWrite(this.#handle, chunk).then(() => callback(), callback)
  }

  _final(callback) {
    binding.streamCloseWrite(this.#handle).then(() => callback(), callback)
  }

  _destroy(err, callback) {
    binding.streamFree(this.#handle)
    callback(err)
  }
}
