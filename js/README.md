# @ciranda/kolo

Kolo for JavaScript: peer-to-peer connections and byte streams. One package with two entries:

- `@ciranda/kolo` runs Kolo inside the program, as a native Node.js addon over [kolo-ffi](https://github.com/ciranda-dev/kolo-ffi), the C interface of Kolo's Go libraries.
- `@ciranda/kolo/rpc` is the client of a separate Kolo node, a [kolo-rpc](https://github.com/ciranda-dev/kolo-rpc) process reached through its local socket.

## Install

```sh
npm install @ciranda/kolo
```

The package carries the addon for macOS, Linux and Windows on x64 and arm64, so installing it needs no compiler.

## Which one

- **Inside the program** (`@ciranda/kolo`): most apps. Nothing else to run; the node lives and dies with the process.
- **A separate node** (`@ciranda/kolo/rpc`): several programs that share one node and one key, or a program that must not load a native addon. Start the node with the `kolo-rpc` command; the entry is plain JavaScript and never loads the addon.

Both run on Node.js 22 or later.

## Inside the program

```js
import { createHash } from "node:crypto";
import { Node } from "@ciranda/kolo";

const node = await Node.open({ identity: "node.key" });
await node.bootstrap();
await node.join(createHash("sha256").update("my app").digest());

for await (const ev of node) {
  if (ev.kind !== "connected") continue;
  const stream = await node.openStream(ev.publicKey);
  stream.end("hello");
}
```

- `Node.open({ listen, identity, bootstrap })`: a node on a UDP address (IPv4, default `0.0.0.0:0`), as the key in an `identity` file (created with mode 0600 when missing, or on Windows with its folder's access rules), with entry nodes `host:port,...` (default: the public network, once `bootstrap()` runs).
- `join(topic, { announce, lookup, maxPeers })`, `leave(topic)`, `connect(topic, publicKey, address, from)`: find and reach peers by a 32-byte topic or a key.
- `next()` and `for await (const ev of node)`: the events `found`, `connected`, `unreachable`, `lost` and `relay-changed`; `next()` resolves `null` once the node is closed.
- `openStream(publicKey)`, `acceptStream(publicKey)`: a `Stream`, a Node.js `Duplex`, to a peer whose `connected` event was read. `end()` ends the send side, `destroy()` resets it.
- `close()`: closes the node and ends its pending calls.

Errors carry a `code`: `KOLO_ERR_INVALID`, `KOLO_ERR_CLOSED`, `KOLO_ERR_NOT_CONNECTED`, `KOLO_ERR_DUPLICATE`, `KOLO_ERR_REFUSED`, `KOLO_ERR_LOST`, `KOLO_ERR_TIMEOUT` or `KOLO_ERR_OTHER`. Types are in [index.d.ts](index.d.ts).

## A separate node

```sh
kolo-rpc -socket /tmp/kolo/kolo.sock -identity /tmp/kolo/node.key
```

```js
import { connect, EventKind } from "@ciranda/kolo/rpc";

const node = connect("/tmp/kolo/kolo.sock");
const topic = new Uint8Array(32).fill(1);
await node.client.join({ topic, announce: true, lookup: true });
for await (const { event } of node.client.events({})) {
  if (event?.kind === EventKind.CONNECTED) console.log("peer", Buffer.from(event.peer.publicKey).toString("hex"));
}
node.close();
```

- `connect(path)`: `client`, a [Connect](https://connectrpc.com) client of `NodeService`, generated from kolo-rpc's [node.proto](https://github.com/ciranda-dev/kolo-rpc/blob/main/proto/kolo/v1/node.proto), and `close()`, which ends its connection. It connects on the first call.
- The calls: `identity`, `join`, `leave`, `connect`, `peers`, `events` (a stream of events), `openStream` and `acceptStream` (bytes both ways). Errors are `ConnectError`s with the node's code and message.
- `ipcConnect(path)`: the socket alone; it sends the kolo-ipc version byte and checks the node's.

The generated code is in [rpc/gen](rpc/gen); `npm run generate` makes it again from a kolo-rpc checkout (`KOLO_RPC`, by default next to kolo-ffi). Types are in [rpc/index.d.ts](rpc/index.d.ts).

## Build

Go 1.26, a Node.js that node-gyp supports (22.22.2, 24.15 or 26 and later), and what [node-gyp](https://github.com/nodejs/node-gyp) needs: Python and a C compiler (Xcode's command line tools on macOS, `build-essential` on Linux, and on Windows Visual Studio's C++ build tools for the addon plus a MinGW-w64 compiler with `dlltool` for cgo, such as llvm-mingw):

```sh
npm ci && npm run build && npm test
```

The tests of the `rpc` entry build the `kolo-rpc` command from the kolo-rpc checkout in `KOLO_RPC`, by default next to kolo-ffi.

## License

Licensed under either of the Apache License, Version 2.0 or the MIT license, at your option.
