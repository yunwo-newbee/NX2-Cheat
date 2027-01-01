# NX2-Cheat v1.1.1 (2027-01-01)

**English** | [简体中文](https://github.com/yunwo-newbee/NX2-Cheat/blob/main/docs/release-notes-v1.1.1.zh-CN.md)

Bug-fix release for cheat detection and Cheat Engine scanning. Includes all features from v1.1.0.

## Changes

- **Fixed cheat files not loading in The Legend of Zelda: Ocarina of Time / some host launches**: the overlay now logs "attach missing" and "helper core link missing" separately and scans all readable code/module regions (CodeStatic, CodeMutable, ModuleCodeStatic, ModuleCodeMutable, CodeReadOnly, CodeWritable, up to 64 MB, with query-failure skipping and read-error tolerance) instead of only three region types and stopping at the first query failure. The log records the scanned regions, candidates, bytes and timing.
- **Fixed Monster Hunter Wilds (and other large games) CE first scan returning 0 results / timing out**: the helper now reads memory in 8-byte aligned bulk chunks (`u64` reads producing 2×u32 / 4×u16 / 8×u8) instead of scanning byte by byte, and records scanned bytes, regions, elapsed time, truncation and query errors. The overlay raises the scan/next-scan timeout so large games finish instead of being mistaken for "0 results", and distinguishes timeout, zero results, truncated scan and missing link in the UI, showing scanned MB / regions / seconds.
- Overlay version **1.1.1**, helper build tag **17**.
- Unchanged: `kaihen/plugins/sfcheat/sfcheat.nso` (same as v1.1.0).

## Files (extract to SD card root)

| File | SD card path |
| --- | --- |
| `sfcheat.nso` | `/kaihen/plugins/sfcheat/sfcheat.nso` (unchanged) |
| `core.nso` | `/switch/sfcheat/attach/core.nso` (must update) |
| `sf-cheat.ovl` | `/switch/.overlays/sf-cheat.ovl` (must update) |

Requires kaiHEN 1.0.0 (`henAddGameModules` plugin API). After replacing files, reboot the console or reload HEN once.

SHA-256:

- `sf-cheat.ovl` — `6B808A3FBF295A5A6A6ACE199DB40E91B1170EF2B23173077DA2624A30F57E7F`
- `core.nso` — `286E06C8B741C5DC70245FE1AE7AB51306F8140496A74F357E55FACF016B9002`
- `sfcheat.nso` — `786D6727AC44FE394D7D64A4701A310936BE70D8B81181985011515144726851`

## Credits

- **libultrahand / Ultrahand Overlay** (ppkantorski, based on WerWolv's libtesla): overlay UI framework, Switch 2 VI2 rendering, `/switch/.overlays` loading
- **nx-ovlloader**: loads the overlay into the game process
- **kaiHEN 1.0.0**: `henAddGameModules` HEN plugin API, idle subsdk injection, `libkaihen` runtime
- **libnx / devkitPro (devkitA64)**: Switch homebrew toolchain and system service bindings
- **libounce**: `core.nso` injection/link format and plugin runtime
- **Atmosphère**: `.txt` cheat format and dmnt cheat VM reference

## License

MIT — see [LICENSE](https://github.com/yunwo-newbee/NX2-Cheat/blob/main/LICENSE).
