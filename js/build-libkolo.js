// The Go half of binding.gyp: libkolo as a static archive, or on Windows, where cgo needs MinGW and the addon is
// built by MSVC, as a DLL with an import library. With --inputs it prints the files the build depends on.
import { spawnSync } from 'node:child_process'
import { readdirSync } from 'node:fs'
import path from 'node:path'
import { parseArgs } from 'node:util'

const root = path.join(import.meta.dirname, '..')

const { values: opt } = parseArgs({
  options: { inputs: { type: 'boolean' }, os: { type: 'string' }, arch: { type: 'string' }, out: { type: 'string' }, 'macos-min': { type: 'string' } }
})

if (opt.inputs) {
  // Relative and with forward slashes: gyp splits this output like a shell, at spaces and backslashes.
  const go = readdirSync(root).filter((f) => f.endsWith('.go') && !f.endsWith('_test.go'))
  console.log(['go.mod', 'go.sum', ...go].map((f) => `../${f}`).join('\n'))
  process.exit(0)
}

const { out, 'macos-min': macosMin } = opt
const goos = { mac: 'darwin', linux: 'linux', win: 'windows' }[opt.os]
const goarch = { x64: 'amd64', arm64: 'arm64' }[opt.arch]
if (!goos || !goarch || !out) {
  console.error(`build-libkolo: no Go target for --os=${opt.os} --arch=${opt.arch} --out=${out}`)
  process.exit(1)
}

const env = { ...process.env, CGO_ENABLED: '1', GOOS: goos, GOARCH: goarch }
if (goos === 'darwin') {
  env.CGO_CFLAGS = `-O2 -g -mmacosx-version-min=${macosMin}`
  env.CGO_LDFLAGS = `-mmacosx-version-min=${macosMin}`
}
const fail = (msg) => {
  console.error(`build-libkolo: ${msg}`)
  process.exit(1)
}
const run = (cmd, args) => {
  const { status, error } = spawnSync(cmd, args, { cwd: root, env, stdio: 'inherit' })
  if (error) fail(`cannot run ${cmd}: ${error.message}`)
  if (status !== 0) process.exit(status ?? 1)
}

if (goos === 'windows') {
  const mingw = goarch === 'amd64' ? 'x86_64-w64-mingw32' : 'aarch64-w64-mingw32'
  env.CC ??= spawnSync(`${mingw}-clang`, ['--version']).error ? `${mingw}-gcc` : `${mingw}-clang`
  const dlltool = `${mingw}-dlltool`
  if (spawnSync(dlltool, ['--version']).error) fail(`${dlltool} is not on PATH; llvm-mingw has it`)
  const def = path.resolve(out, 'libkolo.def')
  // Quoted for the go command and again for the linker, so a folder with spaces stays one argument.
  run('go', ['build', '-buildmode=c-shared', '-trimpath', `-ldflags=-extldflags '"-Wl,--output-def,${def}"'`, '-o', path.resolve(out, 'libkolo.dll'), '.'])
  // The linker's .def file has no LIBRARY line, so the DLL's name is given here, or the addon imports a nameless DLL.
  run(dlltool, ['-D', 'libkolo.dll', '-d', def, '-l', path.resolve(out, 'libkolo.lib')])
} else {
  run('go', ['build', '-buildmode=c-archive', '-trimpath', '-o', path.resolve(out, 'libkolo.a'), '.'])
}
