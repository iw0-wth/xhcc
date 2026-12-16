# 曦和编译器 · XH Compiler Collection

[English](README.md) · 简体中文

**项目定位**

> 可在 MCU 上运行的跨 OS 模块化编译器集合：多后端交叉编译生成可烧录固件，兼容 make/gcc 语法并接入 make/CC，开发态可由 RTOS harness 调用，通过复制目录添加后端。

曦和编译器（`xhcc`）以 WASI Preview1 应用运行，具备外部目标包、有界 make/GCC 兼容接口和共享 ARM/RV32 标准 ELF 链接器。**MPY 已在实板成功完成资源校验、C 编译和内部 ELF/BIN 链接**；BK7258（NuttX 13.1.1 / WAMR）多源演示工程全流程也已完成。EC600U 已有 7 MiB 版本实测，BK7258 旧 8 MiB 版本数据单独记录，详见[实板结果与内存记录](docs/board-validation-results.md)。复制包目录可扩展已有引擎，任意新 ISA 仍可能需要开发引擎。

运行入口、参数映射、前端/IR/后端、外部 engine VM、包协议及 make 调度的完整说明见[架构与运行逻辑](docs/xhcc-architecture-and-runtime.zh-CN.md)。

## 四个应用

| 应用 | 内容与用途 |
| --- | --- |
| `xhcc.wasm` | 多目标 C 编译器，含有界标准 ARM/RV32 ELF 链接及历史兼容接口 |
| `xhccm.wasm` | 编译器/链接器加进程内 make 子集，编译配方直接调用驱动，不启动 shell 或子进程 |
| `xhlinker.wasm` | 独立标准 ARM Thumb/RV32 ELF32 链接器，不含 C 前端、IR 生成、代码生成后端或 make |
| `xhccn.wasm` | 编译期移除链接功能的多目标编译器，拒绝链接请求 |

编译器应用共享前端、IR 与目标引擎源码。四个命令并列部署在唯一的 `packages/` 树旁，不采用逐后端子 Wasm。默认 general 档每个应用的 **Wasm 线性内存初始/上限为 32 MiB**，面向一般宿主工程；compact 保留原 4 MiB 小型配置，large 为显式 64 MiB。编译 arena、缓冲和 make/link 上限及不同 C 工程的估算见[应用预算档位](docs/general-project-budgets.md)。这些不是实际用量或包含宿主运行时的总任务 RAM。

## 7 MiB 上板编译配置（BK7258 / NuttX 13.1.1）

面向上板编译的 `xhccm` 已有 **7 MiB RAM 线性内存配置**（7,340,032 字节，初始和最大均为 112 个 Wasm 页），保留全部已接入目标架构、C 前端、内置 make 和链接器。它与默认 32 MiB general 档并列，需显式构建：

```sh
python tools/build.py --runtime nuttx-13.1.1 --budget general --profile expanded --target all --arena-kib 3072 --asm-kib 768 --code-kib 128 --memory-mib 7 --linker-profile project --app xhccm
```

输出：`build/wasm/dev/nuttx-13.1.1/general/expanded/all/xhccm/xhccm.wasm`；相邻 `build-config.json` 记录实际参数。编译 arena 为 3 MiB，ASM 缓冲 768 KiB、code 缓冲 128 KiB、Wasm C 栈 128 KiB；make 的请求堆上限为 2 MiB，project 链接器上限为 256 对象、2048 节、32768 符号及 4 MiB 请求堆。arena、缓冲、C 栈及这些堆分配都位于同一个 7 MiB 线性内存内，各限额不是同时保证可占满的独立 RAM 配额。

将此模块与匹配的 `packages/`、可写临时目录和工程资源一起部署到 SD；WAMR 需启用 WASI，并为解释器栈、字节码、WASI/文件系统与 NuttX 任务另留 RAM。**7 MiB 是编译器的线性内存预算，不是包含 RTOS/WAMR 的板端总 RAM。** NuttX 档强制 no-replace，每次需要重建的输出应使用空的新代次；不要用 `-B` 覆盖旧产物。

该预算已通过宿主真实 MPY 140 对象及两条 148 输入内部链接；恢复测试先完成 32 个对象，再仅编剩余 108 个并链接，全复用时零编译、仍重新双链接。MCU 上的 MPY 资源校验、编译和链接现已成功完成；EC600U 的 7 MiB 版本实测数据与 BK7258 的旧 8 MiB 数据分别列于[实板结果与内存记录](docs/board-validation-results.md)。

