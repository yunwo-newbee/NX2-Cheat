# NX2-Cheat v1.2.0

[English](README.md) | **简体中文**

Switch 2 独立游戏内金手指（Ultrahand 弹出层 + kaiHEN 1.0.0 插件 + 注入式内存助手）。

> **运行前提（本项目/发布包不含，需要另装）：** NX2-Cheat 只是一个 overlay/插件/内存助手组合，不能单独运行。主机必须先装好特斯拉（Tesla）风格弹出层环境：**nx-ovlloader**（<https://github.com/ppkantorski/nx-ovlloader>）+ **Ultrahand Overlay**（`ovlmenu.ovl`，特斯拉风格弹出层菜单，<https://github.com/ppkantorski/Ultrahand-Overlay>）。上游 Tesla-Menu 项目地址：<https://github.com/WerWolv/Tesla-Menu>。

## 支持的金手指类型

NX2-Cheat 支持三类可以从 SD 卡直接加载的金手指文件，以及游戏内 Cheat Engine 生成的实时监视配置。所有条目在界面里分组显示、**默认全部关闭**，只有手动开启后才写入内存。

| 类型 | 路径 / 来源 | 支持内容 |
| --- | --- | --- |
| **Atmosphère / Lichii 原生 `.txt`** | `/switch/sfcheat/cheats/<内容TID>/*.txt`（惯例 `<BID>.txt`、`cheat_Cheats.txt`） | 一行一条十六进制指令，`[分组名]` 分组。支持常用的数据/指针类指令：8/16/32/64 位内存读写、寄存器加载与加减乘移位、条件、循环、指针链（`580F`/`580F1000`/`780F`/`640F` 等写法）。按键条件、寄存器保存恢复等控制类指令尚未实现，条目会标记为不支持。以数据/指针修改为主；`04000000` 这类代码补丁在 Switch 2 只执行代码页上不保证生效。 |
| **SFCE1 `.sfce`** | `/switch/sfcheat/cheats/<内容TID>/ce-slot1..4.sfce`（同目录任意 `.sfce` 也会读取；旧路径 `/switch/seedswap/cheats/<内容TID>/` 只读兼容） | NX2-Cheat Cheat Engine 保存的实时配置。`SFCE1` 头 + `[分组名]` + `W\|...` 记录；支持 10 种数值类型、绝对地址（`ptr=0`）和 1–5 级指针链（`ptr=1`）、每项可带锁定值（`lock=1`）与标签分组。绝对地址每次启动会失效，跨启动复用请用指针链。 |
| **游戏内 CE 实时配置** | Cheat Engine 页搜索 / 监视 / 指针扫描后保存 | 数值搜索支持 10 种类型和多条件比较；监视/锁定最多 32 项，可保存为 `.sfce` 或按内容 TID 记录到 `watch-<内容TID>.ini`；指针扫描深度 1–5、最大偏移 `0x100`–`0x10000`，最多输出 64 条链，可查看、加入监视并保存。 |
| **TalNX2 `.tnx` 金手指** | `/switch/sfcheat/cheats/<内容TID>/*.tnx` | 读取同目录下的 TalNX2 训练器文件；分组、开关项和可调数值显示在弹出层列表里，数值项可直接点右侧圆角数值框进入数字键盘修改。 |

**支持的数值类型（SFCE / CE 搜索 / 监视 / 指针扫描通用）：**

`u32`、`u16`、`u8`、`f32`、`f64`、`u64`、`s32`、`s8`、`s16`、`s64`（对应 SFCE `type` 字段 `0`–`9`）。

**加载规则：**

- 金手指只从当前**内容 TID**目录读取，不会回退读取宿主 TID 目录；目录不存在时界面显示“没有金手指文件”，日志记录 `found=0 no cheat dir`。
- 同目录的 `.txt`、`.sfce` 与 `.tnx` 会按文件名排序合并读取；协议总文本上限约 128KB，最多 96 个条目、256 条 SFCE 记录。
- 当前 helper / overlay 仅支持 64 位游戏，不支持 32 位游戏。

## 弹出层界面与触摸定位（v1.2.0）

