import { Duplex } from 'node:stream'

export interface OpenOptions {
  /** UDP address to listen on, IPv4 only. Default "0.0.0.0:0". */
  listen?: string
  /** Key file, created with mode 0600 when missing (on Windows, with its folder's access rules). Default: a new key for this run. */
  identity?: string
  /** Entry nodes "host:port,...". Default: the public network, once bootstrap() runs. */
  bootstrap?: string
}

export interface JoinOptions {
  /** Publish this node's record on the topic. Default true. */
  announce?: boolean
  /** Find the other peers of the topic and dial them. Default true. */
  lookup?: boolean
  /** Cap on the peers of this topic; 0 is no cap of its own. Default 0. */
  maxPeers?: number
}

export type EventKind = 'found' | 'connected' | 'unreachable' | 'lost' | 'relay-changed'

export interface Event {
  kind: EventKind
  /** Set for "found" and "unreachable". */
  topic?: Buffer
  /** The peer's key, or the relay's key for "relay-changed". */
  publicKey: Buffer
  address?: string
  /** Why the peer was lost or unreachable, or the relay reservation is not held. */
  error?: string
  /** Set for "connected" and "lost": false for a connection through a relay. */
  direct?: boolean
  outbound?: boolean
}

/** Errors carry one of these codes. */
export type ErrorCode =
  | 'KOLO_ERR_INVALID'
  | 'KOLO_ERR_CLOSED'
  | 'KOLO_ERR_NOT_CONNECTED'
  | 'KOLO_ERR_DUPLICATE'
  | 'KOLO_ERR_REFUSED'
  | 'KOLO_ERR_LOST'
  | 'KOLO_ERR_TIMEOUT'
  | 'KOLO_ERR_OTHER'

export class Node implements AsyncIterable<Event> {
  static open(options?: OpenOptions): Promise<Node>
  readonly publicKey: Buffer
  readonly address: string | null
  bootstrap(): Promise<void>
  join(topic: Uint8Array, options?: JoinOptions): Promise<void>
  leave(topic: Uint8Array): void
  connect(topic: Uint8Array, publicKey: Uint8Array, address: string, from?: string | null): Promise<void>
  next(): Promise<Event | null>
  [Symbol.asyncIterator](): AsyncIterator<Event>
  openStream(publicKey: Uint8Array): Promise<Stream>
  acceptStream(publicKey: Uint8Array): Promise<Stream>
  /** Closes the node; its streams are destroyed without an error and its pending calls end. */
  close(): Promise<void>
}

export class Stream extends Duplex {}