## 构建与快速使用

除特别说明外，命令均在仓库根目录运行。宿主构建需要 WASI SDK、Binaryen、WABT，桌面运行使用 Wasmtime。请按本机环境配置工具位置，不依赖脚本内的本地 Windows 回退路径。

保留 Python 宿主构建路径：

```sh
# 将 WASI_SDK_PATH 设置为本机 SDK 目录。
# 若工具不在 PATH 中，另设 WASM_OPT 和 WASM_VALIDATE。
python tools/build.py --app all-apps --target all
python tools/xhcc.py --list-tools
python tools/xhcc.py arm-none-eabi-gcc -c examples/add.c -o build/add.o
python tools/xhcc.py armcc --cpu Cortex-M4 -S examples/add.c -o build/add.s
python tools/xhcc.py riscv32-unknown-elf-gcc -c examples/add.c -o build/add-rv.o
python tools/xhcc.py x86_64-linux-gnu-gcc -c examples/add.c -o build/add-x64.o
```

[构建脚本](tools/build.py) 默认 `--app all-apps --target all`。可选单应用 `xhcc`、`xhccm`、`xhccn`、`xhlinker`；`--app both` 保留旧的 xhcc+xhccm 选择。生产输出为 `build/wasm/<app>.wasm`。Python 开发构建及 map 位于 `build/wasm/dev/all/`，非 xhcc 应用各有同名子目录。单目标开发构建不会替换生产多目标模块。

根 [Makefile](Makefile) 默认构建四应用：`make all`，或单选 `make xhcc`、`make xhccm`、`make xhccn`、`make xhlinker`。可覆盖 `PYTHON`、`WASI_SDK_PATH`。脚本支持 `--sdk`、`--wasm-opt`、`--wasm-validate` 及对应的 `WASI_SDK_PATH`、`WASM_OPT`、`WASM_VALIDATE` 环境设置。

另有已执行验证、不调用 Python 解释器的构建路径：

```sh
make -f Makefile.nopy all
```

[Makefile.nopy](Makefile.nopy) 由 GNU make 直接调用 WASI SDK、Binaryen、WABT 和 POSIX shell 工具。Windows 使用 MSYS2 GNU make/Bash 并配置工具路径；`DLL_DIR` 可选提供 SDK 运行库 DLL。模块及 map 位于 `build/nopy/<app>/`，验证后复制至 `build/wasm/`。详见 [有 Python 与无 Python 构建](docs/no-python-build.md)。这是宿主构建路径，不是 xhcc 自举。

Python [桌面适配器](tools/xhcc.py) 发现包并启动编译器，Wasm 命令本身不依赖 Python。需要时设置 `WASMTIME` 或传入 `--wasmtime`。也可直接运行：

```sh
wasmtime run --dir=. build/wasm/xhcc.wasm arm-none-eabi-gcc -c examples/add.c -o build/add.o --memory-report
```

## 配合主机 GNU make 与 Python 生成器

已有项目可以保留主机 GNU make 和 Python 生成器，直接调用 Wasm 编译器/链接器。在项目构建目录将以下配置保存为 `xhcc-host.mk`，按目录关系调整相对仓库路径：

```make
XHCC_ROOT ?= ../xhcc
WASMTIME ?= wasmtime
XHCC_MODULE ?= $(XHCC_ROOT)/build/wasm/xhcc.wasm
XHLINKER_MODULE ?= $(XHCC_ROOT)/build/wasm/xhlinker.wasm
XHCC_CC = $(WASMTIME) run --dir=. --dir="$(XHCC_ROOT)/packages::/packages" --env XHCC_PACKAGE_ROOT=/packages "$(XHCC_MODULE)" arm-none-eabi-gcc
XHCC_LD = $(WASMTIME) run --dir=. --dir="$(XHCC_ROOT)/packages::/packages" --env XHCC_PACKAGE_ROOT=/packages "$(XHLINKER_MODULE)" --target arm
CC = $(XHCC_CC)
LD = $(XHCC_LD)
```

将配置片段和原 Makefile 一起加载，并显式覆盖命令变量，包括 GNU make 内置的 `CC=cc` 默认值：

