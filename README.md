# NX2-Cheat v1.1.1

**English** | [简体中文](README.zh-CN.md)

A standalone in-game cheat overlay for Switch 2: an Ultrahand overlay plus a kaiHEN 1.0.0 plugin that injects a small helper module into any 64-bit game launched through a borrowed host. Previously bundled with SeedFusion, now maintained as a separate project.

## Supported cheat types

NX2-Cheat supports two kinds of cheat files loaded directly from the SD card, plus live watch/lock configurations created by the built-in Cheat Engine. All entries are grouped by `[Group Name]` in the UI and are **disabled by default**; they only write to memory after you enable them manually.

| Type | Path / Source | What is supported |
| --- | --- | --- |
| **Atmosphère / Lichii native `.txt`** | `/switch/sfcheat/cheats/<Content TID>/*.txt` (commonly `<BID>.txt`, `cheat_Cheats.txt`) | One hex instruction per line, grouped with `[Group Name]`. Supports common data/pointer instructions: 8/16/32/64-bit memory reads and writes, register load/arithmetic/shift, conditions, loops, and pointer chains (`580F`, `580F1000`, `780F`, `640F`, etc.). Control opcodes such as button conditions and register save/restore are not implemented yet; those entries are marked unsupported. Focused on data/pointer edits; code patches such as `04000000` are not guaranteed to work on Switch 2 execute-only code pages. |
| **SFCE1 `.sfce`** | `/switch/sfcheat/cheats/<Content TID>/ce-slot1..4.sfce` (any `.sfce` in the same folder is also read; old path `/switch/seedswap/cheats/<Content TID>/` is read-only compatible) | Live configurations saved by the NX2-Cheat / SeedFusion Cheat Engine. Uses an `SFCE1` header, `[Group Name]` sections, and `W\|...` records; supports 10 value types, absolute addresses (`ptr=0`), 1–5 level pointer chains (`ptr=1`), optional lock values (`lock=1`), and label groups. Absolute addresses become invalid on the next launch; use pointer chains for cross-session reuse. |
| **In-game CE live configuration** | Saved from the Cheat Engine page after scanning, watching, or pointer scanning | Value scanning supports 10 types and multiple comparison modes; watch/lock supports up to 32 items and can be saved as `.sfce` or per-content-TID `watch-<Content TID>.ini`; pointer scan supports depth 1–5 and max offset `0x100`–`0x10000`, returns up to 64 chains, and lets you inspect, add to watch, and save them. |

**Supported value types (shared by SFCE, CE scan, watch, and pointer scan):**

`u32`, `u16`, `u8`, `f32`, `f64`, `u64`, `s32`, `s8`, `s16`, `s64` (SFCE `type` fields `0`–`9`).

**Loading rules:**

- Cheats are loaded only from the current **Content TID** folder; there is no fallback to the host TID folder. If the folder is missing, the UI shows “No cheat files” and the log records `found=0 no cheat dir`.
- `.txt` and `.sfce` files in the same folder are merged in filename order; protocol text budget is about 23 KB, up to 96 entries and 256 SFCE records.
- The current helper/overlay supports 64-bit games only; 32-bit games are not supported.

## Turning CE results into cheat entries

- In **Cheat Engine → Watch & Lock**, open an item and choose **Add to cheat list…** (the pointer chain detail page has the same button). Type a name on the on-screen keyboard (QWERTY, `A-Z 0-9 _ - .`, up to 40 characters): the entry is written as a normal `[Name]` group into `ce-slot1.sfce`, then the cheat list reloads and switches the new entry on.
- Adding more entries follows the old SFCE rules (`docs/SFCE_FORMAT.md` §6): a new name is **appended** to the end of `ce-slot1.sfce` (existing groups such as `GOLD` stay untouched); an existing name replaces only that group in place. The file is capped at 8192 bytes and is never written half-way.
- On the first open after upgrading, missing `ce-slot*.sfce` / `*.txt` files from the old `/switch/seedswap/cheats/<Content TID>/` folder are copied into `/switch/sfcheat/cheats/<Content TID>/` (the old files stay as they are), so groups that used to disappear come back alongside new ones.
- **Cheat list → Adjust cheat values** lists only CE value entries (`SFCE` `W` records) that have a number to edit: native code cheats and plain on/off switches (lock HP, god mode, infinite ammo, …) are not shown. From there you can **Set value and lock…**, **Rename…** or **Delete** an entry, or convert a code cheat with a resolvable address into an adjustable value entry.
- Both on-screen keyboards (numeric and name) draw their own centred header and key grid inside the content area.
## Quick pointer guide

