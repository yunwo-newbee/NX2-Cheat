# NX2-Cheat 金手指教程与命名规范（v1.2.0）

NX2-Cheat 是 Switch 2 上的独立游戏内金手指 overlay：由 Tesla 风格弹出层（Ultrahand Overlay + nx-ovlloader）、kaiHEN 1.0.0 插件和注入到游戏进程的内存助手组成。

> **运行前提**：主机必须先安装 Switch 2 版 **Ultrahand Overlay**（本项目的发布包不包含）：从 <https://github.com/ppkantorski/Ultrahand-Overlay/releases> 下载完整包 `sdout-ounce.zip`（项目主页：<https://github.com/ppkantorski/Ultrahand-Overlay>），里面已经包含 `nx-ovlloader` 插件和 `ovlmenu.ovl`。
>
> 同时主机需要运行 **kaiHEN 1.0.0**（含 `henAddGameModules` 插件接口与 `libkaihen` 运行时）。游戏内按住 **ZL + ZR + 十字键下** 呼出 Ultrahand → **Overlays** → **NX2-Cheat**；可用触屏（点按/拖动滚动）或方向键，**A** 确认、**B** 返回。

## 一、金手指目录与格式

所有金手指文件只从下面目录读取，按当前**内容游戏 Title ID** 分目录：

```text
SD:/switch/sfcheat/cheats/<内容TID>/
```

- 同时兼容只读读取旧路径 `SD:/switch/seedswap/cheats/<内容TID>/`（首次打开会把缺失的 `.sfce` / `.txt` 复制到新目录）。
- 不扫描 `/atmosphere/contents/...` 等其他路径，避免串档。
- 默认所有条目均为**关闭**状态，只有你在界面里手动开启的条目才会写入内存；重要存档请先备份。
- 当前只支持 64 位游戏。

支持三类金手指文件：

| 类型 | 路径/来源 | 说明 |
| --- | --- | --- |
| **Atmosphère / Lichii 原生 `.txt`** | `/switch/sfcheat/cheats/<内容TID>/*.txt` | 一行一条指令，`[分组名]` 分组；支持常用 8/16/32/64 位读写、寄存器运算、条件、循环和指针链（`580F`/`580F1000`/`780F`/`640F` 等）。按键条件、寄存器保存恢复等控制类指令暂未实现；Switch 2 只执行代码页上的 `04000000` 代码补丁不保证生效。 |
| **SFCE1 `.sfce`** | `/switch/sfcheat/cheats/<内容TID>/ce-slot1..4.sfce` 及同目录其它 `.sfce` | 游戏内 Cheat Engine 保存的实时配置；支持 10 种数值类型、绝对地址和 1–5 级指针链、可选锁定值；格式详见 `docs/SFCE_FORMAT.md`。 |
| **TalNX2 `.tnx`** | `/switch/sfcheat/cheats/<内容TID>/*.tnx` | 与 `.txt`、`.sfce` 一起加载；训练器分组、开关项和数值项显示在弹出层中，TNX/CE 数值可直接点右侧圆角数值框修改。 |

**支持的数值类型**：`u32`、`u16`、`u8`、`f32`、`f64`、`u64`、`s32`、`s8`、`s16`、`s64`（SFCE `type` 0–9）。

**加载规则**：

- 只读取当前**内容 TID** 目录，不回退到宿主 TID 目录；找不到目录时界面显示无金手指文件，日志记录 `found=0 no cheat dir`。
- 同目录的 `.txt`、`.sfce`、`.tnx` 按文件名顺序合并；协议文本预算约 128KB，最多 96 条、256 条 SFCE 记录。

### Native `.txt` 命名

```text
SD:/switch/sfcheat/cheats/<内容TID>/<BID>.txt
```

- `<BID>` 为内容游戏当前版本 Build ID（16 位十六进制，大小写不敏感，推荐大写），如 `E0F3CCFAF50065AE.txt`；也兼容 `cheat_Cheats.txt`。
- 目录与状态文件：`/switch/sfcheat/state/active.ini`（也兼容旧 `/switch/seedswap/state.ini` 的 `active.<宿主TID>=<内容TID>`）。

## 二、界面与基础操作

