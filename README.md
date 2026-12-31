# NX2-Cheat v1.1.0

Switch 2 独立游戏内金手指（Ultrahand 弹出层 + kaiHEN 1.0.0 插件 + 注入式内存助手）。
原 SeedFusion 内置金手指/Cheat Engine 已独立为本项目，SeedFusion 自 v1.2.0 起不再包含任何金手指功能。

Standalone in-game cheat overlay for Switch 2: an Ultrahand overlay plus a kaiHEN 1.0.0 plugin that injects a small helper module into any 64-bit game launched through a borrowed host (SeedFusion, nx2-flow, …). Previously bundled inside SeedFusion; now a separate project.

## 目录结构 / Layout

| SD 卡路径 | 说明 |
| --- | --- |
| `/kaihen/plugins/sfcheat/sfcheat.nso` | kaiHEN 1.0.0 插件。随 HEN 启动，调用 `henAddGameModules("/switch/sfcheat/attach")`，把 `core.nso` 作为空闲 subsdk 注入每个 64 位游戏（不写 `/kaihen/contents`，不占槽位文件，随进程退出消失）。 |
| `/switch/sfcheat/attach/core.nso` | 内存助手（helper）。被注入游戏进程后通过 `ldr:ro` 附加，按 `SfLink` 协议（魔数 `SFCHEAT1` v2，1200 字节）与 overlay 交互，执行 native `.txt` 与 `.sfce` 金手指。 |
| `/switch/.overlays/sf-cheat.ovl` | Ultrahand overlay（`NX2-Cheat`）。游戏内呼出，列出当前内容游戏的金手指并开关；没有运行游戏时只显示“没有运行游戏”。 |
| `/switch/sfcheat/cheats/<内容TID>/` | 金手指文件目录：Atmosphère/Lichii 风格 `.txt`（如 `E0F3CCFAF50065AE.txt`）与 `.sfce`（`ce-slot1..4.sfce`）。只读此目录；旧路径 `/switch/seedswap/cheats/<TID>/` 仅作只读兼容。 |
| `/switch/sfcheat/state/active.ini` | 当前宿主 → 内容映射，格式 `<宿主TID>=<内容TID>`；也兼容读取 `/switch/seedswap/state.ini` 的 `active.<宿主TID>=<内容TID>`。 |
| `/switch/sfcheat/state/enabled.ini` | 开关状态（`<内容TID> <sessionId> <lo> <hi>`）。 |
| `/switch/sfcheat/state/watch-<内容TID>.ini` | CE 监视/锁定表（`<地址> <宽度> <锁定> <浮点> <值> <名字>`），进入 overlay 时自动恢复到内存助手。 |
| `/switch/sfcheat/cache/sfcheat-<tid>.txt` | 进程 pid/地址缓存（`pid addr`），加速下次连接。 |
| `/switch/sfcheat/logs/` | `overlay.log`、`plugin.log`（排障用，可删）。 |

## 安装 / Install

1. 将 Release 包按 SD 路径解压到 SD 卡根目录：
   - `kaihen/plugins/sfcheat/sfcheat.nso`
   - `switch/sfcheat/attach/core.nso`
   - `switch/.overlays/sf-cheat.ovl`
2. 主机需已运行 **kaiHEN 1.0.0**（含 `henAddGameModules` 的插件接口）。SeedFusion 发布页附带的
   `kaiHEN-1.0.0-nx2fork-USB-main-paths.zip`（nx2-flow fork USB 双 main 整合版，`/kaihen/bin/hen/main`、`/kaihen/bin/ro/main`）即为此版：
   <https://github.com/yunwo-newbee/SeedFusion/releases>
3. 重启主机并重新开 HEN（或在 Ultrahand Overlays 里确认列表显示 **NX2-Cheat 1.0.0**）。
4. 把金手指文件放入 `/switch/sfcheat/cheats/<内容TID>/`。
5. 通过宿主启动内容游戏，在 Ultrahand 里打开 **NX2-Cheat**，能看到“宿主 / 内容 / 内存助手 已连接”后逐项开关。

卸载：删除上面 3 个文件即可，插件停止后后续启动的游戏不再注入 `core.nso`；已启动的游戏退出即恢复。

## 呼出方式与快捷键 / Hotkey

NX2-Cheat 是 Ultrahand（libultrahand + nx-ovlloader）弹出层，自身不带独立热键，呼出键跟着 Ultrahand 走：

1. **默认呼出**：游戏内同时按住 **ZL + ZR + 十字键下（↓ / DDOWN）** 打开 Ultrahand 菜单 → 切到 **Overlays** 页 → 选中 **NX2-Cheat 1.0.0**（`sf-cheat.ovl`）即进入 NX2-Cheat 界面。
   - 这是 libultrahand 默认组合键 `ZL+ZR+DDOWN`；如果你的 Ultrahand 改过键，以 `SD:/config/ultrahand/config.ini` 的 `[ultrahand]` 段 `key_combo = ...` 为准（旧 Tesla 回退在 `SD:/config/tesla/config.ini` 的 `[tesla]` 段 `key_combo`）。
   - 按了组合键没弹出 Ultrahand：确认 nx-ovlloader 正在运行、`/switch/.overlays/` 里有 `ovlmenu.ovl` 和 `sf-cheat.ovl`，刚替换文件后需重启主机或重载 HEN。