```sh
make -f xhcc-host.mk -f Makefile CC='$(XHCC_CC)' LD='$(XHCC_LD)' PYTHON=python3
```

上述引号适用于 POSIX shell（含 MSYS2 Bash）。`--dir=.` 预开放当前项目目录，其他源码树需要显式挂载。主机 Python 执行原项目的生成器，GNU make 与 Wasm 命令之间不需要 Python 桥接；[Python 适配器](tools/xhcc.py) 仍可选用。可将 `XHCC_MODULE` 指向其他已构建模块，例如 expanded profile 的仅编译应用 `$(XHCC_ROOT)/build/wasm/dev/expanded/all/xhccn/xhccn.wasm`。若原项目的链接配方使用编译驱动，可配合含链接器的模块改用 `LD='$(XHCC_CC)'`。

C 源文件先用 `-c` 生成 `.o`，再链接。原项目参数与链接配方必须落在受支持的 GCC/ELF 子集内，独立 `xhlinker` 不接受仅编译参数。归档/`-l` 和完整 GNU 链接脚本尚未实现，替换 `CC`/`LD` 不保证任意 make 项目都成功。所记录的 MCU-only MicroPython 配置已在主机及实板完成构建；其他上游配置仍受语言、ABI、运行库和内存范围约束。

## ARM/RV32 ELF 链接与镜像输出

先编译，再链接显式对象。以下最小示例以 `add` 为 ELF 入口演示链接，不是板级启动程序：

```sh
python tools/xhcc.py arm-none-eabi-gcc -c examples/add.c -o build/add.o
python tools/xhcc.py arm-none-eabi-gcc build/add.o --entry add --text-address 0x08004000 --data-address 0x20002000 -o build/add.elf
wasmtime run --dir=. build/wasm/xhlinker.wasm --entry add --text-address 0x08004000 --data-address 0x20002000 --oformat=binary build/add.o -o build/add.bin
```

`xhcc`、`xhccm`、`xhlinker` 共用有界链接核心，接受已支持的小端 ARM Thumb 和 RV32 ELF32 可重定位对象，输出可执行 ELF 或 flat binary。RV32 在编译驱动选择 `riscv32-unknown-elf-gcc`，独立 `xhlinker` 使用 `--target=riscv32`；当前合同为 ELF flags 为零、无 RVC 的 RV32IM/ILP32 soft-float。RELA 处理包含 PC 相对 anchor 配对及经验证的 RELAX 标记，不执行 relaxation。`-T script.ld` 接受受检 MEMORY/SECTIONS 子集，覆盖 Flash/RAM 布局、data VMA/LMA、BSS/COMMON 及部分启动符号赋值。flat 输出按加载地址排列，不填充 Flash 到 SRAM 的巨大地址空洞。GNU ld 对照覆盖两种布局和真实执行、local/weak/strong/COMMON 符号、重定位及镜像字节。

自动 `.c` 编译后链接、混合 `.c` 与 `.o`、归档/`-l`、x86/x86-64 等其他目标标准链接和完整 GNU 链接脚本仍不支持。启动代码、向量表、data 搬运/BSS 清零及运行库由工程提供，生成 binary 不代表可在任意开发板启动。`--ark-compat` 下的历史私有 ARKOBJ 链接、IR/LTO 和部分镜像输出仍为独立接口，不表示标准 ELF 或 GCC LTO 兼容。RV32 对象保留 RX text、可写 data、NOBITS BSS 及对应节的 RELA，xhcc/Clang 混合对象已在两种布局执行。详见 [链接器合同](docs/elf-linker-first-stage.md)、[RV32 重定位](docs/rv-elf-relocations.md)、[RV32 对象节](docs/rv-elf-sections.md) 与 [进度和规划](docs/progress-and-roadmap.md)。

文件输出使用临时存储和选定的发布策略。一般宿主构建支持成功后替换目标；冻结的 NuttX 13.1.1 档强制 no-replace，需要使用未占用的新输出代次。不承诺 fsync/崩溃持久性，stdout 不具原子性。

## SD 部署与 make

构建四应用后部署：

```sh
python tools/deploy_sd.py
python tests/test_sd.py
```

[部署脚本](tools/deploy_sd.py) 默认写入 `../sd/xhcc/`，可用 `--sd <directory>` 覆盖。安装四个并列应用、共享包、含 `memory.ld` 与 `Makefile.link` 的生成示例及 `installation.json` 清单。以下命令在**部署目录内**运行，并将此目录映射为 guest `/`：