1. **Search the address** — *Cheat Engine* → pick the data type → **First scan (enter value)** with the current in-game number, change the value in game, then **Rescan** (equal / increased / decreased …) until only a few candidates are left.
2. **Find the pointer** — open a candidate → **Pointer scan for this address**; in *Pointer scan* tap **Start pointer scan**, then **View last pointer chain result**. When the game is still running you can also watch the address directly first.
3. **Add a watch** — pick a chain and use **Add watch (no lock)** or **Add watch and lock current value** (pointer chains are usually added from the chain result page).
4. **Restart the game** — come back to the title screen and re-enter the game; raw addresses go stale, while a valid pointer chain resolves again.
5. **Clean up in Watch & Lock** — broken entries are shown in red: tap **Delete all broken entries (N)**; duplicated addresses: tap **Clean duplicate watches (N)**.
6. **Move it into the cheat list** — open the surviving pointer watch → **Add to cheat list…** → name it on the keyboard. It is appended to `ce-slot1.sfce` as a `[Name]` group and loaded on, so it is available right away in the cheat list page.
## Layout

| SD card path | Purpose |
| --- | --- |
| `/kaihen/plugins/sfcheat/sfcheat.nso` | kaiHEN 1.0.0 plugin. Starts with HEN, calls `henAddGameModules("/switch/sfcheat/attach")`, and injects `core.nso` as an idle subsdk into every 64-bit game (does not write `/kaihen/contents`, consumes no slot files, disappears when the process exits). |
| `/switch/sfcheat/attach/core.nso` | Memory helper. Once injected into the game process, it attaches via `ldr:ro` and talks to the overlay over the `SfLink` protocol (magic `SFCHEAT1` v2, 1200 bytes) to execute native `.txt` and `.sfce` cheats. |
| `/switch/.overlays/sf-cheat.ovl` | Ultrahand overlay (`NX2-Cheat`). Opened in-game to list and toggle cheats for the current content game; when no game is running it only shows “No game running”. |
| `/switch/sfcheat/cheats/<Content TID>/` | Cheat directory: Atmosphère/Lichii-style `.txt` (e.g. `E0F3CCFAF50065AE.txt`) and `.sfce` (`ce-slot1..4.sfce`). Only this directory is read; the old `/switch/seedswap/cheats/<TID>/` path is read-only compatible. |
| `/switch/sfcheat/state/active.ini` | Current host → content mapping, format `<Host TID>=<Content TID>`; also reads `active.<Host TID>=<Content TID>` from `/switch/seedswap/state.ini`. |
| `/switch/sfcheat/state/enabled.ini` | Toggle state (`<Content TID> <sessionId> <lo> <hi>`). |
| `/switch/sfcheat/cache/sfcheat-<tid>.txt` | Process pid/address cache (`pid addr`) to speed up the next connection. |
| `/switch/sfcheat/logs/` | `overlay.log`, `plugin.log` (for troubleshooting; safe to delete). |

## Install

1. Extract the release package to the SD card root following the paths above:
   - `kaihen/plugins/sfcheat/sfcheat.nso`
   - `switch/sfcheat/attach/core.nso`
   - `switch/.overlays/sf-cheat.ovl`