2. **给 NX2-Cheat 绑一键直呼**：编辑 `SD:/config/ultrahand/overlays.ini`，在 `[sf-cheat.ovl]` 段写一行 `key_combo = <组合键>`，例如 `key_combo = ZL+ZR+DDOWN`。按键名用 `+` 连接，可用名称：`A` `B` `X` `Y` `L` `R` `ZL` `ZR` `LS` `RS` `PLUS` `MINUS` `DUP` `DDOWN` `DLEFT` `DRIGHT` `SL` `SR`。保存并重启主机/HEN 后，游戏内直接按这个组合键即可呼出 NX2-Cheat，不再经过 Ultrahand 的 Overlays 列表。
3. **已呼出时**：触屏（点按/拖动滚动）或方向键/摇杆移动焦点，**A** 切换/确认，**B** 返回/关闭；关闭后回到游戏。
4. **没运行游戏时**呼出只显示“没有运行游戏”，这是正常行为，不进游戏不会连接内存助手。

> 首次安装或刚替换 `sf-cheat.ovl` 后，先重启一次主机（或重新加载 HEN）让 nx-ovlloader 重新扫描 `/switch/.overlays`，列表里才会出现 **NX2-Cheat 1.0.0**。

## 构建 / Build

需要 devkitPro（devkitA64 + Switch 2 工具链）、libnx、libounce，overlay 还需要 libultrahand，插件需要 kaiHEN 1.0.0 的 `libkaihen` 源码/静态库。

- **plugin**：`cd plugin && make` → `sfcheat.nso`（`KAIHEN` 指向 kaiHEN 1.0.0 源码树，链接 `-lkaihen_plugin -lounce_core` 后用 `elf2nso` 转换）。
- **helper**：`cd helper && make` → `build/sfcheat-helper.nso`（重命名为 `core.nso`）；链接脚本 `attach.ld`，入口 `SfHelperInit`。
- **overlay**：`cd overlay && make ounce` → `sf-cheat.ovl`（带 Ultrahand `ULTR2` 签名）；`Makefile` 中的 `KAIHEN_SRC` 指向 kaiHEN 1.0.0 源码。

## 当前状态 / Status (v1.1.0 / core v8)

- 可读取并执行 `.txt`（native Atmosphère/Lichii）与 `.sfce` 金手指条目。
- **CE 内存工具**（金手指列表页 → “CE 扫描 / 监视 / 锁定”）：
  - 首次扫描：类型 u32 / u64 / float / u16 / u8，内置数字键盘输入数值，扫描可写内存（最多保留 8192 个候选）。
  - 再次扫描：等于 / 不等于 / 大于 / 小于 / 已变化 / 未变化。
  - 分页结果（地址 + 当前值），点一项即加入监视并锁定为当前值。
  - 监视与锁定页：开关“锁/停”、修改锁定值、立即写入一次、删除、刷新；core 在游戏内按 150~200ms 周期持续写入，关闭 overlay 后仍生效。
  - 监视表按内容 TID 存到 `/switch/sfcheat/state/watch-<内容TID>.ini`，下次进入自动恢复。
- **SFCE 指针重绑定（通用）**：指针行的“模块序号 + 偏移”锚点失效时（如模块顺序/布局变化），先依次尝试主模块与所有代码模块基址；仍不命中则在可写数据区按块做结构扫描，找到能走通整条指针链且终点在可写数据区的真实锚点后自动重绑定，不做任何按游戏硬编码。
- 内存区域表上限 4096、查询步数 32768、代码基址候选 128（修复 v7 的 `regions=1024 / blocks=8192 / trunc=1` 顶格）。
- 仍待后续版本：指针扫描（Pointer Scan）、watch all / delete broken 等批量工具；`.sfce` 重绑定结果写回文件（目前每次进程启动后按需重扫，不写回 SD）。

## 致谢 / Credits

NX2-Cheat 建立在下面这些开源项目与社区工作之上，感谢各位作者：

- **libultrahand / Ultrahand Overlay**（[ppkantorski](https://github.com/ppkantorski/libultrahand)，基于 WerWolv 的 [libtesla](https://github.com/WerWolv/libtesla)）— overlay 界面框架、Switch 2 的 VI2 渲染与 `/switch/.overlays` 加载机制（GPL-2.0）。
- **nx-ovlloader**（WerWolv 原版，ppkantorski 维护的 Ultrahand / Switch 2 分支）— 把 Ultrahand overlay 加载进游戏进程，是 NX2-Cheat 能被呼出的前提。
- **kaiHEN 1.0.0**（kaiHEN / OunceHEN contributors）— HEN 插件接口 `henAddGameModules`、空闲 subsdk 注入与 `libkaihen` 运行时（GPL-2.0）；`/kaihen/plugins/sfcheat/sfcheat.nso` 就运行在它上面。
- **nx2-flow fork（USB 双 main 整合版）** — 把 USB 加载适配到官方 kaiHEN 1.0.0 的 `hen/main` 与 `ro/main`，SeedFusion 发布页附带的就是这份。
- **libnx / devkitPro（devkitA64）** — Switch homebrew 工具链与系统服务绑定。
- **libounce**（[ouncebrew](https://github.com/ouncebrew/ounce-devkit)）— `core.nso` 的注入/链接格式与插件运行库。
- **Atmosphère**（Atmosphère-NX 团队）— 游戏内金手指 `.txt` 文本格式与 dmnt cheat VM（`580F0000` 等操作码语义）参考实现。
- **SeedFusion / nx2-flow** — 宿主与内容 TID 映射（借壳启动）思路；NX2-Cheat 即从 SeedFusion 内置金手指演化而来。

## 许可 / License

GPL-2.0-only，见 `LICENSE`。libultrahand、kaiHEN、Atmosphère 等为各自作者的作品，本项目仅作为独立插件/overlay 运行在其上，并遵循各自的许可。
