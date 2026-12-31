[English](https://github.com/yunwo-newbee/NX2-Cheat/releases/tag/v1.0.0) | **简体中文**

# NX2-Cheat v1.0.0 — 独立运行的游戏内金手指（kaiHEN 1.0.0）

原 SeedFusion 内置金手指/Cheat Engine 从 SeedFusion 拆出，成为独立项目 **NX2-Cheat**。

## 本版内容
- `kaihen/plugins/sfcheat/sfcheat.nso`（kaiHEN 1.0.0 插件，注册 `/switch/sfcheat/attach` 为游戏模块目录）
- `switch/sfcheat/attach/core.nso`（内存助手，空闲 subsdk 注入，不写 `/kaihen/contents`）
- `switch/.overlays/sf-cheat.ovl`（Ultrahand 弹出层，Overlays 列表显示 **NX2-Cheat 1.0.0**，界面标题 **NX2-Cheat 金手指 · v1.0.0**）

## 安装
把附件 `NX2-Cheat-v1.0.0.zip` 解压到 SD 卡根目录即可（包内已按 SD 路径放好，`说明.txt` 有哈希与路径）。
依赖 **kaiHEN 1.0.0**（含 `henAddGameModules`）。

## 呼出方式与快捷键
NX2-Cheat 是 Ultrahand（libultrahand + nx-ovlloader）弹出层，本身不带固定热键，跟着 Ultrahand 走：

1. **默认呼出**：游戏内同时按住 **ZL + ZR + 十字键下（↓ / DDOWN）** 打开 Ultrahand 菜单 → 切到 **Overlays** 页 → 选中 **NX2-Cheat 1.0.0**（`sf-cheat.ovl`）即进入界面。
   - 这是 libultrahand 默认组合键 `ZL+ZR+DDOWN`；改过键的以 `SD:/config/ultrahand/config.ini` 的 `[ultrahand]` 段 `key_combo` 为准（旧 Tesla 回退在 `SD:/config/tesla/config.ini` 的 `[tesla]` 段 `key_combo`）。
2. **给 NX2-Cheat 绑一键直呼**：编辑 `SD:/config/ultrahand/overlays.ini`，在 `[sf-cheat.ovl]` 段写 `key_combo = ZL+ZR+DDOWN`（按键名用 `+` 连接，可用 `A B X Y L R ZL ZR LS RS PLUS MINUS DUP DDOWN DLEFT DRIGHT SL SR`）。保存并重启主机/HEN 后，游戏内直接按该组合键即进 NX2-Cheat，不再经过 Ultrahand 列表。
3. **界面内**：触屏（点按/拖动滚动）或方向键/摇杆移动焦点，**A** 切换/确认，**B** 返回/关闭；关闭后回到游戏。
4. 没有运行游戏时呼出只显示“没有运行游戏”，属正常。
5. 首次安装或刚替换 `sf-cheat.ovl` 后，需重启主机（或重载 HEN）让 nx-ovlloader 重新扫描。

## 金手指路径
- `/switch/sfcheat/cheats/<内容TID>/`：Atmosphère/Lichii 风格 `*.txt` 与 `*.sfce`
- 旧路径 `/switch/seedswap/cheats/<TID>/` 仅只读兼容

## 致谢（用到的上游开源软件）
- **libultrahand / Ultrahand Overlay**（ppkantorski，基于 WerWolv 的 libtesla）：overlay 界面框架、Switch 2 VI2 渲染与 `/switch/.overlays` 机制（GPL-2.0）
- **nx-ovlloader**（WerWolv 原版，ppkantorski 维护的 Ultrahand / Switch 2 分支）：把 overlay 加载进游戏进程
- **kaiHEN 1.0.0**（kaiHEN / OunceHEN contributors）：HEN 插件接口 `henAddGameModules`、空闲 subsdk 注入与 `libkaihen` 运行时（GPL-2.0）
- **libnx / devkitPro（devkitA64）**：Switch homebrew 工具链与系统服务绑定
- **libounce**（ouncebrew）：`core.nso` 的注入/链接格式与插件运行库
- **Atmosphère**（Atmosphère-NX 团队）：`.txt` 金手指文本格式与 dmnt cheat VM（`580F0000` 等操作码语义）参考实现

## 说明
- 与 SeedFusion 解耦：SeedFusion v1.2.0 起不再包含任何金手指功能代码。
- 已知限制见仓库 README（`.sfce` 旧模块序号锚点指针在模块表变化时可能解析失败；数值扫描/监视锁定与指针扫描将陆续加入）。
