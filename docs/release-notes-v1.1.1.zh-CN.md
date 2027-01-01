# NX2-Cheat v1.1.1（2027-01-01）

[English](https://github.com/yunwo-newbee/NX2-Cheat/releases/tag/v1.1.1) | **简体中文**

修复金手指识别与 CE 扫描的 Bug，包含 v1.1.0 全部功能。

## 更新内容

- **修复时之笛读不出金手指 / 部分宿主启动时连不上助手的问题**：overlay 现在把「attach 模块缺失」与「助手 core 链接缺失」分开写日志，并改为遍历所有可读代码/模块区域（CodeStatic、CodeMutable、ModuleCodeStatic、ModuleCodeMutable、CodeReadOnly、CodeWritable，单区最大 64 MB；query 失败自动跳过并限次，read 失败可容忍），不再只查 3 类区域、遇到一次 query 失败就停止。日志会记录扫描的区域数、候选数、字节数和耗时。
- **修复怪物猎人荒野（及大体积游戏）CE 首次扫描返回 0 条 / 超时**：内存助手改为按 8 字节对齐批量读取（一次 `u64` 读出 2×u32 / 4×u16 / 8×u8），不再逐字节扫描；并记录扫描字节数、区域数、耗时、是否截断和 query 错误。overlay 同步提高首次/再次扫描超时，大游戏不会再被误判成 0 条；界面区分超时、0 条、截断扫描和未连接，并显示已扫描 MB、区域数和秒数。
- overlay 版本号 **1.1.1**，内存助手构建号 **build tag 17**。
- 未改动：`kaihen/plugins/sfcheat/sfcheat.nso`（与 v1.1.0 相同）。

## 文件（解压到 SD 卡根目录）

| 文件 | SD 卡路径 |
| --- | --- |
| `sfcheat.nso` | `/kaihen/plugins/sfcheat/sfcheat.nso`（未改动） |
| `core.nso` | `/switch/sfcheat/attach/core.nso`（必须更新） |
| `sf-cheat.ovl` | `/switch/.overlays/sf-cheat.ovl`（必须更新） |

依赖 kaiHEN 1.0.0（`henAddGameModules` 插件接口）。替换文件后重启主机或重载 HEN 一次。

SHA-256：

- `sf-cheat.ovl` — `6B808A3FBF295A5A6A6ACE199DB40E91B1170EF2B23173077DA2624A30F57E7F`
- `core.nso` — `286E06C8B741C5DC70245FE1AE7AB51306F8140496A74F357E55FACF016B9002`
- `sfcheat.nso` — `786D6727AC44FE394D7D64A4701A310936BE70D8B81181985011515144726851`

## 致谢

- **libultrahand / Ultrahand Overlay**（ppkantorski，基于 WerWolv 的 libtesla）：overlay 界面框架、Switch 2 VI2 渲染与 `/switch/.overlays` 加载
- **nx-ovlloader**：把 overlay 加载进游戏进程
- **kaiHEN 1.0.0**：HEN 插件接口 `henAddGameModules`、空闲 subsdk 注入与 `libkaihen` 运行时
- **libnx / devkitPro（devkitA64）**：Switch homebrew 工具链与系统服务绑定
- **libounce**：`core.nso` 注入/链接格式与插件运行库
- **Atmosphère**：`.txt` 金手指格式与 dmnt cheat VM 参考

## 许可

MIT，详见 [LICENSE](https://github.com/yunwo-newbee/NX2-Cheat/blob/main/LICENSE)。
