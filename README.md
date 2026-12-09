# kolo-ffi

Kolo for languages other than Go: a small, stable C interface built from the Go libraries, and a package per language on top of it.

[![status: experimental](https://img.shields.io/badge/status-experimental-orange)](#status)
[![license: MIT OR Apache-2.0](https://img.shields.io/badge/license-MIT%20OR%20Apache--2.0-blue)](#license)
[![go: 1.26+](https://img.shields.io/badge/go-1.26%2B-00ADD8)](go.mod)

## What it is

The Kolo libraries are Go. kolo-ffi builds them into a C library, `libkolo`, with `go build -buildmode=c-archive` (static) or `-buildmode=c-shared` (shared); cgo writes its header, `libkolo.h`. Each language then gets a thin package over that library, in its own folder, the way [iroh-ffi](https://github.com/n0-computer/iroh-ffi) keeps the bindings of every language in one repository:

| Folder | Language | Package | State |
|---|---|---|---|
| [.](export.go) | C | `libkolo.a`, `libkolo.so` / `libkolo.dylib` / `libkolo.dll`, `libkolo.h` | works |
| [js/](js/) | JavaScript | [`@ciranda/kolo`](https://www.npmjs.com/package/@ciranda/kolo) on npm: a native Node.js addon, and `@ciranda/kolo/rpc`, the client of a separate node | works |
| | Python, Swift, Kotlin | | later |

A program that would rather run Kolo as a separate process, or a server-side language with no native package, uses [kolo-rpc](https://github.com/ciranda-dev/kolo-rpc) over [kolo-ipc](https://github.com/ciranda-dev/kolo-ipc) instead. In JavaScript that client is the `@ciranda/kolo/rpc` entry of the same package.

The interface carries a [kolo-swarm](https://github.com/ciranda-dev/kolo-swarm) node: open it, join topics, connect to a key, read its events, and open and accept byte streams to its peers. Kolo's API is pull based (the swarm hands out events with `Next`), so nothing calls back into C: a call that waits blocks the thread that made it, and closing the node or freeing the stream ends it.

## Build

Go 1.26 and a C compiler:

```sh
make lib      # build/libkolo.a, build/libkolo.{so,dylib,dll}, build/libkolo.h (and build/libkolo.dll.a on Windows)
make test     # Go and C tests, then the JavaScript package
```

`make test` is the task runner of every language: each new folder adds its own target. The tests of `@ciranda/kolo/rpc` build the `kolo-rpc` command from a [kolo-rpc](https://github.com/ciranda-dev/kolo-rpc) checkout next to kolo-ffi (or in `KOLO_RPC`).

## C

```c
#include "libkolo.h"

uint8_t topic[32]; // for example the SHA-256 of the application's name
kolo_node n;
char *err = NULL;
if (kolo_node_new("0.0.0.0:0", "node.key", NULL, &n, &err) != KOLO_OK) {
	fprintf(stderr, "%s\n", err);
	kolo_free(err);
	return 1;
}
kolo_node_bootstrap(n, NULL);
kolo_node_join(n, topic, 1, 1, 0, NULL);

kolo_event ev;
while (kolo_node_next(n, &ev, NULL) == KOLO_OK) {
	if (ev.kind == KOLO_EVENT_CONNECTED) {
		kolo_stream s;
		kolo_node_open_stream(n, ev.public_key, &s, NULL);
		kolo_stream_write(s, "hello", 5, NULL);
		kolo_stream_close_write(s, NULL);
		kolo_stream_free(s);
	}
	kolo_event_clear(&ev);
}
kolo_node_close(n);
```

[testdata/basic.c](testdata/basic.c) is a complete program, run by the tests against both libraries. Link the static library with `-framework CoreFoundation -framework Security` on macOS and `-lpthread` on Linux. On Windows, cgo needs a MinGW-w64 compiler, such as [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (`CC=x86_64-w64-mingw32-clang`), and a program links the DLL through an import library: build it with `-ldflags=-extldflags=-Wl,--out-implib,<absolute path>/libkolo.dll.a`, as `make lib` and the tests do (the linker runs in a temporary folder, so a relative path fails).

| Function | What it does |
|---|---|
| `kolo_abi_version()` | The interface's version, 1; it changes when a function or a type changes. |
| `kolo_node_new(listen, identity, bootstrap, &node, &err)` | Opens a node on a UDP address (IPv4), as the key in `identity` (a file, created with mode 0600 when missing, or on Windows with its folder's access rules; NULL for a new key), with entry nodes `host:port,...` (NULL for the public network). |
| `kolo_node_bootstrap(node, &err)` | Joins the network of the entry nodes, within 30 seconds. |
| `kolo_node_public_key(node, key)`, `kolo_node_addr(node)` | The node's 32-byte key, and its UDP address (free it with `kolo_free`). |
| `kolo_node_join(node, topic, announce, lookup, max_peers, &err)`, `kolo_node_leave(node, topic)` | Announce or look up a 32-byte topic, or stop. |
| `kolo_node_connect(node, topic, key, addr, from, &err)` | Dials a key at an address and returns once connected. |
| `kolo_node_next(node, &ev, &err)`, `kolo_event_clear(&ev)` | Waits for the next event: found, connected, unreachable, lost, relay changed. |
| `kolo_node_open_stream(node, key, &s, &err)`, `kolo_node_accept_stream(node, key, &s, &err)` | Opens a stream to a connected peer, or waits for the next one it opens. A peer counts as connected once `kolo_node_next` returned its `KOLO_EVENT_CONNECTED`. |
| `kolo_stream_read(s, buf, len, &n, &err)`, `kolo_stream_write(s, buf, len, &err)` | Reads (`KOLO_EOF` at the end) and writes bytes. |
| `kolo_stream_close_write(s, &err)`, `kolo_stream_free(s)` | Ends the send side; frees the stream, resetting it if it was not ended. |
| `kolo_node_close(node)` | Closes the node; calls waiting on it return `KOLO_ERR_CLOSED`. |

Every call returns `KOLO_OK`, `KOLO_EOF` or a negative `KOLO_ERR_` code (`INVALID`, `CLOSED`, `NOT_CONNECTED`, `DUPLICATE`, `REFUSED`, `LOST`, `TIMEOUT`, `OTHER`). When `err` is not NULL, a failed call sets it to a message to free with `kolo_free`. Nodes and streams are numbers, never reused: a closed or freed one gives `KOLO_ERR_CLOSED`, never another object. All calls are safe from any thread.

## JavaScript

`@ciranda/kolo` is the one JavaScript package, with two entries: `@ciranda/kolo` runs Kolo inside the program (most apps), and `@ciranda/kolo/rpc` is the client of a separate node, for several programs that share one node or a program that must not load a native addon. [js/README.md](js/README.md) shows both.

```sh
npm install @ciranda/kolo
```

```js
import { createHash } from "node:crypto";
import { Node } from "@ciranda/kolo";

const node = await Node.open({ identity: "node.key" });
await node.bootstrap();
const topic = createHash("sha256").update("my app").digest();
await node.join(topic);

for await (const ev of node) {
  if (ev.kind !== "connected") continue;
  const stream = await node.openStream(ev.publicKey);
  stream.end("hello");
}
```

`Node` has the calls of the C interface as promises (`next()` resolves `null` once the node is closed, and the node is an async iterator of its events), and a `Stream` is a Node.js `Duplex`: `end()` ends the send side, `destroy()` resets it. `close()` destroys the node's streams without an error; a stream whose peer goes away fails with `KOLO_ERR_LOST`. Errors carry the `KOLO_ERR_` name in `code`. Types are in [js/index.d.ts](js/index.d.ts).

The addon is built with [node-gyp](https://github.com/nodejs/node-gyp), Node.js's tool for native addons. Building it needs Go 1.26, a Node.js that node-gyp supports (22.22.2, 24.15 or 26 and later), and what node-gyp needs: Python and a C compiler (Xcode's command line tools on macOS, `build-essential` on Linux, and on Windows Visual Studio's C++ build tools for the addon plus a MinGW-w64 compiler with `dlltool` for cgo, such as llvm-mingw):

```sh
cd js && npm ci && npm run build && npm test
npm run test:electron   # the same tests in the Node.js that Electron carries
```

`npm run build` writes the addon of the machine it runs on to `js/prebuilds/<platform>-<arch>/`. The npm package carries one for each platform of the table below, so installing it needs no compiler: a release gathers the six folders, and `npm publish` stops while one is missing. On Windows the folder also holds `libkolo.dll`, the Go library the addon loads when it starts: keep it next to `kolo.node` when you package an app, or loading the package throws `kolo: cannot load libkolo.dll`.

## Support

| Platform | C library | JavaScript |
|---|---|---|
| macOS arm64 and x64 | tested | tested |
| Linux x64 | tested, and in CI | tested, and in CI |
| Linux arm64 | tested | tested |
| Windows x64 and arm64 | tested, and in CI on x64 | tested, and in CI on x64 |
| Electron 45 | | tested on macOS, Linux and Windows arm64, in Electron's own Node.js (`npm run test:electron`), and in CI on Linux x64 and Windows x64; on Windows on Arm the Electron app must be arm64, since an emulated x64 Electron hangs loading the Go DLL ([golang/go#60996](https://github.com/golang/go/issues/60996)) |
| iOS, Android | | later, with Swift and Kotlin |

## Limits

- **One Go runtime per process.** The Go runtime starts when the library loads and cannot be unloaded; a second copy of the library in the same process is not supported. The addon keeps itself loaded (`RTLD_NODELETE`, or a pinned module on Windows), since Node.js unloads an addon when the last Worker that loaded it ends.
- **A thread per waiting JavaScript call.** `next`, `acceptStream` and a read can wait for ever, so each runs on its own thread instead of libuv's pool of four.
- **Workers.** When a Worker ends, the nodes and streams it opened are closed and its waiting calls end before it goes.
- **Pending calls keep the process alive**, as an open socket does: close the node, or destroy the stream, to let it exit. A `Node` that is garbage-collected without `close()` is closed then.
- **Signals on macOS.** At start, Go adds `SA_ONSTACK` to the handlers already installed for SIGINT and SIGTERM, and macOS drops their `SA_RESETHAND` on the way, so Node.js would no longer exit on Ctrl-C. The addon puts the flag back on Node's handler.
- **macOS 13 or later.** The prebuilt addons are built with Go 1.27, which runs on macOS 13 (Ventura) and later.
- **Size.** The addon is about 8.5 MB on macOS arm64, mostly the Go runtime and the Kolo libraries.
- **The surface is small on purpose:** a swarm and its streams. kolo-sync, kolo-files and the rest come when a consumer needs them.

## Documentation

- [Limits](docs/limits.md): every bound with its value and reason.
- [Kolo documentation](https://docs.kolo.ciranda.dev/libraries/kolo-ffi/): the same in English, Spanish and Portuguese, with the rest of the stack.

## Status

Experimental. The C interface and the JavaScript API may change before v1.0.0; `kolo_abi_version` tells which one a library carries.

## License

Licensed under either of the [Apache License, Version 2.0](LICENSE) or the [MIT license](LICENSE-MIT), at your option.