- **仿 TalNX2 右侧弹出层**：透明背景 + 独立圆角渐变标题条（页面标题 + `B 返回` 胶囊）+ 大圆角半透明玻璃面板 + 横向圆角分组标签条 + 圆角卡片列表；右侧显示数值胶囊或开关，A 选择、B 返回；触摸松手时未拖动才激活点击，拖动则滚动列表。
- **“工具”栏全部子页留在弹出层内**：CE 内存工具（数据类型、比较条件、扫描忙碌页、扫描结果、结果详情）、监视与锁定（列表、详情、改值）、指针扫描（设置、目标选择、结果、指针链详情、忙碌页）、调整金手指数值（条目列表、TNX/CE 详情、改值、重命名、删除、写入状态）、数字键盘与名称编辑器全部套用同一套弹出层外框和右对齐触摸坐标，不再跳回旧 Tesla 全屏列表。
- **动态分辨率游戏触摸偏移修复**（如怪物猎人荒野）：固定 HID 触摸输出范围为 `1920x1080`，统一映射到 `1280x720` 布局，并在命中测试前减去右对齐层偏移 `ult::layerEdge`（逻辑坐标 832px）；每次呼出都强制弹出层贴屏幕右侧，不依赖 Ultrahand 的 `right_alignment` 设置。

## 把 CE 结果变成金手指条目

- **CE 内存工具 → 监视与锁定**：点开某一项后选「加入金手指列表…」（指针链详情页也有同一按钮）。在屏幕键盘（QWERTY，`A-Z 0-9 _ - .`，最多 40 字）输入名字，即写入 `ce-slot1.sfce` 中一个普通 `[名字]` 分组，随后自动重新读取金手指并开启该项。
- 继续添加遵循旧 SFCE 规则（`docs/SFCE_FORMAT.md` §6）：新名字**追加**到 `ce-slot1.sfce` 末尾（已有的 `GOLD` 等分组原样保留）；同名分组只原地替换该分组。单文件上限 8192 字节，超限时提示且不写半截文件。
- 升级后首次打开会自动把旧目录 `/switch/seedswap/cheats/<内容TID>/` 中缺少的 `ce-slot*.sfce` / `*.txt` 复制到 `/switch/sfcheat/cheats/<内容TID>/`（旧文件保持不动），之前被顶掉的分组会回来，并与新加的分组并存。
- **金手指页 → 调整金手指数值**：只列出真正能改数值的 CE 值型条目（`SFCE` 的 `W` 记录）——原生代码型金手指，以及锁血 / 无敌 / 无限弹药这类纯开关项不会出现。可在这里「设置数值并锁定…」「重命名…」「删除这项金手指」，也可把有可解析地址的代码型金手指「转成可调数值项…」。
- 数字键盘和名字键盘都改为在内容区自绘居中标题与按键网格（数字键盘 4 列加宽、名字键盘 QWERTY 布局）。
## 指针教程（简版）

1. **搜索地址**：CE 内存工具 → 选数据类型 → 「首次扫描（输入数值）」填游戏里当前数值，回游戏改变数值后「再次扫描」（等于 / 增加 / 减少…）收紧候选。
2. **寻找指针**：点开一条候选 → 「以该地址做指针扫描」；进入指针扫描页点「开始指针扫描」，完成后「查看上次指针链结果」。游戏还没重启时也可以先直接加监视观察。
3. **添加监视**：在指针链结果里挑一条可用链，选「加入监视（不锁定）」或「加入监视并锁定当前值」（指针链一般在结果页直接加监视）。
4. **重启游戏**：退回标题再重新进入游戏，让动态地址失效、指针链重新解析。
5. **到监视页清理**：失效项会标红，点「删除全部失效项（N 项）」；地址重复时点「清理重复监视项（N 项）」。
6. **添加进金手指页**：点开仍然有效的指针监视 → 「加入金手指列表…」→ 输入名字，即追加为 `ce-slot1.sfce` 的 `[名字]` 分组并自动开启，金手指页马上能看到。
## 目录结构

| SD 卡路径 | 说明 |
| --- | --- |
| `/kaihen/plugins/sfcheat/sfcheat.nso` | kaiHEN 1.0.0 插件。随 HEN 启动，调用 `henAddGameModules("/switch/sfcheat/attach")`，把 `core.nso` 作为空闲 subsdk 注入每个 64 位游戏（不写 `/kaihen/contents`，不占槽位文件，随进程退出消失）。 |
| `/switch/sfcheat/attach/core.nso` | 内存助手（helper）。被注入游戏进程后通过 `ldr:ro` 附加，按 `SfLink` 协议（魔数 `SFCHEAT1`）与 overlay 交互，执行 native `.txt`、`.sfce` 与 TalNX2 `.tnx` 金手指。 |
| `/switch/.overlays/sf-cheat.ovl` | Ultrahand overlay（`NX2-Cheat`）。游戏内呼出，列出当前内容游戏的金手指并开关；没有运行游戏时只显示“没有运行游戏”。 |
| `/switch/sfcheat/cheats/<内容TID>/` | 金手指文件目录：Atmosphère/Lichii 风格 `.txt`（如 `E0F3CCFAF50065AE.txt`）、`.sfce`（`ce-slot1..4.sfce`）与 TalNX2 `.tnx`。只读此目录；旧路径 `/switch/seedswap/cheats/<TID>/` 仅作只读兼容。 |
| `/switch/sfcheat/state/active.ini` | 当前宿主 → 内容映射，格式 `<宿主TID>=<内容TID>`；也兼容读取 `/switch/seedswap/state.ini` 的 `active.<宿主TID>=<内容TID>`。 |
| `/switch/sfcheat/state/enabled.ini` | 开关状态（`<内容TID> <sessionId> <lo> <hi>`）。 |
| `/switch/sfcheat/cache/sfcheat-<tid>.txt` | 进程 pid/地址缓存（`pid addr`），加速下次连接。 |
| `/switch/sfcheat/logs/` | `overlay.log`、`plugin.log`（排障用，可删）。 |

