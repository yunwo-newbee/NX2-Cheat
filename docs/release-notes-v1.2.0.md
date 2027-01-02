# NX2-Cheat v1.2.0 (2027-01-02)

**English** | [简体中文](https://github.com/yunwo-newbee/NX2-Cheat/blob/main/docs/release-notes-v1.2.0.zh-CN.md)

Major UI and compatibility release: the overlay is now a TalNX2-style right-side popup, every subpage in the **Tools** tab stays inside that popup, TalNX2 `.tnx` trainers are supported with detailed diagnostics and robust address/base handling, and touch positioning works in dynamic-resolution games such as Monster Hunter Wilds. Includes the CE/helper fixes developed since v1.1.1.

## Prerequisite — Tesla / Ultrahand overlay environment (NOT included in this release)

NX2-Cheat is only an overlay + plugin + memory helper. It **cannot be launched by itself**. Before using it, install the Tesla-style overlay environment on the console (it is not in this release zip):

- **nx-ovlloader**: <https://github.com/ppkantorski/nx-ovlloader>
- **Ultrahand Overlay** (the Tesla-style overlay menu / `ovlmenu.ovl`, loads overlays from `/switch/.overlays/`): <https://github.com/ppkantorski/Ultrahand-Overlay>
- Original **Tesla-Menu** project (upstream reference): <https://github.com/WerWolv/Tesla-Menu>

Without this plugin/environment, copying `sf-cheat.ovl` alone does nothing and NX2-Cheat cannot be opened. You also need **kaiHEN 1.0.0** with the `henAddGameModules` plugin API and its `libkaihen` runtime.

## Changes

- **TalNX2-style right-side popup UI**: transparent background, a rounded gradient title bar (page title + `B 返回` pill), a large rounded translucent glass panel, horizontal rounded group tabs, rounded card rows, right-side value pills and switches; touch tap activates on release, touch drag scrolls the list.
- **All Tools subpages moved into the popup** (no more jumping back to the old full-screen Tesla list):
  - CE memory tools: data type, comparison filter, scanning busy page, scan results and result detail
  - Watch & lock: watch list, watch detail, value editing and status
  - Pointer scan: setup, target pick, scanning busy page, chain results and chain detail
  - Adjust cheat values: entry list, TNX/CE detail, value edit, rename, delete and write status
  - Numeric keypad and name editor now use the same popup frame
- **Fixed touch offset on dynamic-resolution games** (e.g. Monster Hunter Wilds): the HID touch output range is fixed at `1920x1080` and mapped to the `1280x720` layout; the popup is forced to the right edge on every show (`ult::layerEdge = 832`) and all popup pages subtract that offset before hit-testing, so taps and drags stay accurate after a resolution change.
- **TalNX2 `.tnx` trainer support**: `.tnx` files in `/switch/sfcheat/cheats/<Content TID>/` are loaded together with `.txt` and `.sfce`; trainer groups, on/off entries and numeric values are shown in the popup, and TNX/CE values can be edited from their rounded value pills.
- **TalNX2 engine reliability and diagnostics** (validated on real hardware with Fire Emblem Fortune's Weave `.tnx` trainers):
  - Detailed `tnxdiag` and `codeio` lines are written to `/switch/sfcheat/logs/overlay.log` when trainers are loaded, enabled, or fail.
  - Pattern scanning skips guard/unmapped pages and the helper's own stack/data area, avoiding read errors and false second matches.
  - Module base selection scores candidate bases against TNX patch/cave/freeze sites and pointer chains, so titles with multiple mappings pick the real main-module base.
  - Freeze entries verify pointer-chain resolution and memory-write results; failures are reported (`err=3/4`) instead of showing a false success.
- **Switch 2 build fixed**: `SWITCH2 := 1` + `make clean && make ounce`, overlay ends with the `ULTR2` signature so Ultrahand accepts it as compatible on Switch 2.
- **Cumulative since v1.1.1**: 10 value types (`u32/u16/u8/f32/f64/u64/s32/s8/s16/s64`), scan/rescan/compare with timeout and 0-result diagnostics, up to 32 watch/lock items with duplicate cleanup and broken-entry cleanup, 1–5 level pointer scan (up to 64 chains), SFCE save/update/delete, CE results added to the cheat list, Chinese/English UI switch in Settings.
- Overlay version **1.2.0**, helper build tag **22** (protocol `SFCHEAT1` v3), plugin unchanged.

## Files (extract to SD card root)

The v1.2.0 package contains only the files changed in this release. The kaiHEN plugin is unchanged from v1.1.1+, so keep your existing `/kaihen/plugins/sfcheat/sfcheat.nso` and do not overwrite it.

| File in zip | SD card path | Action |
| --- | --- | --- |
| `switch/sfcheat/attach/core.nso` | `/switch/sfcheat/attach/core.nso` | Must update — helper build tag 22 |
| `switch/.overlays/sf-cheat.ovl` | `/switch/.overlays/sf-cheat.ovl` | Must update — overlay v1.2.0 |

## Install and open

1. Install **nx-ovlloader + Ultrahand Overlay** first (links above). This release zip does not contain them.
2. Extract `NX2-Cheat-v1.2.0.zip` to the SD card root following the table above, keeping the existing `/kaihen/plugins/sfcheat/sfcheat.nso` from v1.1.1+.
3. Make sure **kaiHEN 1.0.0** is running, then reboot the console or reload HEN so `/switch/.overlays/` is rescanned.
4. Put cheat files into `/switch/sfcheat/cheats/<Content TID>/` (`.txt`, `.sfce` and/or `.tnx`).
5. In-game hold **ZL + ZR + D-Pad Down** to open the Ultrahand menu → **Overlays** → **NX2-Cheat**, or bind a direct hotkey by adding `key_combo = ZL+ZR+DDOWN` under `[sf-cheat.ovl]` in `SD:/config/ultrahand/overlays.ini`.
6. Use touch (tap / drag to scroll) or D-Pad, **A** to confirm, **B** to go back. When no game is running, NX2-Cheat only shows “No game running”.

## SHA-256

- `sf-cheat.ovl` — `51A088BA7619AE70FF6F8AA0608074B80A83DBEB2439D6ECDF5EF3CD92AD0043`
- `core.nso` — `52F184F8A0C08D1D5CAF2FEE27734AACD41923804127F271C598A72702C5BD11`
- `NX2-Cheat-v1.2.0.zip` — `C4438051F78BCF9CF56CA0668F9D179ADC0F690BC00CDF1D17F895D271260A12`

## Credits

- **libultrahand / Ultrahand Overlay** (ppkantorski, based on WerWolv's libtesla): overlay UI framework, Switch 2 VI2 rendering, `/switch/.overlays` loading
- **nx-ovlloader**: loads the overlay into the game process
- **kaiHEN 1.0.0**: `henAddGameModules` HEN plugin API, idle subsdk injection, `libkaihen` runtime
- **libnx / devkitPro (devkitA64)**: Switch homebrew toolchain and system service bindings
- **libounce**: `core.nso` injection/link format and plugin runtime
- **Atmosphère**: `.txt` cheat format and dmnt cheat VM reference

## License

GPL-2.0-only — see [LICENSE](https://github.com/yunwo-newbee/NX2-Cheat/blob/main/LICENSE).
