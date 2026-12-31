# NX2-Cheat v1.1.0 — CE 扫描/监视/锁定 + 指针锚点自动重绑定

本版把原来的 Cheat Engine 核心功能迁入独立项目，并修复 SFCE 指针锚点失效（如艾略特 9999 锁）。

## 更新内容
1. **CE 内存工具**（金手指列表页 → “CE 扫描 / 监视 / 锁定”）
   - 首次扫描：类型 u32 / u64 / float / u16 / u8，数字键盘输入，扫描可写内存（最多 8192 个候选）。
   - 再次扫描：等于 / 不等于 / 大于 / 小于 / 已变化 / 未变化。
   - 扫描结果分页（地址 + 当前值），点一项即“加入监视并锁定”（锁定值=当前值）。
   - 监视与锁定页：每项可开关“锁/停”、修改锁定值、立即写入一次、删除、刷新当前值；core 在游戏内每 150~200ms 持续写入锁定项，关闭 overlay 后仍生效。
   - 监视表按内容 TID 保存到 `SD:/switch/sfcheat/state/watch-<内容TID>.ini`，再次进入自动恢复。
2. **SFCE 指针行锚点自动重绑定（通用，不针对任何游戏硬编码）**
   - 先用保存的 offset 依次尝试主模块基址与所有代码模块基址（模块顺序/布局变化也能命中）。
   - 都不命中时在可写数据区按块做结构扫描（游戏内 16MB/周期推进，不卡死界面），找到真正走通整条指针链且终点落在可写数据区的锚点后自动重绑定。
3. **区域表上限再次抬高**：区域表 1024 → 4096、svcQueryMemory 步数 8192 → 32768、代码基址候选 64 → 128（解决 v7 日志里的 `regions=1024 / blocks=8192 / trunc=1` 顶格）。
4. 新增安全 `MemRead / MemWrite` 接口（只允许可写/可执行地址，沿用 v7 保护），供 CE 使用。

## 文件（覆盖到 SD 卡根目录）
- `switch/sfcheat/attach/core.nso`（17259 B，v8 内存助手，**必须更新**）
- `switch/.overlays/sf-cheat.ovl`（995389 B，overlay v1.1.0，**必须更新**；Overlays 列表显示 **NX2-Cheat 1.1.0**）
- `kaihen/plugins/sfcheat/sfcheat.nso`（60015 B，与 v1.0.0 相同，可保留）

更新后需重启主机（或重载 HEN）让 nx-ovlloader 重新扫描。

## 呼出快捷键（同 v1.0.0）
- 默认：游戏内按 **ZL + ZR + 十字键下（DDOWN）** 开 Ultrahand 菜单 → Overlays → **NX2-Cheat 1.1.0**。
- 一键直呼：`SD:/config/ultrahand/overlays.ini` 的 `[sf-cheat.ovl]` 段写 `key_combo = ZL+ZR+DDOWN`（按键名 `+` 连接，可用 `A B X Y L R ZL ZR LS RS PLUS MINUS DUP DDOWN DLEFT DRIGHT SL SR`），重启生效。
- 界面内：触屏/方向键操作，A 确认，B 返回。

## 致谢（上游开源软件）
- **libultrahand / Ultrahand Overlay**（ppkantorski，基于 WerWolv 的 libtesla）：overlay 界面框架、Switch 2 VI2 渲染（GPL-2.0）
- **nx-ovlloader**（WerWolv 原版，ppkantorski 维护的 Ultrahand / Switch 2 分支）：把 overlay 加载进游戏进程
- **kaiHEN 1.0.0**（kaiHEN / OunceHEN contributors）：`henAddGameModules`、空闲 subsdk 注入、`libkaihen` 运行时（GPL-2.0）
- **nx2-flow fork（USB 双 main 整合版）**：适配官方 kaiHEN 1.0.0 的 `hen/main` 与 `ro/main`
- **libnx / devkitPro（devkitA64）**：工具链与系统服务绑定
- **libounce**（ouncebrew）：`core.nso` 注入/链接格式与插件运行库
- **Atmosphère**（Atmosphère-NX 团队）：`.txt` 金手指格式与 dmnt cheat VM 操作码语义参考
- **SeedFusion / nx2-flow**：宿主与内容 TID 映射（借壳启动）思路；NX2-Cheat 从 SeedFusion 内置金手指演化而来

## 已知限制
- 尚未包含指针扫描（Pointer Scan）与批量工具（watch all / delete broken），计划下一版。
- 指针重绑定的结果暂不写回 `.sfce` 文件（每次进程启动后按需重扫）。
- 首次内存扫描遍历可写内存可能需要 1~3 秒，期间界面等待属正常。
