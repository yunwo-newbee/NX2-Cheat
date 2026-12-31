# NX2-Cheat v1.1.0 — 独立游戏内金手指（kaiHEN 1.0.0）

[English](https://github.com/yunwo-newbee/NX2-Cheat/releases/tag/v1.1.0) | **简体中文**

本版起版本号统一为 **v1.1.0**，取代上一页 v1.0.0。

## v1.1.0 更新内容

- **CE 结果直接变成金手指条目**：在「CE 内存工具 → 监视与锁定」点开某一项（或指针链），选「加入金手指列表…」，在 QWERTY 名字键盘里输入名字，就会写成 `ce-slot1.sfce` 里一个普通 `[名字]` 分组，随后自动重读金手指并开启这一项。
- **追加而非顶替（旧 SFCE 规则）**：多条添加遵循 `docs/SFCE_FORMAT.md` §6 —— 新名字追加到 `ce-slot1.sfce` 末尾（已有的 `GOLD` 等分组保持不变），同名分组只原地替换该分组。单文件上限 8192 字节，超限会提示且不会写入半截文件。
- **升级后首次打开自动合并旧数据**：把 `/switch/seedswap/cheats/<内容TID>/` 中缺少的 `ce-slot*.sfce` / `*.txt` 一次性复制到 `/switch/sfcheat/cheats/<内容TID>/`（旧文件不动）。
- **「调整金手指数值」只列可改数值的项**：只显示真正能改数值的 CE 值型条目（`SFCE` 的 `W` 记录），原生代码型金手指和锁血 / 无敌 / 无限弹药这类纯开关项不会出现。可「设置数值并锁定…」「重命名…」「删除」，也可把有可解析地址的代码型金手指「转成可调数值项…」。
- **数字键盘 / 名字键盘居中重做**：数字键盘 4 列加宽、名字键盘 QWERTY 10 列 + 控制行，都在内容区自绘居中标题、输入框和按键网格，修掉顶部文字叠印。
- **包含 v1.1.x 全部功能**：Atmosphère/Lichii 原生 `.txt`（默认全关、手动开启）与 `SFCE1` `.sfce`；10 种数值类型搜索 / 再次扫描 / 比较；最多 32 项监视与锁定；1–5 级指针扫描（最多 64 条链）；失效监视红字标注并可一键删除；屏幕内快捷键提示；中文 / English 界面切换；SD 卡崩溃日志。

## 指针教程（简版）

1. **搜索地址**：CE 内存工具 → 选数据类型 → 「首次扫描（输入数值）」填游戏里当前数值，回游戏改变数值后「再次扫描」（等于 / 增加 / 减少…）收紧候选。
2. **寻找指针**：点开一条候选 → 「以该地址做指针扫描」；进入指针扫描页点「开始指针扫描」，完成后「查看上次指针链结果」。
3. **添加监视**：在指针链结果里挑一条可用链，选「加入监视（不锁定）」或「加入监视并锁定当前值」。
4. **重启游戏**：退回标题再重新进入游戏，让动态地址失效、指针链重新解析。
5. **到监视页清理**：失效项会标红，点「删除全部失效项（N 项）」；地址重复时点「清理重复监视项（N 项）」。
6. **添加进金手指页**：点开仍然有效的指针监视 → 「加入金手指列表…」→ 输入名字，即追加为 `ce-slot1.sfce` 的 `[名字]` 分组并自动开启，金手指页马上能看到。

## 安装

把包内 `kaihen\` 和 `switch\` 解压到 SD 卡根目录（覆盖旧文件），重启主机或重载 HEN：

| 文件 | SD 卡路径 |
| --- | --- |
| `sfcheat.nso` | `/kaihen/plugins/sfcheat/sfcheat.nso` |
| `core.nso` | `/switch/sfcheat/attach/core.nso` |
| `sf-cheat.ovl` | `/switch/.overlays/sf-cheat.ovl` |

依赖 kaiHEN 1.0.0（`henAddGameModules` 插件接口）。金手指统一读 `/switch/sfcheat/cheats/<内容TID>/`；`/switch/seedswap/cheats/<内容TID>/` 仅作旧文件只读兼容。

校验值（SHA-256）：

- `sf-cheat.ovl` — `B7185638814709DF130A88289A58D478A32225D09CC180E523B47CC6C515A1B6`
- `core.nso` — `092112BC82361279944D3BE47CADF58A2EF32B1D32E9CF6C7849E1E336B69453`
- `sfcheat.nso` — `786D6727AC44FE394D7D64A4701A310936BE70D8B81181985011515144726851`
- `NX2-Cheat-v1.1.0.zip` — `5BA15F4315ED3E5CA89C1FA2E33B2C4D35C2EDF128623714736561999645BED4`

## 致谢

- **libultrahand / Ultrahand Overlay**（ppkantorski）：overlay 界面框架、Switch 2 VI2 渲染与 `/switch/.overlays` 加载
- **nx-ovlloader**：把 overlay 加载进游戏进程
- **kaiHEN 1.0.0**：HEN 插件接口 `henAddGameModules`、空闲 subsdk 注入与 `libkaihen` 运行时
- **libnx / devkitPro（devkitA64）**：Switch homebrew 工具链与系统服务绑定
- **libounce**：`core.nso` 的注入/链接格式
- **Atmosphère**：`.txt` 金手指文本格式与 dmnt cheat VM 参考

## 许可

MIT，详见 [LICENSE](https://github.com/yunwo-newbee/NX2-Cheat/blob/main/LICENSE)。
