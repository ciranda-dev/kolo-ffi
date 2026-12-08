// npm publish stops unless every platform's addon is in the package, and on Windows the Go library the addon loads.
import { accessSync } from 'node:fs'

for (const platform of ['darwin-arm64', 'darwin-x64', 'linux-arm64', 'linux-x64', 'win32-arm64', 'win32-x64']) {
  accessSync(`prebuilds/${platform}/ciranda-dev__kolo.node`)
  if (platform.startsWith('win32')) accessSync(`prebuilds/${platform}/ciranda-dev__kolo/libkolo.dll`)
}
