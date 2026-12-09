// npm publish stops unless prebuilds/ holds exactly every platform's addon, and on Windows the Go library it loads.
import { readdirSync } from 'node:fs'

const platforms = ['darwin-arm64', 'darwin-x64', 'linux-arm64', 'linux-x64', 'win32-arm64', 'win32-x64']
const list = (dir) => readdirSync(dir).sort().join(' ')

if (list('prebuilds') !== platforms.join(' ')) throw new Error(`prebuilds/ must hold exactly: ${platforms.join(' ')}`)
for (const platform of platforms) {
  const want = platform.startsWith('win32') ? 'kolo.node libkolo.dll' : 'kolo.node'
  if (list(`prebuilds/${platform}`) !== want) throw new Error(`prebuilds/${platform} must hold exactly: ${want}`)
}
