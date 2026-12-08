{
  "variables": {
    "macos_min": "13.0"
  },
  "targets": [
    {
      "target_name": "kolo",
      "sources": ["binding.c"],
      "defines": ["NAPI_VERSION=8"],
      "include_dirs": ["<(PRODUCT_DIR)"],
      "actions": [
        {
          "action_name": "libkolo",
          "inputs": ["build-libkolo.js", "<!@(node build-libkolo.js --inputs)"],
          "conditions": [
            ["OS=='win'", {"outputs": ["<(PRODUCT_DIR)/libkolo.dll", "<(PRODUCT_DIR)/libkolo.lib", "<(PRODUCT_DIR)/libkolo.h"]}, {"outputs": ["<(PRODUCT_DIR)/libkolo.a", "<(PRODUCT_DIR)/libkolo.h"]}]
          ],
          # Named, because gyp's MSVS generator rewrites a bare argument as a path; the "." keeps MSBuild's $(OutDir),
          # which ends in a backslash, from escaping the closing quote.
          "action": ["node", "build-libkolo.js", "--os=<(OS)", "--arch=<(target_arch)", "--out=<(PRODUCT_DIR)/.", "--macos-min=<(macos_min)"]
        }
      ],
      "conditions": [
        ["OS=='mac'", {
          "libraries": ["<(PRODUCT_DIR)/libkolo.a", "-framework CoreFoundation", "-framework Security"],
          "xcode_settings": {"MACOSX_DEPLOYMENT_TARGET": "<(macos_min)"}
        }],
        ["OS=='linux'", {
          "libraries": ["<(PRODUCT_DIR)/libkolo.a", "-lpthread"]
        }],
        ["OS=='win'", {
          "libraries": ["<(PRODUCT_DIR)/libkolo.lib"],
          "msvs_settings": {"VCLinkerTool": {"DelayLoadDLLs": ["libkolo.dll"]}}
        }]
      ]
    },
    {
      "target_name": "prebuild",
      "type": "none",
      "dependencies": ["kolo"],
      "conditions": [
        ["OS=='mac'", {"copies": [{"destination": "prebuilds/darwin-<(target_arch)", "files": ["<(PRODUCT_DIR)/kolo.node"]}]}],
        ["OS=='linux'", {"copies": [{"destination": "prebuilds/linux-<(target_arch)", "files": ["<(PRODUCT_DIR)/kolo.node"]}]}],
        ["OS=='win'", {"copies": [{"destination": "prebuilds/win32-<(target_arch)", "files": ["<(PRODUCT_DIR)/kolo.node", "<(PRODUCT_DIR)/libkolo.dll"]}]}]
      ]
    }
  ]
}
