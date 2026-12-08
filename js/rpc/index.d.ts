import type { Socket } from 'node:net'
import type { Client } from '@connectrpc/connect'
import { NodeService } from './gen/kolo/v1/node_pb.js'

export * from './gen/kolo/v1/node_pb.js'

/** The version byte each side of a kolo-ipc connection sends first. */
export declare const VERSION: 1

/** A client of a Kolo node, and close to end its connection. */
export interface NodeClient {
  client: Client<typeof NodeService>
  close(): void
}

/** Returns a client of the node listening on the kolo-ipc socket at path; it connects on the first call. */
export declare function connect(path: string): NodeClient

/** Connects to the kolo-ipc socket at path, sends VERSION and checks the node's byte. */
export declare function ipcConnect(path: string): Promise<Socket>