```sh
wasmtime run --dir=.::/ --env XHCC_PACKAGE_ROOT=/packages xhccm.wasm make -C examples/make-demo all
wasmtime run --dir=.::/ --env XHCC_PACKAGE_ROOT=/packages xhccm.wasm make -C examples/make-demo -f Makefile.link all
wasmtime run --dir=.::/ --env XHCC_PACKAGE_ROOT=/packages xhlinker.wasm -T examples/make-demo/memory.ld --oformat=binary examples/make-demo/first.o examples/make-demo/second.o examples/make-demo/entry.o -o examples/make-demo/firmware.bin
```

使用 make 的 `-C` 时保持 `XHCC_PACKAGE_ROOT` 为 guest 绝对路径。`xhccm make [TOOL] ...` 注入默认 `CC`；命令行 `CC=...` 优先于普通赋值，显式 `override` 赋值优先。配方中写明的编译器名直接选择该工具。`LD=xhlinker` 也在进程内分派至同一共享链接 CLI，ARM 与 RV32 两源编译为对象后链接的配方有独立执行测试。RV32 传入 `--target=riscv32`，`-C` 后链接器包根路径应保持绝对路径。

make 子集支持 24 个文本/控制/诊断函数、变量与替换引用、`override`/`undefine`、include、有界条件、显式/模式/后缀规则、order-only 依赖、依赖文件及增量/强制构建。自动变量含 `$?`、`$|`、`$+`；`$+` 按 GNU 声明顺序保留普通依赖重复项，带配方声明优先。目标与模式变量向前置依赖继承，退出作用域恢复；模式由宽到窄应用，随后应用显式目标变量。多个显式目标可共享配方，但各自独立检查 mtime，使用各自 `$@` 和变量。

`-j1` 为串行，其他并行数拒绝。grouped `&:`、多目标变量声明、多个模式目标共享配方、环境导入/export、递归 make 和 shell 脚本不支持。支持的编译/链接配方在进程内运行，字面文件命令有界。`.DELETE_ON_ERROR:` 显式启用后，在未忽略的失败时删除新建/mtime 改变的普通目标；未改文件、目录及 `.PRECIOUS` 匹配保留。变化检测为 mtime 快照，不是内容哈希。准确范围见 [make 子集](docs/make-subset.md)。仓库 SD 自动化测试属于桌面部署模拟；实板验证进展另见下节。

## 目标与语言范围

机器目标 `-c` 输出标准 ELF `ET_REL`，C 后端输出供另一编译器处理的源码。

| 目标 | 当前范围 | 主要边界 |
| --- | --- | --- |
| ARM（32 位） | Cortex-M3/M4/M7/M33 Thumb-2；M0/M0+/M1 首阶段 Thumb-1 局部标量子集 | 无 hard-float 参数 ABI；Thumb-1 限制见下；M23 不支持 |
| RISC-V（32 位） | RV32IM、ILP32、软件浮点辅助调用 | 无 RV64 或硬浮点 ABI |
| x86（32 位） | ILP32、标量 SysV 子集和 xhcc 聚合 wire | 不保证完整 GNU 聚合 ABI |
| x86-64（64 位） | LP64、标量 SysV/SSE、已测变参及可选有限聚合 | 非完整原生 SysV 聚合互操作 |
| C 源码输出 | IR 生成 C 文本 | 不是 wasm32 输出后端 |

首阶段 Thumb-1 路径使用低寄存器、按字节构造常量、局部标量运算、短控制流与直接调用。生产 `-S` 已有 GNU Cortex-M0 汇编器及 CPU 执行检查，`-c` 输出带 ARMv6-M 属性的 Thumb-1 对象。有符号/无符号整数除法与取模通过 AEABI helper 调用实现，已有 GNU Cortex-M0 汇编、外部 ARMv6-M libgcc 及 CPU 执行测试。helper 运行库须显式提供，内置归档提取尚不支持。原始 SDIV/UDIV 指令在 M0 上仍非法；全局变量、字符串、浮点及超出子集的长分支明确失败。这不代表完整 Thumb-1，也不代表所有 ARM 架构已具备固件全流程。Thumb-2 保留 base AAPCS 与受检 soft/softfp 支持。