- 主面板和「工具」栏全部子页都在仿 TalNX2 的**右侧弹出层**内：CE 内存工具、监视与锁定、指针扫描、调整金手指数值、数字键盘和名称编辑器。
- 触屏：点按触发，拖动滚动列表；方向键/摇杆移动焦点，**A** 切换/确认，**B** 返回。
- 没有运行游戏时只显示“没有运行游戏”。

### Cheat Engine 数值扫描

1. 记下当前数值（如金币 3660）。
2. 在 **Cheat Engine** 选择数据类型（不确定可依次试 `u32`/`u16`/`u8`/`u64`/`s32`/`s64`/`f32`/`f64`）和比较条件，输入当前值 → **First scan**。
3. 回游戏让数值变化，再输入新值 → **Rescan**，重复到剩少量候选地址。
4. 打开候选地址可修改并锁定数值、加入监视，或对该地址进行指针扫描。

### Watch & Lock

- 监视列表显示标签、锁定开关、地址/指针链和当前值；锁定时持续写回设定值，最多 32 项。
- 失效项会标红，可一键删除全部失效项；重复地址可一键清理重复项。
- 详情页可将数值项加入金手指列表（`Add to cheat list…`），保存到 `ce-slot1.sfce` 并自动开启。

### 指针扫描

- 在候选地址上选择进行指针扫描；设置 1–5 级深度与最大偏移（`0x100`–`0x10000`），返回最多 64 条链。
- 指针链结果可查看详情、加入监视/锁定，或加入金手指列表。
- 绝对地址只在本次游戏进程有效；重启后需使用有效指针链。

### TalNX2 `.tnx`

- 把 `.tnx` 放入 `/switch/sfcheat/cheats/<内容TID>/`，重新打开 NX2-Cheat 即可与 `.txt`/`.sfce` 一起列出。
- 分组/开关项可直接切换；数值项点击右侧数值框即可修改。
- `.tnx` 开启或失败时，详细诊断写入 `/switch/sfcheat/logs/overlay.log`（含 `tnxdiag`、`codeio` 行），便于排查读取/匹配/写入错误。

## 三、安装与更新（v1.2.0）

1. 先安装 Switch 2 版 **Ultrahand Overlay**（见文首地址的 `sdout-ounce.zip`）；本发布包不包含它。
2. 将 `NX2-Cheat-v1.2.0.zip` 解压到 SD 卡根目录。v1.2.0 只包含本轮更新的文件：
   - `switch/sfcheat/attach/core.nso` → `/switch/sfcheat/attach/core.nso`
   - `switch/.overlays/sf-cheat.ovl` → `/switch/.overlays/sf-cheat.ovl`
   - kaiHEN 插件 `/kaihen/plugins/sfcheat/sfcheat.nso` 相对 v1.1.1+ 未改动，请保留现有文件。
3. 确认 **kaiHEN 1.0.0** 正在运行，重启主机或重载 HEN 让 Ultrahand 重新扫描 `/switch/.overlays/`。
4. 启动内容游戏 → 呼出 Ultrahand → **Overlays** → **NX2-Cheat**，确认界面显示已连接后逐项开关金手指。

## 四、常见问题

- **看不到 NX2-Cheat**：确认已安装 Switch 2 版 Ultrahand Overlay（`sdout-ounce.zip`）、`sf-cheat.ovl` 位于 `/switch/.overlays/`，替换文件后重启主机或重载 HEN。
- **提示 Incompatible on Switch 2**：确认使用的是本 v1.2.0 包里的 `sf-cheat.ovl`（带 `ULTR2` 签名）。
- **没有金手指文件**：检查目录是否为 `/switch/sfcheat/cheats/<内容TID>/`，文件是否为 `.txt`、`.sfce` 或 `.tnx`，并查看 `/switch/sfcheat/logs/overlay.log`。
- **TnX 项提示无效/err=3/4**：查看 `overlay.log` 中对应条目的 `tnxdiag`/`codeio` 行；常见原因是模式未匹配、读取保护页或冻结指针链解析/写入失败。
- **重启后指针链失效**：绝对地址跨进程会失效，重新扫描有效指针链并删除失效项。
- **32 位游戏**：不支持。
