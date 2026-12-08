// Runs the package's tests in the Node.js that Electron carries, the runtime of its main process.
import { spawnSync } from 'node:child_process'
import { readdirSync } from 'node:fs'
import { createRequire } from 'node:module'

// The emulated process reports AMD64; the machine's own architecture stays in the system environment.
const nativeArm64 = () => /\bARM64\b/.test(spawnSync('reg', ['query', 'HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment', '/v', 'PROCESSOR_ARCHITECTURE'], { encoding: 'utf8' }).stdout ?? '')

if (process.platform === 'win32' && process.arch === 'x64' && nativeArm64()) {
  console.log('skipped: on Windows on Arm the Electron app must be arm64, since an emulated x64 Electron hangs loading the Go DLL (golang/go#60996)')
  process.exit(0)
}

const electron = createRequire(import.meta.url)('electron')
const tests = readdirSync('test').filter((f) => f.endsWith('.test.js')).map((f) => `test/${f}`)
const run = spawnSync(electron, ['--test', ...tests], { stdio: 'inherit', env: { ...process.env, ELECTRON_RUN_AS_NODE: '1' } })
if (run.error) console.error(`cannot start Electron: ${run.error.message}`)
process.exit(run.status ?? 1)