前端继承 arkcc 的 C99 实现，带 ARMCC 扩展及有限 C11 关键词子集：`_Alignas`、`_Alignof`、`_Static_assert`、`_Generic`、`_Thread_local`、`_Atomic`。原生 TLS 明确拒绝，原子操作有目标/运行库边界。基本/ARMCC asm 按目标支持；GNU 扩展 asm 支持一个 32 位 `=r` 输出、最多两个 `r/i` 输入及 `memory/cc` clobber。详见 [目标](docs/targets.md)、[功能限制](docs/feature-parity.md) 与 [对象文档](object/README.md)。

工具别名及 GCC/armcc 风格选项提供有界兼容，不代表完整 GNU GCC 或商用 ARM 编译器。现代驱动支持预处理、汇编/对象输出、诊断、依赖、有界 response 文件与多源顺序编译。未知或未实现选项报错，不提供全部 GCC 参数及 DWARF ELF 输出。

### x86-64 实验性 ABI 计划

`-frecord-sysv-abi` 记录参数/返回元数据；`-fuse-sysv-abi-plan` 记录并消费认证计划，两者仍默认关闭。具名参数/返回支持标量、自然对齐 1–8 字节整数/指针结构体、部分纯浮点结构体（float、两个 float、double）、严格 LP64 16 字节 LL/LD/DL/DD 双字段及自然对齐 8 字节 `{int,float}` / `{float,int}`。use 模式拒绝 packed、位域、union、数组、变参聚合和其他未认证形状；其余可记录计划仍仅供检查。

测试覆盖 Clang 双向互操作、寄存器 bank 耗尽时整对象回栈、精确尺寸边界/canary、结果缓冲及经 legacy LTO 的私有 IR 保存重载。校验版本化源类型资格、ABI 身份、规则指纹与保留的函数签名，等价计划可有不同索引。调用点实参类型尚未完整保留，不构成任意 IR 安全保证。IR v2 持久化计划，v1 读取为无计划。详见 [ABI 合同与执行证据](docs/abi-plan-ir-v2.md)。

## 外部后端、内存与自举

[包协议](docs/package-protocol.md) 注册工具别名、CPU、ABI 合同、头文件、选项与规则，既有引擎继续消费外部规则。独立的版本化外部程序通路允许第三方实现新 ISA 的有界整数子集，无需把该 ISA 加到原生 registry：包程序掌握 lowering、标量 ABI 过程、编码及重定位事件。[程序 C 前端](docs/program-c-frontend.md) 已接通三个编译应用的 `-c` 与语法检查；[运行时样例](examples/third-party/engine-programs/README.md) 用固定宿主验证两个独立 ISA、各两种 CPU。专用 xhlinker 也已接通数据形式的[链接描述与重定位规则](docs/generic-engine-link.md)，[集成样例](docs/external-link-example.md)覆盖真实 C 到 ELF/binary 的执行。这不等于任意 C/ABI 覆盖；旧原生引擎仍有 C 政策。详见[验收计划](docs/third-party-engine-v1-plan.md)、[外置化状态](docs/backend-externalization.md)与[后端移植指南](docs/skills/port-backend/SKILL.md)。

模块的非共享 wasm32 线性内存包含静态数据、C 栈、arena 与 libc 堆；默认 general 为 32 MiB，compact 为 4 MiB，large 为 64 MiB。另有针对 NuttX 的显式 7 MiB 线性内存 / 3 MiB arena 候选，已在宿主完成真实 MPY 140 对象、两条 148 输入内部链接及收据续编验证。运行时结构、字节码、宿主栈、WASI 和文件系统缓冲还会增加总任务 RAM，因此不能把 7 MiB 线性内存等同于板端总用量。详见 [资源测量](docs/resource-budget.md)。

目前**没有 wasm32 输出后端，也未完成 Wasm 自举**，这些 Wasm 应用由宿主 Clang 构建，前端/sysroot/runtime 和内存工作仍待完成，见 [Wasm 后端与自举计划](docs/wasm-bootstrap-plan.md)。

