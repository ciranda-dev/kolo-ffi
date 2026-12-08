# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project follows [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.0] - 2026-12-08

### Added

- The C interface, ABI version 1, built as `libkolo.a` (`-buildmode=c-archive`) and `libkolo.so` or `libkolo.dylib`
  (`-buildmode=c-shared`, with an `@rpath` install name on macOS): a kolo-swarm node (`kolo_node_new`,
  `kolo_node_bootstrap`, `kolo_node_join`, `kolo_node_leave`, `kolo_node_connect`, `kolo_node_next`,
  `kolo_node_close`) and byte streams to its peers (`kolo_node_open_stream`, `kolo_node_accept_stream`,
  `kolo_stream_read`, `kolo_stream_write`, `kolo_stream_close_write`, `kolo_stream_free`), with error codes and
  messages, and handles that are never reused.
- `js/`: `@ciranda-dev/kolo`, the JavaScript package for Node.js 22 or later, a native addon over the C interface
  built with bare-make and cmake-napi: `Node` with promises and an async iterator of events, `Stream` as a `Duplex`.
- The addon closes the nodes and streams of a Worker when it ends, waiting for its calls first, and stays loaded
  when the last Worker that loaded it ends; `Node.close()` destroys its streams without an error.
- `@ciranda-dev/kolo/rpc`: the client of a separate Kolo node, moved here from kolo-rpc's `js/` folder so JavaScript
  has one package. `connect(path)` (formerly `createNodeClient`) returns a Connect client of kolo-rpc's `NodeService`;
  the entry never loads the native addon. A node that closes before its version byte is an error, not a wait.
- `make test`: the task runner that checks Go, the C library (static and shared) and the JavaScript package.
- Windows x64 and arm64: `libkolo.dll` built by cgo with a MinGW-w64 compiler, and the addon, built by clang-cl,
  loads it from its own folder, whatever characters the folder's path has, and throws an error when it is missing;
  `make lib` also writes the import library `build/libkolo.dll.a`. The library and the package are tested on macOS,
  Linux and Windows.
- `npm run test:electron`: the JavaScript tests in Electron's own Node.js, part of `make test`. The package carries
  a prebuilt addon for each platform in `prebuilds/<platform>-<arch>/` (with `libkolo.dll` on Windows), and
  `npm publish` stops while one is missing. On Windows on Arm the Electron app must be arm64: an emulated x64
  Electron hangs loading the Go DLL (golang/go#60996), so `test:electron` skips that one case.

### Fixed

- The C test read the program's stderr with its output, so quic-go's warning about Linux UDP buffers failed it in CI.
