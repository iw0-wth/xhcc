# 应用内存档位与一般 C 工程容量

本页区分已测量的工程需求与容量规划。项目总文件数、总代码行不能直接换算成编译 RAM；普通顺序编译主要取最难翻译单元的峰值，IPO、make 图与链接另有共存数据。增加 RAM 不会增加 C++ 支持，也不会自动补齐 Makefile、语言、ABI 或链接功能。

## 默认与可选档位

| 档位 | 线性内存初始/最大 | 编译 arena | ASM 缓冲 | CODE 缓冲 | make 图请求上限 |
|---|---:|---:|---:|---:|---:|
| compact | 4 MiB | 1 MiB | 128 KiB | 32 KiB | 64 KiB |
| general（默认） | 32 MiB | 16 MiB | 2 MiB | 1 MiB | 2 MiB |
| large（显式选择） | 64 MiB | 32 MiB | 4 MiB | 2 MiB | 4 MiB |

以上是上限配置，不是每次实际使用量；当前构建的 initial 等于 maximum。arena、ASM、CODE 是固定保留空间，make 图是按需分配并受请求总量限制。三种编译应用共享同类档位，make 图限额仅适用于 xhccm。独立 xhlinker 不包含前端及其固定缓冲。

```text
python tools/build.py --app all-apps
python tools/build.py --budget compact --app all-apps
python tools/build.py --budget large --app all-apps
```

显式 `--memory-mib`、`--arena-kib`、`--asm-kib`、`--code-kib` 覆盖档位值。compact、large 和 expanded 开发配置隔离保存，不覆盖默认 general 发布文件；`--print-artifacts` 可查看实际路径和有效预算。无 Python 构建入口提供相应 `BUDGET` 选择。

默认 general 的链接计数上限为 256 objects、4096 sections、65536 symbols、2 MiB names、12 MiB 请求 heap、4 MiB 输出。compact 保留原小型边界；显式 project linker profile 保留历史工程实验配置。各项独立上限不保证能同时全部打满：最终仍受应用线性内存、分配器、输入文件及脚本暂存成本限制。xhcc/xhccm 内部链接还和编译静态区、make 图共存，不能把独立链接器预算另加到同一进程。

## 已测量依据

历史 MicroPython MCU 专用编译器档位为 4 MiB 编译内存池、7 MiB 线性内存、1 MiB ASM、256 KiB CODE，已完成 140 对象、148 输入固件、Reset 和有限 REPL 仿真；当时最大 arena 为 3988368 字节、汇编文本生成需求（含 NUL）628947 字节、最大 CODE 81190 字节。后续完整 xhccm 主线已降到 3 MiB 编译内存池／7 MiB 线性内存，全部 140 个翻译单元的编译内存池最高用量为 2812752 字节，并完成两条 148 输入内部链接及收据续编。2026-12-16 用户已确认 MPY 实板资源校验、C 编译和内部 ELF/BIN 链接成功，见[实板总表](board-validation-results.md)。这些都是指定输入、编译选项和资源集合的通过档位，不是一般项目最大需求。

通用默认 arena 16 MiB 约为上述历史 3988368 字节实测的 4.2 倍，ASM/CODE 也保留明显余量。选择 32 MiB 是面向桌面/较大宿主的容量规划，不是已证明 MCU 只需 32 MiB 总 RAM；Wasm 引擎、WASI、宿主栈与文件缓存均另计。详细实测与限制见[资源预算](resource-budget.md)。

## 按最难 TU 估算

下表除 MicroPython 实测外均为工程规划范围，并非对多个仓库实测的统计分布或成功保证。

| C 工程形状 | arena/TU 估算 | ASM / CODE 估算 | 建议 |
|---|---:|---:|---|
| 小型驱动、MCU 组件、适量寄存器头 | 0.25–2 MiB | 32–512 KiB / 8–128 KiB | 默认 general；compact 须逐 TU 测量 |
| 中等 C 库、RTOS 组件、较深头文件 | 2–8 MiB | 0.25–2 MiB / 64–512 KiB | general，注意 umbrella/unity TU |
| 解释器、宏/生成头密集、复杂 switch 和类型 | 4–16 MiB | 0.6–4 MiB / 80 KiB–1 MiB | general 起步；实测超限时选 large |
| 巨型生成 C、状态机、初始化表或单一大 TU | 16–64+ MiB | 2–16+ MiB / 0.5–4+ MiB | large 起步，可能仍需拆 TU 或显式预算 |

arena 主要由 AST、Type/字段/参数、宏和名字、保留 IR、初始化器及对象 metadata 决定。文本输入通过 spool/窗口传输，不应把全部源/头文件字节都计成同时驻留 RAM。当前仍有 PP 单元长度、宏参数数、IR builder、递归栈等独立限制；只增大线性内存不能解除这些限制。

make 图和链接按照整个工程规模增长。约一万个带字符串/配方的普通显式目标可能需要 3.3–4.3 MiB 请求 heap（布局推算，未实测），因此 general 的 2 MiB make 图并不承诺支持任意万目标工程。TEXT、WORDS、依赖深度与 GNU make 兼容性仍是独立功能边界，已验收的 MicroPython 声明配置不能替代任意原始 Makefile 的兼容性验证。实板总量按版本与任务分别报告：BK7258 旧 8 MiB 版本的传统解释器／适配快速解释器数据不能套到 7 MiB 版本；EC600U 已有 7 MiB 版本实测，见[实板总表](board-validation-results.md)。
