# NX2-Cheat v1.2.0（2027-01-02）

[English](https://github.com/yunwo-newbee/NX2-Cheat/releases/tag/v1.2.0) | **简体中文**

界面与兼容性大版本：overlay 改为仿 TalNX2 的右侧弹出层，**“工具”栏全部子页**都留在弹出层内，支持 TalNX2 `.tnx` 金手指并补齐诊断日志、保护页/自身内存跳过、主模块基址校验和冻结写入失败检测，同时修复《怪物猎人：荒野》等动态分辨率游戏的触摸偏移；包含 v1.1.1 之后开发的 CE/内存助手修复。

## 运行前提——需要特斯拉（Tesla）/ Ultrahand 弹出层插件（本发布包不含）

NX2-Cheat 只是一个 overlay + 插件 + 内存助手的组合，**不能单独运行**。使用前主机必须已安装特斯拉风格的弹出层环境（不在本发布包的 zip 里）：

- **nx-ovlloader**：<https://github.com/ppkantorski/nx-ovlloader>
- **Ultrahand Overlay**（特斯拉风格弹出层菜单 / `ovlmenu.ovl`，负责从 `/switch/.overlays/` 加载 overlay）：<https://github.com/ppkantorski/Ultrahand-Overlay>
- **Tesla-Menu 原项目**（上游参考）：<https://github.com/WerWolv/Tesla-Menu>

如果没有安装这个插件/环境，只把 `sf-cheat.ovl` 拷到 SD 卡不会生效，也无法呼出 NX2-Cheat。另外主机需要运行 **kaiHEN 1.0.0**（含 `henAddGameModules` 插件接口和 `libkaihen` 运行时）。

## 更新内容

- **仿 TalNX2 右侧弹出层界面**：透明背景 + 圆角渐变标题条（页面标题 + `B 返回` 胶囊）+ 大圆角半透明玻璃面板 + 横向圆角分组标签条 + 圆角卡片列表；右侧显示数值胶囊或开关；触摸松手时未拖动才触发点击，拖动则滚动列表。
- **“工具”栏全部子页搬进弹出层**（不再跳回旧 Tesla 全屏列表）：
  - CE 内存工具：数据类型、比较条件、扫描忙碌页、扫描结果与结果详情
  - 监视与锁定：监视列表、监视详情、修改锁定值与写入状态
  - 指针扫描：指针设置、目标选择、扫描忙碌页、指针链结果与指针链详情
  - 调整金手指数值：条目列表、TNX/CE 详情、改值、重命名、删除与写入状态
  - 数字键盘与名称编辑器也使用同一套弹出层外框
- **动态分辨率游戏触摸偏移修复**（如怪物猎人荒野）：固定 HID 触摸输出范围为 `1920x1080` 并统一映射到 `1280x720` 布局；每次呼出强制弹出层贴屏幕右侧（`ult::layerEdge = 832`），所有弹出层页面在命中测试前减去该偏移，切换分辨率后点按和拖动仍准确。
- **支持 TalNX2 `.tnx` 金手指**：`/switch/sfcheat/cheats/<内容TID>/` 下的 `.tnx` 会和 `.txt`、`.sfce` 一起加载；训练器分组、开关项和数值项显示在弹出层中，TNX/CE 数值可直接点右侧圆角数值框修改。
- **TalNX2 引擎可靠性与诊断完善**（已用《火焰纹章 命运之织》`.tnx` 中文金手指实机验证）：
  - 加载、开启或失败时会把详细的 `tnxdiag` 与 `codeio` 诊断写入 `/switch/sfcheat/logs/overlay.log`。
  - 模式扫描会跳过保护页/未映射页以及助手自身栈和数据区，避免读取错误和假第二匹配。
  - 主模块基址选择会按 TNX patch/cave/freeze 站点和指针链给候选基址评分，避免多映射游戏选错模块基址。
  - 冻结项会检查指针链解析和内存写入结果，失败会明确报错（`err=3/4`），不再假显示成功。
- **修正 Switch 2 构建**：`SWITCH2 := 1` + `make clean && make ounce`，overlay 尾部带 `ULTR2` 签名，Ultrahand 不再提示 “Incompatible on Switch 2”。
- **v1.1.1 之后的累计修复**：10 种数值类型（`u32/u16/u8/f32/f64/u64/s32/s8/s16/s64`）、带超时与 0 条诊断的首次/再次扫描、最多 32 项监视与锁定（含重复项和失效项清理）、1–5 级指针扫描（最多 64 条链）、SFCE 保存/更新/删除、CE 结果加入金手指列表、设置页中/英文界面切换。
- overlay 版本号 **1.2.0**，内存助手构建号 **build tag 22**（协议 `SFCHEAT1` v3），插件未改动。

## 文件（解压到 SD 卡根目录）

v1.2.0 包只包含本轮实际改动的文件。kaiHEN 插件相对 v1.1.1+ 未改动，请保留主机上已有的 `/kaihen/plugins/sfcheat/sfcheat.nso`，不要覆盖。

| zip 内文件 | SD 卡路径 | 操作 |
| --- | --- | --- |
| `switch/sfcheat/attach/core.nso` | `/switch/sfcheat/attach/core.nso` | 必须更新——内存助手 build tag 22 |
| `switch/.overlays/sf-cheat.ovl` | `/switch/.overlays/sf-cheat.ovl` | 必须更新——overlay v1.2.0 |

## 安装与呼出

1. 先安装 **nx-ovlloader + Ultrahand Overlay**（地址见上）。本发布包的 zip 不包含它们。
2. 将 `NX2-Cheat-v1.2.0.zip` 按上表路径解压到 SD 卡根目录，保留 v1.1.1+ 已安装的 `/kaihen/plugins/sfcheat/sfcheat.nso`。
3. 确认 **kaiHEN 1.0.0** 正在运行，然后重启主机或重新加载 HEN，让 `/switch/.overlays/` 重新扫描。
4. 把金手指文件放入 `/switch/sfcheat/cheats/<内容TID>/`（`.txt`、`.sfce` 和/或 `.tnx`）。
5. 游戏内同时按住 **ZL + ZR + 十字键下** 打开 Ultrahand 菜单 → **Overlays** → **NX2-Cheat**；也可以在 `SD:/config/ultrahand/overlays.ini` 的 `[sf-cheat.ovl]` 段加 `key_combo = ZL+ZR+DDOWN` 绑定一键直呼。
6. 触屏（点按 / 拖动滚动）或方向键操作，**A** 确认，**B** 返回；没运行游戏时只显示“没有运行游戏”。

## SHA-256

- `sf-cheat.ovl` — `51A088BA7619AE70FF6F8AA0608074B80A83DBEB2439D6ECDF5EF3CD92AD0043`
- `core.nso` — `52F184F8A0C08D1D5CAF2FEE27734AACD41923804127F271C598A72702C5BD11`
- `NX2-Cheat-v1.2.0.zip` — `C4438051F78BCF9CF56CA0668F9D179ADC0F690BC00CDF1D17F895D271260A12`

## 致谢

- **libultrahand / Ultrahand Overlay**（ppkantorski，基于 WerWolv 的 libtesla）：overlay 界面框架、Switch 2 VI2 渲染与 `/switch/.overlays` 加载
- **nx-ovlloader**：把 overlay 加载进游戏进程
- **kaiHEN 1.0.0**：HEN 插件接口 `henAddGameModules`、空闲 subsdk 注入与 `libkaihen` 运行时
- **libnx / devkitPro（devkitA64）**：Switch homebrew 工具链与系统服务绑定
- **libounce**：`core.nso` 注入/链接格式与插件运行库
- **Atmosphère**：`.txt` 金手指格式与 dmnt cheat VM 参考

## 许可

GPL-2.0-only，详见 [LICENSE](https://github.com/yunwo-newbee/NX2-Cheat/blob/main/LICENSE)。
