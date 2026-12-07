# REVERSA sync plugin for x64dbg

Connects x64dbg and x32dbg with [REVERSA](https://github.com/MrKniha/reversa): when you step or
click in x64dbg, REVERSA shows the same place with pseudocode and names; renames, comments and
breakpoints from REVERSA appear in x64dbg.

## Install

Copy the plugin into the `plugins` folder next to the debugger (create it if it is missing):

| File | Folder |
|---|---|
| `x64/plugins/reversa_sync.dp64` | `x64dbg\release\x64\plugins\` |
| `x32/plugins/reversa_sync.dp32` | `x64dbg\release\x32\plugins\` |

Restart x64dbg.

## Use

1. In REVERSA open the program and choose **Debugger → Start debugger sync**.
2. Debug the same program in x64dbg. The plugin connects when debugging starts, or use
   **Plugins → REVERSA sync → Connect to REVERSA** (command `rvsync`).

Commands: `rvsync [PORT]`, `rvsyncstop`, `rvpush` (send your labels and comments to REVERSA).

Full guide: [docs/debugger-sync.md](https://github.com/MrKniha/reversa/blob/main/docs/debugger-sync.md).

## License

The plugin source code is MIT (`LICENSE-REVERSA.txt`). The binaries are linked with the x64dbg
plugin SDK, which is GPL-3.0, so this package is distributed under GPL-3.0 (`COPYING-GPL-3.0.txt`).
Source code: https://github.com/MrKniha/reversa/tree/main/integrations/x64dbg
