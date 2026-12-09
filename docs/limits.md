# Limits

Every bound of kolo-ffi, with the reason for it.

| Limit | Value | Why |
|---|---|---|
| ABI version | 1, returned by `kolo_abi_version`; the JavaScript package refuses an addon of another version | Compatibility: a program finds out at once that it loaded a library built for another interface |
| Go runtime | one per process: it starts when the library loads and cannot be unloaded, and a second copy of the library in the same process is not supported. The addon keeps itself loaded (`RTLD_NODELETE`, or a pinned module on Windows) | Platform: Go has no way to stop its runtime |
| Waiting calls | every call that can block runs on a thread of its own, not on libuv's pool of four | Correctness: `next`, `acceptStream` and a read may wait for ever, and four of them would block every other task of the pool |
| Stream reads (JavaScript) | 64 KiB by default, at most 1 MiB per read | Memory: a bounded buffer per stream |
| Pending calls | keep the Node.js process alive until the node is closed or the stream destroyed; a `Node` garbage-collected without `close()` is closed then | Correctness: the same rule as an open socket |
| Workers | the nodes and streams a Worker opened are closed, and its waiting calls end, before the Worker goes | Correctness: nothing the Worker owns outlives it |
| Signals on macOS | the addon puts `SA_RESETHAND` back on Node.js's SIGINT and SIGTERM handlers after Go adds `SA_ONSTACK` | Platform: macOS drops the flag, and Ctrl-C would no longer end the process |
| Windows | `libkolo.dll` lives next to the addon, `kolo.node`, and is loaded from there; without it, loading the package throws `kolo: cannot load libkolo.dll` | Platform: cgo needs MinGW, the addon is built by MSVC, so the Go library is a separate DLL |
| Windows on Arm | the Electron app must be arm64: an emulated x64 Electron hangs loading the Go DLL ([golang/go#60996](https://github.com/golang/go/issues/60996)) | Platform: x64 emulation and Control Flow Guard in the host process |
| macOS | 13 (Ventura) or later | Platform: the prebuilt addons are built with Go 1.27, which runs on macOS 13 and later |
| Node.js | 22 or later, or Electron's own Node.js; the addon uses Node-API 8 | Platform: the oldest Node.js line still maintained |
| Size | about 8.5 MB for the addon on macOS arm64 | The Go runtime and the Kolo libraries it carries |
| Surface | a swarm and its streams | Scope: kolo-sync, kolo-files and the rest come when a consumer needs them |

The [Kolo documentation](https://docs.kolo.ciranda.dev/libraries/kolo-ffi/) has the same limits with examples.
