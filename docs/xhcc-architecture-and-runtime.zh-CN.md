# XHCC 架构与运行逻辑：从命令、包和 C 源码到目标文件

本文以提交 `41b01b8` 的实现为基线，并纳入本次四应用构建依赖修正（SHA-256 同时提供给独立编译器与 make 应用），说明 XHCC 当前怎样运行、各层怎样交接，以及“通用后端”和“内置解释器”分别指什么。阅读者不需要先了解编译器实现；示例从工程构建命令开始，逐步进入前端、IR、后端、链接与资源管理。

这里的 **run** 有两个容易混淆的含义：一是宿主运行 XHCC 编译器，二是目标 CPU 运行编译出来的程序。通常的工作流程是前者生成 `.o`、ELF 或 BIN，再由板上启动代码或仿真器执行后者。编译成功本身不代表宿主已经执行目标程序，也不代表产物已经烧录到 MCU。

本文核对了源码与配置，没有为编写本文重新构建、运行固件或执行性能测试。实板结果来自用户 2026-12-16 的验收报告：MPY 资源校验、C 编译与内部 ELF/BIN 链接已成功，统一见[实板总表](board-validation-results.md)。

## 1. 先看整个系统放在哪里

XHCC 的主要实现是 C。它可以编成主机原生程序，也可以编成 WASI Wasm 应用。选择 WASI 时，WAMR、Wasmtime 等外部宿主负责加载 Wasm、提供线性内存和文件访问；XHCC 在这些能力之上读源码、加载包、生成目标文件。

包放在编译器外部目录，保存头文件、CPU/目标描述、指令模板、编码和重定位等资源。包不会天然变成一个独立进程，也不意味着每个目标都有一份前端。默认多目标构建共享一份 C 前端和原生 IR，再选择已经编入模块的目标后端；另有一条受限的外部 engine-program 路线。

```mermaid
flowchart TB
    U[用户工程：C / 头文件 / Makefile / 链接脚本] --> H
    P[外部 packages：manifest / 规则 / include / runtime] --> H
    subgraph H[原生进程，或外部 WAMR / Wasmtime 中的 XHCC Wasm]
        E[四种应用入口] --> D[命令驱动与包选择]
        E --> M[make 子集：依赖图与串行调度]
        M --> D
        D --> F[共享 C 前端]
        F --> I[原生 IR 与优化]
        I --> B[已编入的 ARM / RV32 / x86 / C 后端]
        F --> A[受限 C AST 适配器]
        A --> N[中性整数 IR]
        N --> V[有界 engine-program VM]
        B --> O[目标文件写入]
        V --> O
        M --> L[有界 ELF 链接器]
        D --> L
    end
    O --> OBJ[目标 .o]
    OBJ --> L
    L --> IMG[ELF / BIN]
    IMG --> CPU[另行加载后由目标 CPU / 仿真器运行]
```

WASI 的目录映射决定编译器能看到哪些路径。桌面 Python 适配脚本只是帮助发现包、组织 argv 和启动 Wasmtime；编译器实际编译时仍进入 C 驱动。板上宿主也可以直接传入相同参数，无须 Python 常驻。

主要证据：[构建脚本](../tools/build.py)、[桌面启动适配器](../tools/xhcc.py)、[WASI 文件适配](../src/platform/wasi/flash_fs_host.c)。

## 2. 四个应用是什么关系

四种应用是同一仓库的不同编译组合，不是一次普通编译必须依次启动的四个阶段。

| 应用 | 实际入口与用途 | 编译组成的关键区别 |
| --- | --- | --- |
| `xhcc` | `main → xh_driver_main`；处理编译命令，也有现代 ARM/RV32 纯对象链接分支 | 包含前端、IR、目标后端和链接支持，不含 make 调度器 |
| `xhccm` | `main` 检查第一个参数是否为 `make`；是则进入 `xh_make_main`，否则进入 `xh_driver_main` | 包含 make；驱动以 `XH_DRIVER_NO_MAIN=1` 编译，避免两个 `main` |
| `xhccn` | 与普通编译驱动相同，用于不带链接器的编译模块 | 排除 `src/link/`，并对相关单元设置 `XH_WITH_LINKER=0`，链接请求明确失败 |
| `xhlinker` | 独立 `main → xh_linker_main`；输入已有 ELF 目标文件 | 构建脚本使用明确的链接源码白名单，排除 C 预处理、lexer、parser、sema、IR 和代码生成器 |