默认 XHCC 文件路径已将源文件/include 经有界预处理 sink 写入宿主/SD 文件系统 spool，再由窗口 lexer 读取。该路径启用后已通过四应用完整兼容回归，专项测试还覆盖超过 1 MiB 的主文件/include 尾部在 ARM/RV32 执行，以及超过 1 MiB 的预处理输出。该路径需要可写临时存储，token、宏和 asm span 仍有上限，AST/IR 内存仍随程序复杂度增长。大翻译单元与内置 make 已支撑所记录 MCU-only MicroPython profile 的宿主完整构建、内部链接、收据分代续编和有限 Reset/REPL 仿真；实板证据及主机预准备边界见下节。MPY 实板校验、编译与链接已完成，后续继续优化 RAM、资源访问与恢复效率；这些结果不代表任意上游配置均受支持。见 [流式前端与原始 Makefile 验收计划](docs/streaming-frontend-plan.md)。

## 实板结果与 MPY 预准备

在 BK7258 上运行的 NuttX 13.1.1 / WAMR 已完成多 C 文件 demo 的**资源校验 → 实际编译 → 内部链接 ELF/BIN → 产物验证**。板上生成的对象和固件已导出核对，覆盖跨文件调用、头文件及 const/data/BSS，ELF 入口和装载镜像与 BIN 的一致性通过验证。这已是实际 MCU 执行证据，超出了桌面 SD 模拟。

**MicroPython（MPY）已在实板成功完成资源校验、编译和链接，维护者已亲自测试确认。** EC600U 的构建通过多次续编完成，累计约 2～3 天，无法精确拆分为单次连续运行耗时。早期 SPI 读卡、文件系统和操作系统访问故障是历史过程，不再作为“板上大工程编译仍未实现”的当前结论。

标准 WAMR 的典型整体占用约为 8～9 MiB 量级，具体统计范围和版本见[实板内存表](docs/board-validation-results.md)。BK7258 的旧 8 MiB 传统解释器记录为 PSRAM 已用 9,740,240 B（约 9.29 MiB），同一快照合并堆约 9.51 MiB；优化过 SHA 的非标准快速 WAMR 约 11 MB，**同样是旧 8 MiB 版本**。EC600U 的 **7 MiB 版本**三源工程完成阶段采样为 8.54 MiB；独立 `--help` 的 USER heap 高水位为 8.77 MiB，二者不得混作同一场景。

MPY 的构建依赖主机 Python 生成必要文件；当前工作流先在主机运行原项目 Python 生成器，再把所需预准备资源部署到 SD。**C 编译与链接确实由 XHCC 执行**，不是主机参考对象替代；纯链接阶段包则会明确标注其对象由主机上的 XHCC 生成。未来考虑嵌入 MicroPython 内核供内置 make 调用，以运行不太复杂的 Python 构建脚本；这是规划，当前尚未内置 Python 解释器，也不承诺兼容全部 CPython 脚本。

恢复功能已有完成对象收据复用和显式资源校验检查点。默认资源门仍全量 SHA；检查点只有显式确认冻结包后才按文件属性复用已完成项，同大小/同时间戳的内容修改可能无法检测。坏块、身份不匹配和未完成项会回退重验，目录仍重新校验。详见 [资源与检查点合同](docs/prepared-project-resources.md)、[make 与收据续编](docs/make-subset.md)。

## 验证与许可

```sh
python tools/test.py
python tests/test_four_apps.py
python tests/test_sd.py
python tools/resource_report.py --self-test --json build/reports/resources.json --markdown build/reports/resources.md
```

执行测试前构建，SD 测试前部署。相关检查需要 GNU ARM 工具、Unicorn、pyelftools 和合适的 Clang/LLVM；缺少参考工具时可能跳过，跳过不构成互操作证据。报告描述实测产物快照，不是固定体积规格。

xhcc 自有新增内容采用根目录的 [MIT 许可](LICENSE)，版权声明为 `Copyright (c) 2026 Taohan Wang <tianqi2021_001@163.com>`。初始前端、IR 与 ARM 发射器源自 MIT 授权的 arkcc；其原始版权声明与完整许可原文保存在 [LICENSES/arkcc/LICENSE](LICENSES/arkcc/LICENSE)，分发该软件或其重要部分时须一并保留。详见 [来源与许可范围](NOTICE.md) 和 [许可目录](LICENSES/README.md)。独立第三方后端包可使用自身许可证；核心单纯读取包的数据或规则，不会因此当然改变核心的 MIT 许可。具体组合的义务取决于代码复制、实际链接、分发关系及适用许可证。目标扩展依据公开 ISA/ABI/对象规范独立实现，通过外部编译器验证，不将 GPL 编译器实现代码复制混入本项目。