## 安装

1. **先安装特斯拉（Tesla）风格弹出层环境（本发布包不含）**：[nx-ovlloader](https://github.com/ppkantorski/nx-ovlloader) + [Ultrahand Overlay](https://github.com/ppkantorski/Ultrahand-Overlay)（`ovlmenu.ovl`）。没有这个环境，NX2-Cheat 无法呼出。[Tesla-Menu 原项目](https://github.com/WerWolv/Tesla-Menu) 是特斯拉弹出层菜单的上游参考。
2. 将 Release 包按 SD 路径解压到 SD 卡根目录。v1.2.0 包只包含本轮更新的文件：
   - `switch/sfcheat/attach/core.nso`
   - `switch/.overlays/sf-cheat.ovl`
   `kaihen/plugins/sfcheat/sfcheat.nso` 请保留 v1.1.1+ 安装好的文件（v1.2.0 插件未改动）。
3. 主机需已运行 **kaiHEN 1.0.0**（含 `henAddGameModules` 插件接口与 `libkaihen` 运行时）。
4. 重启主机并重新开 HEN（或在 Ultrahand Overlays 里确认列表显示 **NX2-Cheat**）。
5. 把金手指文件放入 `/switch/sfcheat/cheats/<内容TID>/`。
6. 通过宿主启动内容游戏，在 Ultrahand 里打开 **NX2-Cheat**，能看到“宿主 / 内容 / 内存助手 已连接”后逐项开关。

卸载：删除上面 3 个文件即可，插件停止后后续启动的游戏不再注入 `core.nso`；已启动的游戏退出即恢复。

## 呼出方式与快捷键

NX2-Cheat 是 Ultrahand（libultrahand + nx-ovlloader）弹出层，自身不带独立热键，呼出键跟着 Ultrahand 走：

1. **默认呼出**：游戏内同时按住 **ZL + ZR + 十字键下（↓ / DDOWN）** 打开 Ultrahand 菜单 → 切到 **Overlays** 页 → 选中 **NX2-Cheat**（`sf-cheat.ovl`）即进入 NX2-Cheat 界面。
   - 这是 libultrahand 默认组合键 `ZL+ZR+DDOWN`；如果你的 Ultrahand 改过键，以 `SD:/config/ultrahand/config.ini` 的 `[ultrahand]` 段 `key_combo = ...` 为准（旧 Tesla 回退在 `SD:/config/tesla/config.ini` 的 `[tesla]` 段 `key_combo`）。
   - 按了组合键没弹出 Ultrahand：确认 nx-ovlloader 正在运行、`/switch/.overlays/` 里有 `ovlmenu.ovl` 和 `sf-cheat.ovl`，刚替换文件后需重启主机或重载 HEN。
2. **给 NX2-Cheat 绑一键直呼**：编辑 `SD:/config/ultrahand/overlays.ini`，在 `[sf-cheat.ovl]` 段写一行 `key_combo = <组合键>`，例如 `key_combo = ZL+ZR+DDOWN`。按键名用 `+` 连接，可用名称：`A` `B` `X` `Y` `L` `R` `ZL` `ZR` `LS` `RS` `PLUS` `MINUS` `DUP` `DDOWN` `DLEFT` `DRIGHT` `SL` `SR`。保存并重启主机/HEN 后，游戏内直接按这个组合键即可呼出 NX2-Cheat，不再经过 Ultrahand 的 Overlays 列表。
3. **已呼出时**：触屏（点按/拖动滚动）或方向键/摇杆移动焦点，**A** 切换/确认，**B** 返回/关闭；关闭后回到游戏。
4. **没运行游戏时**呼出只显示“没有运行游戏”，这是正常行为，不进游戏不会连接内存助手。

> 首次安装或刚替换 `sf-cheat.ovl` 后，先重启一次主机（或重新加载 HEN）让 nx-ovlloader 重新扫描 `/switch/.overlays`，列表里才会出现 **NX2-Cheat**。

## 构建

需要 devkitPro（devkitA64 + Switch 2 工具链）、libnx、libounce，overlay 还需要 libultrahand，插件需要 kaiHEN 1.0.0 的 `libkaihen` 源码/静态库。

- **plugin**：`cd plugin && make` → `sfcheat.nso`（`KAIHEN` 指向 kaiHEN 1.0.0 源码树，链接 `-lkaihen_plugin -lounce_core` 后用 `elf2nso` 转换）。
- **helper**：`cd helper && make` → `build/sfcheat-helper.nso`（重命名为 `core.nso`）；链接脚本 `attach.ld`，入口 `SfHelperInit`。
- **overlay**：`cd overlay && make ounce` → `sf-cheat.ovl`（`SWITCH2 := 1` 的 Switch 2 构建，带 Ultrahand `ULTR2` 签名）；`Makefile` 中的 `KAIHEN_SRC` 指向 kaiHEN 1.0.0 源码。切换平台/重新构建前先 `make clean` 再 `make ounce`，避免残留 Switch 1 目标文件。

## 当前状态（v1.2.0）

- 可读取并执行 Atmosphère/Lichii 原生 `.txt`、SFCE1 `.sfce` 与 TalNX2 `.tnx` 金手指；支持数值、指针链和分组开关。
- 金手指主面板与“工具”栏全部子页已改为仿 TalNX2 右侧弹出层界面；触摸坐标已适配右对齐与动态分辨率游戏。
- 游戏内 Cheat Engine 已支持 10 种数值类型的搜索/再次扫描/比较、最多 32 项监视与锁定、1–5 级指针扫描（最多 64 条链）以及 SFCE 保存/更新/删除/分组管理。
- 可把 CE 结果直接变成金手指条目：监视项与指针链提供「加入金手指列表…」，「调整金手指数值」可改值 / 重命名 / 删除 CE 值型条目（不可改数值的项不会列出）。
- 监视列表会把失效项标红并支持“删除全部失效项”；指针扫描前会检查目标地址是否仍可读，避免对重启前的旧绝对地址空扫。
- 指针链锚点扫描覆盖进程内静态模块区，支持大体积主模块；遇到有效地址空间边界即结束当前阶段，不再逐页遍历 256TB 空洞导致超时；`.sfce` 旧“模块序号”锚点在模块表变化时仍可能解析失败（部分兼容）。
- TalNX2 `.tnx` 引擎按候选基址校验 TNX 站点偏移来选定真实主模块基址，模式扫描会跳过保护页/空洞以及助手自身栈和数据区；冻结项指针/写入失败会明确报错，不再假显示成功；开启或失败时会把详细 `tnxdiag` / `codeio` 诊断写入 `/switch/sfcheat/logs/overlay.log`。
- 已知限制：32 位游戏不支持；Switch 2 只执行代码页上的 `04000000` 代码补丁不保证生效；Atmosphère/Lichii 的按键条件、寄存器保存恢复等控制类指令未实现。详见 `docs/CHEAT_GUIDE.md` 与 `docs/SFCE_FORMAT.md`。

## 致谢

NX2-Cheat 建立在下面这些开源项目与社区工作之上，感谢各位作者：

- **libultrahand / Ultrahand Overlay**（[ppkantorski](https://github.com/ppkantorski/libultrahand)，基于 WerWolv 的 [libtesla](https://github.com/WerWolv/libtesla)）— overlay 界面框架、Switch 2 的 VI2 渲染与 `/switch/.overlays` 加载机制（GPL-2.0）。
- **nx-ovlloader**（WerWolv 原版，ppkantorski 维护的 Ultrahand / Switch 2 分支）— 把 Ultrahand overlay 加载进游戏进程，是 NX2-Cheat 能被呼出的前提。
- **kaiHEN 1.0.0**（kaiHEN / OunceHEN contributors）— HEN 插件接口 `henAddGameModules`、空闲 subsdk 注入与 `libkaihen` 运行时（GPL-2.0）；`/kaihen/plugins/sfcheat/sfcheat.nso` 就运行在它上面。
- **libnx / devkitPro（devkitA64）** — Switch homebrew 工具链与系统服务绑定。
- **libounce**（[ouncebrew](https://github.com/ouncebrew/ounce-devkit)）— `core.nso` 的注入/链接格式与插件运行库。
- **Atmosphère**（Atmosphère-NX 团队）— 游戏内金手指 `.txt` 文本格式与 dmnt cheat VM（`580F0000` 等操作码语义）参考实现。

## 许可

GPL-2.0-only，见 `LICENSE`。libultrahand、kaiHEN、Atmosphère 等为各自作者的作品，本项目仅作为独立插件/overlay 运行在其上，并遵循各自的许可。