例如 `xhccm make` 进入调度器后，编译配方可以直接调用同一模块里的 `xh_driver_main`，链接配方可以直接调用 `xh_linker_main`。它们是同步函数调用，不必为每个 `.c` 再加载一次 Wasm。

构建时还有目标裁剪：`all`、`arm`、`riscv32`、`x86`、`x86_64`、`c`。目标裁剪与四应用裁剪是两个维度；并且当前小型配置头仍保留 ARM 作为部分核心对象接口依赖，不能简单理解成“目标名以外所有 ISA C 文件都消失”。

入口证据：[编译入口](../src/driver.c#L528)、[make 入口](../src/make/main.c)、[独立链接入口](../src/link/main.c)、[构建源码筛选](../tools/build.py#L77)、[目标与容量配置头](../include/xh_small.h)。

## 3. 一个 GCC 风格命令怎样被接住

下面是在仓库根目录、已安装 Wasmtime 且已有相应模块时的调用形式：

```sh
wasmtime run --dir=. build/wasm/xhcc.wasm arm-none-eabi-gcc \
  --package-root packages -mcpu=cortex-m3 -O1 -Iinclude \
  -DAPP_MODE=1 -MMD -MF build/main.d -c main.c -o build/main.o
```

也可由桌面适配器启动：

```sh
python tools/xhcc.py arm-none-eabi-gcc \
  -mcpu=cortex-m3 -O1 -c main.c -o build/main.o
```

这里的 `arm-none-eabi-gcc` 是交给 XHCC 的**工具别名参数**。它通过包清单匹配 ARM 配置，不是让 XHCC 在操作系统中寻找并执行 GNU GCC。只有工程明确另行使用 GNU 工具时，才涉及真正的 GNU 编译器。

驱动按以下次序把字符串变成编译请求：

1. 初始化 `g_config`、诊断策略与固定大小的驱动存储。
2. 展开 argv 中的 `@response` 文件，检查总字节、参数数、嵌套层数与路径循环。
3. 提取驱动自己管理的收据参数；若首个展开参数为 `--ark-compat`，转入旧接口。
4. 识别工具名与最前面的 `--package-root`，先验证包，再加载该包可选的参数别名规则。
5. 调用 `xh_package_options_map` 做有界、数据化的 token 改写；改写结果不会再次展开 `@`。
6. 先读取 `-config` 指定配置，再解析整套命令参数，形成 `ArkOptions`，因此 CLI 可以覆盖配置默认值。
7. 用 `xh_package_apply` 安装 include 与规则路径，检查 CPU、ABI、数据宽度和请求模式。
8. 根据源码、对象文件或 program 包类型分派，成功后处理依赖发布及可选收据。

```mermaid
flowchart LR
    A[argv 与 response 文件] --> R[展开与有界检查]
    R --> K{首项 ark-compat?}
    K -->|是| OLD[旧 CLI]
    K -->|否| PK[按 tool 查 package]
    PK --> MAP[包 options token 改写]
    MAP --> CFG[config 默认值 + 通用 CLI 解析]
    CFG --> OPT[ArkOptions + 包资源 + CPU/ABI 验证]
    OPT --> Q{请求种类}
    Q -->|原生 C 编译| FE[ark_compile → 前端与原生后端]
    Q -->|program 包 C 子集| EP[compile_program_package]
    Q -->|纯对象链接| LD[ARM/RV32 ELF link]
    Q -->|查询| INFO[输出工具信息]
```

包改写支持 flag、独立值和 joined 三种规则，且不能改选包根、目标或位宽。规则不是任意脚本；匹配不到的 token 仍交给通用驱动，驱动不支持的选项会报错。当前 ARM/RV32/x86/C 清单并未声明 `options=`，不能把“支持这个扩展字段”写成“这些包已经全部依赖外部参数映射”。

response 文件路径（包括嵌套文件）相对于进程 cwd，不是自动相对于包含它的 response 文件。当前限制是最多 512 个参数、32 KiB 参数存储、64 KiB response 读取量、8 层嵌套、64 个源码输入；这是错误可诊断的上限，不是自动扩容。

参数证据：[驱动顺序](../src/driver.c#L528)、[包选项改写](../src/cli/package_options.c)、[驱动容量](../include/xh_driver.h)、[配置读取](../src/core/config.c#L207)。源码中的核心配置名是 `g_config` 与 `config_*`，没有必要据概念名称虚构一个独立 `xh_config` 子系统。

## 4. 包如何把 tool、目标和资源连接起来

包扫描器读取包根下各一级目录的 `package.ini`。目录名必须与 `id` 相同，工具别名必须能唯一解析，清单版本、路径与能力声明必须通过检查。清单是受信配置意图；格式校验和 SHA 校验都不自动构成包作者认证。

当前几个真实清单的关键内容如下：

| 包 | 工具别名与默认身份 | 外部资源与含义 |
| --- | --- | --- |
| [ARM 清单](../packages/arm/package.ini) | `arm-none-eabi-gcc,armcc`；`arm/cortex-m3/aapcs-soft` | `arm.rules`、encoding、object、relocations、target、cpus；未显式写 `engine`，由既有原生目标路径处理 |
| [RV32 清单](../packages/riscv32/package.ini) | 两个 `riscv32-*-elf-gcc` 别名；`riscv32/rv32im/ilp32` | `engine=rv32-rule-v1`，encoding、selection、object、relocations、target、templates |
| [x86 清单](../packages/x86/package.ini) | `i686-linux-gnu-gcc,i386-elf-gcc`；`x86/i386/sysv-ilp32` | semantic selector、ABI decision、模板、编码、对象、重定位与目标描述 |
| [C 清单](../packages/c/package.ini) | `xh-c-gcc`；`c/generic/host-c` | C 文本模板与目标描述；它生成 C 文本，不能当成 MCU 机器目标文件后端 |

`requires=` 声明宿主必须理解的 schema/capability；未知能力直接拒绝。`target_description` 确定 pointer/long/IR 字宽、varargs 等模型；`object` 提供 ELF class、machine、flags 与重定位编号映射；`relocations` 提供补丁规则。它们分别解决不同问题，不能互相替代。

`include` 进入目标标准头搜索路径，并不意味着完整 libc 实现已经静态打入 XHCC 或自动链接。包中的 runtime 源码、预生成资源、头文件以及用户工程对象仍须按工程计划提供；声明函数和提供函数实现是两件事。

复制一个已有 ARM 包并修改合法别名/CPU/模板，可以在既有引擎支持范围内改变选路与生成结果。复制后必须保持目录与 `id` 一致、避免 tools 冲突、提供所有必需资源，并满足模块已编入的目标限制。只改 `target=some-new-isa` 不能让原生注册表出现一个新后端。

另一种 `engine=program-v1` 清单可以指定不在原生 ISA 名单内的目标、CPU 与 `abi=engine:<数字>`，但必须提供合法 engine program，且不能混入原生模板/编码等另一套资源字段。这是后文的受限扩展路线。

实现证据：[清单解析、能力与目标验证](../src/packages.c)、[包应用与资源路径](../src/packages.c#L316)、[原生后端注册](../src/backend/registry.c)。

## 5. C 源码在前端与 IR 中经历什么

C 前端负责理解 C，而后端负责把已理解的程序变成某个目标的实现。前端仍需要目标数据模型：例如指针大小、`long` 大小、对齐与 varargs 约定会影响 `sizeof`、结构布局与调用降低，因此“共享前端”不等于“完全不知道目标 ABI”。

```mermaid
flowchart TB
    S[C 源码与 include] --> PP[预处理：宏 / 条件编译 / include]
    PP --> SP[预处理临时 spool]
    SP --> LX[窗口 source reader 与 lexer]
    LX --> PA[parser → AST]
    PA --> SE[sema → Type / Symbol / 已类型化 AST]
    SE --> CH{后端路线}
    CH -->|原生| IG[irgen → IrProgram]
    IG --> OP[pipeline：检查 / 常量折叠 / DCE / CFG 等]
    OP --> EM[ArkBackend.emit_asm]
    EM --> AS[内置目标汇编器]
    AS --> OW[对象元数据 + ELF writer]
    CH -->|program-v1| CA[C adapter → 独立中性 IR]
    CA --> VM[engine host 验证 + program VM 生成事件]
    VM --> EW[通用 ELF32 RELA object sink]
    OW --> OUT[目标文件]
    EW --> OUT
```

现代 XHCC 的预处理输出先写到临时 spool，再由有界窗口 reader 给 lexer 按需读取。这样避免要求整份预处理文本一直占据单一大 RAM 缓冲，但**没有**把整个编译器改造成逐行流式编译：AST、类型图、原生 IR 和多种元数据仍在内存中。

parser 生成 AST，sema 检查类型、声明、符号与表达式合法性。出错就停止，不继续用错误树生成机器码。AST lint 由流水线表控制；通过后原生路径调用 `irgen_program`，形成函数、全局对象、指令、调用参数及 ABI 等 IR 数据。

原生 IR 是偏栈式的指令模型，包含立即数、符号名、类型及布局/调用元数据。它不是源代码文本，也不是目标 CPU 指令；后端要据此分配帧槽、组织调用和返回、选择运算序列并形成汇编。不同目标共享 IR 结构，但某些标志已携带目标数据模型与 lowering 结果。

优化由 `pipeline_run_ir` 按表执行，受 `-O`、pipeline profile、单独开关和编译时 feature 共同控制。常量折叠、死代码清理、控制流分析及其他优化会变换 IR；它们不是在解释执行用户 C 程序。`--ipo` 合并多个单元后再运行一次整体流水线；可选对象 IR 的序列化位置也专门避免重复优化。

前端返回之后，预处理 spool 和 reader 会关闭，符号容器可以释放，但 IR 仍借用 arena 中的名称与 Type，不能在这个边界随意清空整个 arena。对象写入还可能同时读取汇编器标签/重定位和 IR 全局初始化数据，必须等对象完成后再回收其依赖。

证据：[前端 spool 与 reader](../src/core/compiler.c#L2140)、[parse/sema/IR 生命周期](../src/core/compiler.c#L2380)、[原生 IR 定义](../include/ir.h)、[流水线表](../src/ir/pipeline.c)、[窗口 reader](../src/frontend/c/source_reader.c)。

## 6. 发射、汇编、对象与链接不能混为一步

原生 `ArkBackend` 主要提供 `emit_asm`、`assemble`、`link` 回调。常规 C 路径先生成汇编文本，再由内置汇编器得到机器码，最后对象 writer 将节、符号、初始化数据和重定位组合成目标文件。这些阶段不需要外部 GNU assembler 帮忙。

`-S` 请求保存汇编文本，`-c` 请求目标文件；现代接口需要显式选择 `-E`、`-S`、`-c` 或仅语法检查等模式。它不会把一条无模式的 `main.c` 命令自动变成完整编译链接。当前也拒绝把 `.c` 与 `.o` 混在同一现代驱动请求中。

以 ARM 为例，对象 writer 直接消费真实汇编器和 IR 信息，用 bounded spool 按布局写 ELF32 little-endian REL 对象；它不是先生成一个丢失信息的私有对象再猜测还原 ELF。RV32/x86 使用各自对象路径，当前部分 writer 仍需内存序列化，不能把 ARM 的 spool 改进推广成所有后端已全部串流。

单独 `.s`、`.S`、`.asm` 输入在 core 中有直达汇编器的路径，会跳过整个 C 预处理/词法/语法/语义/IR 流程；`.S` 在这里不代表自动走 GCC 的“大写后缀先 CPP”约定。现代 `xh_driver_main` 入口明确只接受 `.c` 编译和 `.o` 链接，直接拒绝这些汇编后缀；core/旧兼容入口能力与公开现代命令能力不能等同。ARM ELF writer 对没有 IR 数据布局合同的原始汇编还有额外拒绝，不能凭 core 有分支就承诺任意 GNU `.S` 都能编译。

现代驱动的纯对象链接先确认目标为 ARM/RV32，再释放可重载规则缓存、重置已完成编译的 arena，进入 ELF 链接器。make 的显式 `xhlinker` 配方同样在进入独立链接器前释放规则缓存；编译各 TU 时则可以继续复用规则，减少重复 SD 读取。

规则缓存释放包含 semantic、ABI、typeclass、encoding、sequence、object、target、relocation 和 template 表。释放动作有明确工具边界，不能任意插到 emitter/对象 writer 中间，因为活跃结构仍可能引用这些表。

证据：[后端接口](../include/backend.h)、[发射入口](../src/core/compiler.c#L3821)、[ARM 对象 writer](../object/arm_elf.inc)、[其他对象 writer](../object/target_elf.inc)、[汇编输入路径](../src/core/compiler.c#L2646)、[链接前释放](../src/driver.c#L1034)、[缓存释放集合](../src/backend/rules/cache.c)。

## 7. “中性接口”与“内置解释器”具体是什么

必须分开以下几种运行机制：

| 名称 | 实际解释或处理的东西 | 所处位置与边界 |
| --- | --- | --- |
| WAMR / Wasmtime | XHCC 本身的 Wasm 指令；具体可采用解释、编译等宿主模式 | 在 XHCC 外部，负责宿主运行；不能称为 XHCC 内置 Wasm 解释器 |
| engine-program VM | 外部包的代码生成 wire program | C 实现内嵌于 XHCC，带 fuel、内存、数量和输出限制；生成目标字节与对象事件 |
| relocation VM 等规则机制 | 有限的编码/补丁表达式和规则 | 专门 schema 与受检运算；不提供任意 Python 或 C 执行 |
| make 解析器 | 变量、规则、依赖、受限配方 token | 内嵌构建调度；不是通用 shell，也不是 Python |
| AST/IR 优化流水线 | C 程序结构与 IR 的静态变换 | 编译算法；不能因内部遍历了指令就称为程序解释器 |

### 7.1 原生接口仍与 C 编译器内部模型相连

原生 `IrProgram`、AST 与 Type 是 C 内存对象，包含指针及现有 lowering/ABI 约定。`ArkBackend` 是编译时接线的 C 回调接口；依赖匹配头文件、结构布局、枚举、宏和相应构建条件，不是承诺长期兼容的第三方二进制插件 ABI。

原生 IR 也有显式序列化实现及阶段封套：它保存类型图而非裸指针，并校验目标、pointer/long 大小、ABI、规范化后的硬件浮点布尔位和请求 fingerprint 等。封套里的 `enable_fpu_hw != 0` 是把配置规范成 0/1，不是另一套通用布尔语言或 ABI。版本化字节协议与 C struct 内存布局应分别理解。

这些封套/兼容 API 的存在不改变当前四应用默认工作方式：通常仍是一个应用内完成调用，不应据此画成必须启动独立 frontend/backend Wasm 的流水线。

证据：[原生 IR serializer](../src/ir/irser.c)、[阶段封套与匹配验证](../src/core/compiler.c#L3765)。

### 7.2 外部 engine 有独立的中性整数 IR

外部 engine API 刻意不依赖 Token、C Type 或编译器 allocator。当前 **engine API=3、中性 IR=2、engine-program wire=1**；这三种版本分别管理 C SDK 合同、中性程序表示和外部 engine 字节程序，不能合写成一个“v3 格式”。API 3 是开发期接口，头文件明确说明旧 v1/v2 布局/回调不兼容。

中性 IR 使用调用者持有、执行期间不可变的数组描述模块、函数、局部量、基本块和栈指令。当前类型主要是 `void/i32/u32`，运算为常量、局部读写、加减乘、相等/小于、分支、直接调用和返回。校验器检查类型、栈效果、引用、终结指令和数量上限。

生产 C 前端之后的 `xh_engine_c_adapt` 从已通过 sema 的 AST 产生这套 IR，并复制名称；成功后输出拥有独立存储，不再借用 AST arena。它没有把整个原生 `IrProgram` 自动升级成通用 ABI。比较运算目前只能出现在整个 if/while 条件，整数隐式转换与符号性要求也比完整 C 严格。

当前上限包括每模块 16 函数、每函数 8 参数、32 locals、256 指令、32 blocks。指针、聚合、浮点、变参和间接调用等不能因为 C parser 认识相应语法就通过这个适配器；已保留但超出子集的 AST 会被拒绝。

证据：[engine SDK](../include/xh_engine.h)、[中性 IR 定义](../include/xh_engine_ir.h)、[中性 IR 验证](../src/engine/neutral_ir.c)、[C 子集合同](../include/xh_engine_c_adapter.h)、[适配器实现](../src/engine/c_adapter.c)。

### 7.3 VM 解释的是后端程序，生成的是目标程序

源码实际采用 [program loader](../src/engine/program_load.c) 与 [program VM](../src/engine/program_vm.c)，没有一个应凭名称假定存在的独立 `engine_loader.c`。loader 检查 `XHEP` magic、wire/API/IR/query 版本、节跨度、过程目录、能力与预算，然后复制并拥有程序资源。

VM 执行后端 wire program，查询中性 IR 的只读事实，通过有界寄存器、缓冲、标签/fixup 和事件机制生成目标输出。这里有三种表示：被编译用户程序的中性 IR、VM 执行的后端 bytecode、后端生成的目标 CPU 指令。VM 不在宿主上执行第三种指令。

engine host 先校验 descriptor、模型、CPU、IR 与能力，再执行可选 preflight；通过后才进入 `begin → open → compile_function → finalize → commit → close`。失败走关闭/abort；非法事件或 sink 失败会保持失败状态，不能被后端忽略后继续提交有效输出。

通用 object sink 管理节、字节、符号、重定位事件与 ELF32 RELA 结构。machine、flags 和 relocation 编号可来自外部描述；“对象容器通用”不等于“重定位语义/ABI 全部通用”。当前 CLI 的 program 包只接受受限 C `-c` 或 `-fsyntax-only`，不接受汇编、`-S`、直接执行或经编译驱动链接。

证据：[engine host](../src/engine/engine_host.c)、[通用 object sink](../src/engine/elf_object.c)、[program 生产集成](../src/core/compiler.c#L2560)、[wire 合同](engine-program-wire-v1.md)。

## 8. 到什么程度可以称为通用后端

当前应同时保留两个结论：已有原生目标已大量使用外部规则，但仍有目标专属 C；外部 program 路线可在已声明整数子集内引入新目标，不需要把整个 ISA 名单编进 VM，但尚未覆盖任意 C/硬件浮点/完整 ABI。

| 层 | 已可外置或共享 | 仍需认识的限制 |
| --- | --- | --- |
| 前端与优化 | 共享 C 语法、语义、类型图、CFG 与优化算法 | 数据模型和已实现 lowering 合同限制可支持 ABI |
| 原生 ARM/RV32 | 模板、编码、部分选择、CPU/目标、对象/重定位规则 | 调度、复杂 lowering、调用/返回/帧处理、汇编语法和 ABI 边界仍含目标 C |
| 原生 x86/C | 运算拼写、semantic selector、ABI 决策记录、模板等 | addressing、聚合/varargs、opcode family、程序布局等仍有 C 决策 |
| 外部 program | 包可拥有指令字节、序列、标量 ABI、CPU 分支与对象描述 | 受限中性整数 IR、32 位小端模型、有界 VM/输出，不能声明成完整通用 C 后端 |
| 通用链接 | 外部 link-target 描述 + relocation rules 可处理受支持 ELF32LE RELA | 必须显式描述 machine/flags/对齐/补丁，结构能力有界，不自动获得新架构专用链接语义 |

独立 `xhlinker --link-target descriptor.link` 已提供未知 machine 的显式链接路线，复用 ELF reader、节布局、符号解析、链接脚本子集和 relocation VM。它与 `--target arm/riscv32` 互斥；编译驱动的对象链接分支并没有自动接入所有这些 descriptor 参数。

因此，新 ISA 可先在 program 的**已声明子集**与通用 ELF 描述所能表达的范围内实现；要承接真实复杂 C 工程，仍须逐项补齐 C adapter、IR、ABI、对象与 relocation 的能力和验证。把一个目录复制到包根只是安装资源，不能替代这些实现工作。

证据：[后端边界审计](backend-engine-boundary.md)、[显式通用链接合同](generic-engine-link.md)、[链接 CLI](../src/link/linker_cli.c)、[目标描述实现](../src/link/link_target.c)。

## 9. make 子集如何调度两个源码再链接

下面是面向 ARM 的最小工程形状；示例只说明调度，实际 MCU 固件仍需正确启动代码、内存布局与运行库。Makefile 配方行需真实 TAB。

```make
CC = arm-none-eabi-gcc
CFLAGS = -mcpu=cortex-m3 -O1
OBJECTS = build/main.o build/math.o

all: build/app.elf

build:
	mkdir -p build

build/%.o: %.c | build
	$(CC) $(CFLAGS) -MMD -MF $(@:.o=.d) -c $< -o $@

build/app.elf: $(OBJECTS)
	xhlinker --target arm -e main --text 0x08000000 --data 0x20000000 $(filter %.o,$^) -o $@

-include build/main.d build/math.d
```

```sh
wasmtime run --dir=. build/wasm/xhccm.wasm make -f Makefile -j1 all
```

make 先解析变量、规则、include 与目标，再从请求目标递归遍历依赖图；访问中的节点再次出现表示循环。普通文件通常按缺失、mtime、依赖变化与 `.PHONY` 判断是否重建；order-only 依赖只保证先完成，不因自身较新而直接使目标过期。当前只支持串行 `-j1`。

```mermaid
sequenceDiagram
    participant U as 用户/宿主
    participant M as xh_make_main
    participant D as xh_driver_main
    participant C as ark_compile
    participant L as xh_linker_main
    U->>M: make -j1 all
    M->>M: 解析 Makefile，遍历 app.elf 的依赖
    M->>D: main.c 配方，tool=arm-none-eabi-gcc
    D->>D: response / package / options / ArkOptions
    D->>C: 前端 → IR → 后端 → main.o
    C-->>D: 对象成功，再提交依赖
    D-->>M: 返回状态
    M->>D: math.c 配方
    D->>C: 同样流水线生成 math.o
    C-->>M: 状态经 driver 返回
    M->>M: 展开 filter 与 $^，释放规则缓存
    M->>L: main.o math.o → app.elf
    L-->>M: 链接与发布结果
    M-->>U: 整体退出码与可选 progress
```

配方展开后由 `execute_line` 分词。`echo`、`mkdir -p`、`rm -f`、`cp` 是受限内建命令；`xhlinker` 进入内嵌链接 CLI；其他命令必须能在包中找到 tools 别名，随后直接调用编译驱动。未知命令失败，`$(shell ...)` 等未实现函数也失败；不能把桌面 GNU make 的任意 shell 管道、重定向、Python 生成命令直接搬来。

资源生成器可以在宿主准备阶段运行，再将生成结果作为已验证资源交给 MCU。宿主 Python 构建/生成脚本、目标产物中的 MicroPython、编译器里的 program VM 是三个不同层次。当前 XHCC 内部没有因此内置 MicroPython 运行时。

证据：[make 配方分派](../src/make/make.c#L1009)、[DAG 与 mtime](../src/make/make.c#L1105)、[make 参数及入口](../src/make/make.c#L1242)、[支持的 make 函数分派](../src/make/make.c#L317)。

## 10. 资源门、收据续编与失败状态

### 10.1 已验证资源是构建图叶子

`--resource-manifest` 在解析 Makefile 之前校验已声明资源。文件记录绑定内容 SHA256，目录记录绑定直接孩子列表；目录不是自动递归闭包，准备者必须声明足够目录。验证成功的 output 名称在 DAG 中成为满足的叶子，甚至 `-B` 也不运行其 producer 配方；它与 `.PHONY` 冲突会报错。

这可以让需要 Python 或其他主机工具生成的文件在板前准备完成。manifest 不会导入任意命令，也不代表用户写了一个 output 记录就可以跳过内容验证。默认仍严格读取并哈希文件。

资源 parser 的 manifest 字节与 live requested heap 各有 1 MiB 上限，另有记录/目录/输出数量限制。这个 1 MiB 不是整个 make、编译器、libc、文件系统或 WAMR 的总 RAM。

### 10.2 收据复用把新逻辑目标映射到旧真实对象

显式收据编译在对象和依赖成功之后最后写 `XHRECEIPT1`，记录 source、所有实际头文件（包括 MMD 不展示的系统头）、对象和依赖文件的内容摘要。完整 toolchain contract 由受信 host planner 提供，必须绑定模块/ABI、有效 flags 和 codegen 资源；不能只用文件名或 mtime 猜兼容。

`--reuse-receipts` 需要资源 manifest，而且不能与 `-B/--always-make` 合用。make 完整检查计划格式、重复项、冲突和新代路径尚不存在后，逐份核验旧收据；缺失、损坏、内容变化或 contract 不匹配是 cache miss，继续编译该 TU。

复用成功时，新目标如 `gen002/main.o` 是 logical 名称，节点的 resolved 指向 `gen001/main.o`。`$<`、`$^`、`$+` 等自动变量使用 resolved 路径，不复制或改写旧对象。链接配方用 `$(filter %.o,$^)` 可排除作为前置依赖的计划/资源文件，并保留真正对象；若把原始 `$(OBJECTS)` 硬编码到命令里，就可能绕过映射。

这是一种显式跨代构建：只编 miss 的单元，最终链接到新代输出，旧对象及旧依赖保持不变。单收据与核验上下文有自己的 256 KiB 上限，与 make/resource 存活内存要合并考虑。

### 10.3 发布不是整个构建的事务

依赖文件（工程也可命名为 `.P`）在编译过程中先写临时 spool 并关闭，完整编译成功才发布；对象失败时不提前把新的依赖当成成功结果。NuttX 冻结策略要求 no-replace，工程使用新代名字形成不可覆盖的对象、`.P` 和 receipt。

对象成功而依赖发布失败时，仍可能已经有对象；对象与依赖成功而 receipt 发布失败时，仍可能已有这两者。驱动会明确报告 incomplete build，应保留旧代并在新代重试，不能将缺收据文件自动视为可信缓存。对象、依赖和 receipt 不是一个文件系统级的三文件原子事务。

默认主机输出依赖平台 rename 的可见性语义，NuttX 13.1.1 构建强制 no-replace 并要求独占输出命名空间；都不承诺 fsync 或掉电持久性。

### 10.4 checkpoint 只有显式冻结承诺才能跳过内容读取

默认资源门没有 checkpoint I/O。显式 checkpoint 可将已成功条目写成不可变分块；恢复时只有 `XHCC_RESOURCE_FROZEN_ACK=1` 且 contract/状态/元数据匹配才允许复用文件检查。没有 ACK 仍全量 SHA。

ACK 表示作者接受相同 size/mtime 下内容改变可能未被发现，依赖“包字节不变与独占命名空间”的外部承诺；这弱于严格内容重读。目录、语法、重复与资源上限仍校验，坏状态回退严格验证，不能把冻结模式宣传为同等强度的默认校验。

证据：[资源合同](../include/xh_resource_manifest.h)、[资源门实现](../src/make/resource_manifest.c)、[收据与计划映射](../src/make/make.c#L910)、[收据 core](../src/core/build_receipt.c)、[依赖事务](../src/dependencies.c)、[host contract 工具](../tools/prepare_receipt_build.py)、[发布策略](../src/platform/wasi/flash_fs_host.c#L38)。

## 11. 内存数字应该怎样读

桌面构建脚本当前默认 general 为 32 MiB Wasm 初始/最大线性内存、16 MiB arena、2 MiB ASM 与 1 MiB CODE；compact 是 4 MiB linear / 1 MiB arena，large 是显式 64 MiB linear / 32 MiB arena。自定义参数可能形成独立 expanded 产物，不能把 compact 当成所有工程的默认配置。

arena 只是线性内存里的一个组成部分；ASM/CODE、静态数据、C 栈、libc 堆、规则表、make 图、资源与 receipt 核验等也可能共存。WAMR 模块文件、解释/执行栈、native 任务栈、runtime metadata 和文件系统缓存又在更外层，因此不能把 arena 峰值、link requested heap 或 linear 上限直接写成“总 PSRAM 消耗”。

特定 MicroPython 工程已完成 3 MiB 编译内存池／7 MiB 线性内存的 xhccm 140 TU、两条 148 输入链接及真实分代续编；2026-12-16 用户进一步确认 MPY 实板资源校验、C 编译和内部 ELF/BIN 链接成功。EC600U 累计约 2～3 天、经过多次续编。BK7258 旧 8 MiB 线性内存版本的传统解释器与适配快速解释器分别有内存采样，不能套成最新 7 MiB 版本的总量；EC600U 三源示例阶段采样与独立的 `--help` 用户堆高水位均来自 7 MiB 线性内存版本，两个场景分别计量；详见[实板总表](board-validation-results.md)。该成功针对指定资源和编译选项，不承诺任意工程同预算通过。MicroPython 是被编译的目标固件，编译器内部没有因此内置 Python 解释环境。

阅读实测报告时应同时看模块 SHA、预算配置、输入集合、产物一致性、是否完成 compile/link/noop/恢复，以及运行环境。单独“1 MiB 资源门预算”或“最大 arena 数值”不足以推出端到端峰值。

证据：[构建预算](../tools/build.py#L35)、[工程预算说明](general-project-budgets.md)、[具体阶段与验证边界](resource-budget.md)。

## 12. 从源码继续阅读与分发边界

建议按调用方向阅读，而不是按目录大小判断重要性：先看 [四应用构建筛选](../tools/build.py)，再看 [驱动](../src/driver.c) 和 [包解析](../src/packages.c)，然后沿 [编译核心](../src/core/compiler.c) 进入 [前端目录](../src/frontend/c/)、[IR 流水线](../src/ir/pipeline.c) 与 [后端注册](../src/backend/registry.c)。工程调度从 [make 入口](../src/make/main.c) 进入 [make 实现](../src/make/make.c)；外部引擎则从 [SDK 头](../include/xh_engine.h) 与 [program loader](../src/engine/program_load.c) 开始。

当前 C 前端、IR 和 ARM 发射器初始来源及后续修改的许可边界在 [NOTICE](../NOTICE.md) 中说明；继承内容仍须携带 [arkcc 原始 MIT 许可](../LICENSES/arkcc/LICENSE)。XHCC 新增内容的许可见 [根 LICENSE](../LICENSE)，汇总见 [许可证目录说明](../LICENSES/README.md)。外部宿主、第三方 runtime、目标库和工程源码各自的许可仍需随实际分发内容保留，包移出 Wasm 并不会改变其来源与许可义务。
