# Debugger sync (x64dbg and GDB)

REVERSA can work side by side with a debugger. When the program stops in the debugger, REVERSA
jumps to the same function, so you see the pseudocode, names and cross-references of the place
you are debugging. Names and comments you add in one tool show up in the other.

| | Windows | Linux |
|---|---|---|
| Debugger | [x64dbg](https://x64dbg.com) (x64dbg and x32dbg) | GDB |
| How | the REVERSA sync plugin | `reversa gdb PROGRAM` |
| Debugger → REVERSA | cursor, labels and comments (on request) | where the program stopped |
| REVERSA → debugger | cursor, renames, comments, breakpoints | breakpoints |

REVERSA itself still never runs the analysed file. The debugger does, when you tell it to. Debug
suspicious programs only in an isolated virtual machine (see [safety.md](safety.md)).

## Start the sync in REVERSA

1. Open the file in REVERSA and wait for the analysis.
2. Choose **Debugger → Start debugger sync**. The status bar shows
   *Debugger sync: waiting on port 47100*.
3. Connect a debugger (below). The status bar then shows its name, for example *Debugger sync: x64dbg*.

REVERSA listens only on 127.0.0.1 (this computer), and only while the sync is on. Choose the same
menu item again to stop it.

## Windows: x64dbg

Install the plugin once:

1. Download `reversa-x64dbg-plugin.zip` from the
   [latest release](https://github.com/MrKniha/reversa/releases/latest).
2. Copy `x64/plugins/reversa_sync.dp64` to `x64dbg\release\x64\plugins\` and
   `x32/plugins/reversa_sync.dp32` to `x64dbg\release\x32\plugins\` (create the `plugins`
   folder if it is missing).
3. Restart x64dbg. The log shows the plugin loading, and the **Plugins** menu has **REVERSA sync**.

Use it:

1. Start the sync in REVERSA, then open the same program in x64dbg. The plugin connects by
   itself when debugging starts. If REVERSA was started later, choose
   **Plugins → REVERSA sync → Connect to REVERSA** or type `rvsync` in the command bar.
2. Click around in the x64dbg disassembly or step through the code: REVERSA follows.
3. Navigate in REVERSA: x64dbg follows (while the program is being debugged).
4. Rename a function or add a comment in REVERSA: x64dbg gets the label or comment.
5. **Debugger → Set breakpoint in debugger** (F2) in REVERSA sets a breakpoint in x64dbg at
   the current address.
6. **Send my labels and comments to REVERSA** (or `rvpush`) sends the labels and comments you
   typed in x64dbg. Automatic ones from symbols are not sent.

Commands: `rvsync [PORT]` connects, `rvsyncstop` disconnects, `rvpush` sends your labels and comments.

## Linux: GDB

`reversa gdb` starts GDB with the sync. It is part of REVERSA, written in C++, and needs no GDB
Python scripts.

```bash
reversa gdb ./program            # instead of: gdb ./program
reversa gdb -p 1234              # attach to a running process
reversa gdb --port 47200 ./prog  # another port
```

You use GDB as usual. Every time the program stops (breakpoint, step, Ctrl+C), REVERSA jumps to
the same address. **Debugger → Set breakpoint in debugger** (F2) in REVERSA adds a breakpoint in GDB.
GDB has no labels or comments, so names and comments stay in REVERSA.

How it works: the bridge gives GDB a second, machine-readable interface on a pseudo-terminal
(`new-ui mi3`, GDB 7.12 or newer) and reads the stops from there. The load address of the program
comes from `/proc/PID/maps`, so PIE programs work too. With a remote target (`target remote`)
the address is sent as it is, which is correct for programs that are not PIE.

## Only the analysed file is synced

Both sides send addresses as *module + offset from the module's start* (RVA). REVERSA reacts only
to addresses in the file it has open (the file name is compared without case). Stops inside
libraries such as `kernel32.dll` or `libc.so.6` are ignored, so step out to your code.

Names follow REVERSA's rules (letters, digits and `_ . $ @ :`). A label from x64dbg with other
characters is refused, and REVERSA shows why in the status bar.

## Protocol

TCP on 127.0.0.1:47100, one JSON object per line. Other debuggers can use it too; see
[`src/sync/sync.hpp`](../src/sync/sync.hpp).

```json
{"type":"hello","text":"x64dbg"}
{"type":"goto","module":"login.exe","rva":4096}
{"type":"name","module":"login.exe","rva":4096,"text":"check_password"}
{"type":"comment","module":"login.exe","rva":4100,"text":"compares the key"}
{"type":"breakpoint","module":"login.exe","rva":4096,"va":4198400}
```

## Building the x64dbg plugin

The plugin needs the plugin SDK from an x64dbg release (the `pluginsdk` folder) and Visual Studio:

```bat
cmake -S integrations/x64dbg -B build-x64dbg -A x64   -DX64DBG_SDK=C:/x64dbg/pluginsdk
cmake --build build-x64dbg --config Release
cmake -S integrations/x64dbg -B build-x32dbg -A Win32 -DX64DBG_SDK=C:/x64dbg/pluginsdk
cmake --build build-x32dbg --config Release
```

CI builds both from a pinned x64dbg release and publishes `reversa-x64dbg-plugin.zip` with every release.

## License

The sync code is MIT, like the rest of REVERSA. The x64dbg plugin binaries are linked with the
x64dbg plugin SDK (GPL-3.0), so `reversa-x64dbg-plugin.zip` is distributed under GPL-3.0; its
complete source code is in this repository. REVERSA itself does not include or link any x64dbg
or GDB code: they talk over the socket.