2. The console must already be running **kaiHEN 1.0.0** (with the `henAddGameModules` plugin API). The `kaiHEN-1.0.0-nx2fork-USB-main-paths.zip` (nx2-flow fork USB dual-main build with `/kaihen/bin/hen/main` and `/kaihen/bin/ro/main`) attached to the SeedFusion release page is that version: <https://github.com/yunwo-newbee/SeedFusion/releases>
3. Reboot the console and start HEN again (or confirm **NX2-Cheat** appears in Ultrahand's Overlays list).
4. Put cheat files into `/switch/sfcheat/cheats/<Content TID>/`.
5. Launch the content game through its host, open **NX2-Cheat** from Ultrahand, confirm it shows “Host / Content / Helper connected”, then toggle entries one by one.

Uninstall: delete the three files above. After the plugin stops, games launched later will no longer receive `core.nso`; already running games recover when they exit.

## Hotkey

NX2-Cheat is an Ultrahand (libultrahand + nx-ovlloader) overlay and has no separate hotkey of its own; it follows Ultrahand's hotkey:

1. **Default**: hold **ZL + ZR + D-Pad Down (↓ / DDOWN)** in-game to open the Ultrahand menu → switch to **Overlays** → select **NX2-Cheat** (`sf-cheat.ovl`) to enter the NX2-Cheat UI.
   - This is libultrahand's default `ZL+ZR+DDOWN`; if you changed Ultrahand's combo, use `key_combo = ...` under `[ultrahand]` in `SD:/config/ultrahand/config.ini` (legacy Tesla fallback: `[tesla]` in `SD:/config/tesla/config.ini`).
   - If the combo does not open Ultrahand: make sure nx-ovlloader is running and `/switch/.overlays/` contains `ovlmenu.ovl` and `sf-cheat.ovl`; after replacing files, reboot the console or reload HEN.
2. **Bind a direct hotkey**: edit `SD:/config/ultrahand/overlays.ini`, add `key_combo = <combo>` under `[sf-cheat.ovl]`, for example `key_combo = ZL+ZR+DDOWN`. Join button names with `+`: `A` `B` `X` `Y` `L` `R` `ZL` `ZR` `LS` `RS` `PLUS` `MINUS` `DUP` `DDOWN` `DLEFT` `DRIGHT` `SL` `SR`. Save and reboot (or reload HEN), then press the combo in-game to open NX2-Cheat directly without going through the Overlays list.
3. **While open**: use touch (tap/drag to scroll) or D-Pad/stick to move focus, **A** to toggle/confirm, **B** to go back/close; closing returns to the game.
4. **When no game is running**, opening it only shows “No game running”. This is normal; the helper is not connected outside a game.

> After installing or replacing `sf-cheat.ovl` for the first time, reboot once (or reload HEN) so nx-ovlloader rescans `/switch/.overlays` and **NX2-Cheat** appears in the list.

## Build

Requires devkitPro (devkitA64 + Switch 2 toolchain), libnx, and libounce; the overlay also needs libultrahand, and the plugin needs the kaiHEN 1.0.0 `libkaihen` source/static library.

- **plugin**: `cd plugin && make` → `sfcheat.nso` (`KAIHEN` points to the kaiHEN 1.0.0 source tree; link with `-lkaihen_plugin -lounce_core`, then convert with `elf2nso`).
- **helper**: `cd helper && make` → `build/sfcheat-helper.nso` (rename to `core.nso`); linker script `attach.ld`, entry point `SfHelperInit`.
- **overlay**: `cd overlay && make ounce` → `sf-cheat.ovl` (with the Ultrahand `ULTR2` signature); `KAIHEN_SRC` in `Makefile` points to the kaiHEN 1.0.0 source tree.

## Status (v1.1.1)

- Reads and executes Atmosphère/Lichii native `.txt` and SFCE1 `.sfce` cheats, with value edits, pointer chains, and per-group toggles.
- Built-in Cheat Engine supports value scanning/rescan/compare for 10 types, up to 32 watch/lock items, 1–5 level pointer scanning (up to 64 chains), and SFCE save/update/delete/group management.
- CE results can be turned into cheat entries: watch items and pointer chains offer “Add to cheat list…”, and “Adjust cheat values” can re-value, rename or delete CE value entries (entries without an editable number are not listed).
- The watch list marks stale entries in red and offers “Delete all stale entries”; before a pointer scan it checks whether the target address is still readable, avoiding scans against stale absolute addresses from a previous session.
- Pointer anchor scanning covers static module memory across the process, including large main modules; it now stops a phase at the end of the valid address space instead of walking 256 TB of unmapped VA, which caused timeouts. Legacy `.sfce` “module index” anchors may still fail to resolve when a game's module table changes (partial compatibility).
- Known limitations: 32-bit games are unsupported; `04000000` code patches on Switch 2 execute-only code pages are not guaranteed to work; control opcodes such as button conditions and register save/restore in Atmosphère/Lichii cheats are not implemented. See `docs/CHEAT_GUIDE.md` and `docs/SFCE_FORMAT.md` (currently in Chinese).

## Credits

NX2-Cheat is built on the following open-source projects and community work. Thanks to all their authors:

- **libultrahand / Ultrahand Overlay** ([ppkantorski](https://github.com/ppkantorski/libultrahand), based on WerWolv's [libtesla](https://github.com/WerWolv/libtesla)) — overlay UI framework, Switch 2 VI2 rendering, and `/switch/.overlays` loading (GPL-2.0).
- **nx-ovlloader** (WerWolv's original, maintained by ppkantorski for Ultrahand / Switch 2) — loads Ultrahand overlays into the game process; required for NX2-Cheat to open.
- **kaiHEN 1.0.0** (kaiHEN / OunceHEN contributors) — HEN plugin API `henAddGameModules`, idle subsdk injection, and `libkaihen` runtime (GPL-2.0); `/kaihen/plugins/sfcheat/sfcheat.nso` runs on it.
- **libnx / devkitPro (devkitA64)** — Switch homebrew toolchain and system service bindings.
- **libounce** ([ouncebrew](https://github.com/ouncebrew/ounce-devkit)) — injection/link format for `core.nso` and the plugin runtime library.
- **Atmosphère** (Atmosphère-NX team) — reference implementation for the in-game cheat `.txt` format and the dmnt cheat VM (`580F0000` and related opcode semantics).

## License

GPL-2.0-only; see `LICENSE`. libultrahand, kaiHEN, Atmosphère, and other upstream projects belong to their respective authors; this project runs as an independent plugin/overlay on top of them and complies with their licenses.
