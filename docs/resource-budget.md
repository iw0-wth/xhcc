# 资源预算报告

## 当前实板结果（2026 年 12 月 16 日）

维护者已在实板成功完成 MicroPython 的资源校验、C 编译和内部 ELF/BIN 链接，MCU 大工程编译已经实现并运行成功。EC600U 经多次续编累计约 2～3 天完成，该时长不是精确的连续运行基准。

完整数据见[实板验证结果与内存记录](board-validation-results.md)：BK7258 的传统解释器 PSRAM 已用 9,740,240 B（约 9.29 MiB）、同一快照合并堆约 9.51 MiB，**属于旧 8 MiB 线性内存版本**；优化过 SHA 的非标准快速 WAMR 约 11 MB，**同样属于旧 8 MiB 版本**。EC600U 的两项数据使用 **7 MiB 版本**：三源工程编译／链接完成阶段的数据堆采样为 8,953,656 B（约 8.54 MiB），清理后完全恢复；独立 `--help` 场景的 USER heap 高水位为 9,200,400 B（约 8.77 MiB）。阶段采样与高水位不得合并，也不能当作完整 MPY 峰值。

## 历史测量与优化过程

下文按历史实验保留原模块、预算、错误、输出与数值。“本次未实板执行”“未通过”等叙述只指对应的旧实验，不再代表项目当前状态；特定失败快照不改写为成功。当前实板结论以本页开头和上述结果表为准。

2026-12-13 对 `4eecbbc` 的独立审查未发现新增正确性问题：12,000 差分用例、固定语义/预算/OOM及 ARM/RV32/descriptor 公开 API 对照通过。排序索引临时请求为每符号4字节，22,275符号为89,100字节，通过现有链接预算计账并在后续布局前释放；极紧预算仍可能较旧实现更早拒绝。随后在带可选进度的同一7MiB配置中，真实148对象ELF/BIN链接产物逐字节保持参考SHA；这不构成MCU性能或总PSRAM实测。进度采用默认关闭的XHCC_PROGRESS=1，无新堆缓冲、无计时ETA，日志串口成本应另计。

使用以下命令生成当前构建的 JSON 明细与 Markdown 摘要，并运行 map 解析的小型 fixture 校验：

```text
python tools/resource_report.py --self-test --json build/reports/resources.json --markdown build/reports/resources.md
```

默认读取生产主模块 `build/wasm/xhcc.wasm`、对应开发构建 map `build/wasm/dev/all/xhcc.map` 和 `packages/`。可用 `--wasm`、`--map`、`--package-root` 指定其他构建或资源快照。工具不启动编译器，不构建 Wasm，也不修改包。

JSON 包含主 Wasm 文件大小、SHA-256、Wasm MEMORY 节声明的初始与最大页数及字节数；每个包的文件列表、总字节数、规则文件字节数、`rule` 记录数量与 INI section 数量；map 中已存在的数据、栈、堆边界符号及资源相关静态 section。`rule_records` 专指以 `rule ` 开始的记录，不能与 CPU section 或编码表行数混为一谈；不同格式另列 `ini_sections` 和非注释行数。

工具从 wasm-ld map 的线性地址列计算 `.data/.rodata/.bss/.ark_buf` 的最高结束地址，不把代码文件偏移或 GLOBAL 表中的索引当作内存地址。缺少 `__stack_low/__stack_high/__heap_base` 等符号时报告 unknown，不根据构建默认值猜测。map 应与被统计 Wasm 来自同一次构建；后链接优化可能改变静态布局，严格核对最终执行模块时还需要导出的边界符号或运行时观测。

2026-11-23 的一次本地报告得到主 Wasm **882,704 字节**、全部外部包资源 **1,111,871 字节**、map 里静态数据最高结束地址 **2,346,536**。这些是该文件快照的结果；后续构建应重新生成报告，不能作为固定规格。生成的 JSON 保存模块哈希以区分快照。

文件大小表示存储、Flash 或传输成本，不能推算运行 RAM。Wasm 的线性内存上限不包含运行时引擎结构、解释器/JIT 本地代码、WASI 宿主缓冲区、任务栈和文件系统缓存。外部包文件也不会全部同时驻留，文件字节数不能直接当作资源解析缓存大小。

`resource_related_sections` 给出 map 中 CPU、规则、编码、选择器、模板和选项映射相关的静态 section。它们已包含在静态数据范围内，不应再次加到该范围上；section 名称筛选可能漏掉共享或通用命名的缓冲区，因此它不是完整缓存审计。实际 arena 峰值使用编译器 `--memory-report` 在代表性输入上测量，完整 MCU RAM、宿主 RSS 及其峰值需要在指定 NuttX/WAMR 或其他目标运行环境上实测。

## 真实 MicroPython TU 的阶段取证与优化顺序

独立开发配置（2 MiB arena、8 MiB linear）的 `py/obj.c` attempt-7 使用固定 MCU-only 配置与经摘要校验的生成头。它尚未输出对象；阶段数据不能解读为完整固件 RAM：

| 阶段 | used 起点 | used 终点 | 净增量（字节） |
| --- | ---: | ---: | ---: |
| preprocess | 0 | 189088 | 189088 |
| parse | 189088 | 1552496 | 1363408 |
| sema | 1552496 | 1663224 | 110728 |
| IR | 1663224 | 2078432 | 415208 |

IR 后只余 18720 字节。`ir.unreachable` 在 used/high=2095432 时申请 2352 字节失败；剩余 1720 字节，不表示再增加 632 字节即可完成整个编译。该取证未改 MicroPython TU，没有扩大到下一档预算。

优化先处理生命周期：独立相同 CFG 的 12 次可达分析表明，返回前回收末尾私有队列可把残留占用从 4800 降为 0、峰值从 4800 降为 400 字节，不增加 heap。整段只读 CFG 分析临时区也已使用受检 mark/rewind 回收：独立实际源码对照中，12 次函数分析的警告逐字相同、IR 不变，used 从 1736 降到 8 字节（先前活跃哨兵），high 从 1752 降到 168 字节；未迁移到 heap。真实 TU 同预算回放结果另记，不能由小 fixture 推断整 TU 已可编译。随后测解析阶段的标识符重复、AST/类型尺寸和符号表重建。流式文件/预处理传输已降低文本缓冲，不会自动回收仍被后续阶段引用的 AST/IR。

attempt-8 在相同 2 MiB arena／8 MiB linear、同一真实 TU 与配置下已完成 opt：used 2078432→2080792，high=2083344。随后 emit 在 used=2089336 时申请 16384 字节失败（剩余 7816 字节），仍无对象。这证明临时分析回收带来了实际阶段推进，不能称整个编译已达内存目标；下一步定位发射阶段缓冲并评估分块输出。

attempt-9 的 ARM Thumb-2 主汇编文本改为借用已有输出缓冲，同预算真实 emit 已完成：used 2081144→2081144，净增 0，high=2083344 不增。未新增 heap 或静态容量，也不改变 Thumb-1 路径。随后 assemble 在 used=2096936 时申请 1536 字节失败（剩余 216），仍无 ELF 对象。后续优化继续针对汇编阶段状态和前端持久存储，不能由 emit 净零推出整个后端零分配。

attempt-12（当前提交 f39518d）使用同一 MCU-only profile、8 MiB arena／32 MiB linear／2 MiB ASM／1 MiB code 开发配置重新验证：140 个对象全部实际成功编译，最大 TU `py/compile.c` arena peak 为 6042216 字节；148 输入链接和 ELF/BIN、Reset→main、六阶段 REPL 均通过。这个峰值仍是 arena 分项，不是 5～6 MiB 总任务 RAM 证明；当前 map 的 `.bss` 静态分项和外部运行时开销仍需单独测量。

attempt-10 以同一源码和 MCU profile 使用独立 4 MiB arena／16 MiB linear 开发配置，编译 exit 0，首次产出真实对象。arena peak=2154808 字节，比 2 MiB 多 57656；对象已核验为 ELF32 小端 ARM EABI5 ET_REL，非空代码、六个核心函数定义和标准重定位均存在。这给出了下一轮预算回落的量化基线，但不是运行正确或完整固件验证，16 MiB linear 也不是实际 MCU 总 RAM 峰值。默认 1 MiB arena／4 MiB linear 模块继续保留。

后续名称借用的真实反事实测试固定相同预处理器、flags 和其余对象，仅将私有符号表 TU 的借用接口恢复为复制：`obj.c` arena peak 从 2154808 降为 2125752 字节，独立减少 29056 字节（约 1.35%），两对象逐字节 SHA 相同。PP/parse 完成 used 一致，sema 少 14496、IR 再少 14560 字节。该 API 仅用于已审计的 AST 持久名字；通用符号接口仍复制临时字符串。减少后仍超过 2 MiB 28600 字节，更未达到默认 1 MiB arena 目标。

ARM 文本后处理首项静态优化已测量：顺序执行且不嵌套的 R1、R3 与 copy-propagation 三个 pass 共用一对 8192 项整数索引，保留原字符 scratch 和容量。expanded xhccn 同预算 map 的 `.bss` 从 12394940 降到 12263868 字节，精确减少 131072 字节；没有迁移到 heap。生产 pass 污染、重复、8192/8193 行边界与 canary 专项通过。它不改变 32 MiB linear 或 8 MiB arena 配置，不证明 arena 峰值下降，也未达到 5～6 MiB 总任务 RAM 目标。优化后 attempt-13 已全新编译 140/140，对象 SHA 全部与 attempt-12 相同；最大 arena 实测 6042232 字节，比前批多 16 字节，只作观测，不宣称 arena 降低。该批新固件 Reset→main 和六阶段 REPL 已重新执行通过，CPU 完整初始化 `.data` 8016 字节、清零 BSS 2512 字节；新批次 ELF 与前批逐字节相同。验证范围仍限于明确的 MMIO 仿真模型，不是 STM32 真机或完整 Python 证明。

声明节点 scratch 首次真实 TU 取证：`py/compile.c` 累计 3780 个 DeclNode，但最多同时存活 3 个，嵌套事务深度 2。Wasm32 的节点 sizeof 为 180、原 arena 对齐占用为 184 字节。稳定分块只回收容器，参数 AST、Type、name、ptypes 与 VLA bound 继续属于普通 arena。私有同 flags 编译的最终 arena high 从 6042232 降为 5346712，减少 695520 字节；对象与 attempt-13 逐字节相同。新 scratch 请求峰值 2892 字节（一次分配，解析出口释放），静态描述符增加 28 字节；allocator 内部开销未计，不能把 arena 减量直接当总任务净减。默认最多 1024 同时存活节点，可缩小测试配置；超限、OOM 和注册失败明确终止并清理。attempt-14 整工程已全新编译 140/140，对象 SHA 全部与 attempt-13 相同，最大 arena 同样实测 5346712 字节。新批次 ELF 与前批相同，Reset→main 与六阶段 REPL 已重新执行通过，`.data` 8016 字节及 BSS 2512 字节由 CPU 正确初始化，输入指纹前后不变。配置降档和完整运行时成本仍需后续验收，当前未证明 5～6 MiB 总任务目标。

attempt-15 已把编译模块配置降到 6 MiB arena／12 MiB linear，保留 ASM 2 MiB／code 1 MiB。140/140 fresh 编译无 OOM，最大 arena 5346696 字节；对象、ELF 和 BIN 与 attempt-14 相同，新 Reset 和六阶段 REPL 通过。项目链接器仍单独使用 32 MiB linear／4 MiB 请求 heap 配置，因此不构成系统总任务 RAM 达到 5～6 MiB 的证明。

当前版本 IR 数组私有计量与固定模块对照的对象及所有 arena 阶段相同：146 个生成函数（52 个随后删除为 unused inline，最终 94 个）共占 code-array arena 1479680 字节，其中移址遗留 519680 字节、最终未用容量 367480 字节；有效指令累计 592520 字节。最大单函数连续 builder 容量 40960 字节，builder 与精确副本共存请求 69680 字节。随后显式逐函数 builder 已实现：只有 C IRgen 的 new/finish 作用域使用有界 heap 连续数组，完成后按实际指令数复制到 arena 并立即 free，普通 ir_func_new、反序列化与旧 bridge 保持 arena 语义。真实 compile.c 四组对象逐字节相同，最终 arena 峰值从 5346696 降至 4459536，实减 887160 字节。builder 旧新 malloc 共存峰 61440 字节、单缓冲最大 40960 字节；finish 时 heap 与新 arena 副本共存请求 69680 字节。IR 期间采样 arena+builder 请求最高 4113288 字节，低于后阶段 arena 峰；这是有边界的请求计量，仍未计 allocator 内部开销、其他规则 heap 与运行时，也不是总任务净峰值证明。attempt-16 已全新编译 140/140，全部对象与 attempt-15 相同，最大 arena 亦为 4459536 字节；新批次 ELF 相同，Reset→main 与六阶段 REPL 重新执行通过。此为明确 MMIO 仿真模型的行为回归，不代表真机或完整运行时 RAM 已达标。

attempt-17 已在 5 MiB arena／10 MiB linear／ASM 2 MiB／code 256 KiB 的隔离配置下全新编译 140/140，无预算回退，全部对象与 attempt-16 相同；最大 arena 本批日志为 4459552 字节。首轮固件链接成功，ELF 与前批相同；新批次 Reset→main 及六阶段 REPL 通过，data/BSS 均由 CPU 正确初始化，输入指纹不变。此配置仍不代表总任务 5～6 MiB，项目链接器继续使用独立 32 MiB 配置。

attempt-14 的 140 个已验证对象中，最大机器码 `.text` 为 compile.o 的 81190 字节，整个对象文件为 139160 字节；ARM 标准对象 writer 将 assembler 返回的 code_len 完整复制为 `.text`。这支持下一轮尝试 code buffer 256 KiB 的独立配置，但不证明默认 32 KiB 足够。随后私有 emitter 遥测已覆盖同 profile 的全部 140 TU：对象逐字节与 attempt-16 相同，arena 阶段相同；主 ASM buffer 最大中间长度与最终长度均为 628946 字节，位于 compile.c，加 NUL 需要 628947 字节。1 MiB 容量有 419629 字节余量，512 KiB 缺 104659 字节，后者明确不足；1 MiB 仍须独立配置的整批验证。实际 code 返回最大 81190 字节与 `.text` 相同。O0 本批未触发动态文本 pass 的临时追加，temp peak 为 0，不能推广到其他优化参数。

attempt-18 的隔离编译配置进一步降至 5 MiB arena／8 MiB linear／ASM 1 MiB／code 256 KiB。fresh 140/140 无 OOM 或 buffer 超限，全部对象与 attempt-17 相同，最大 arena 4459552 字节；同次构建 map 静态数据最高结束地址为 7537612。首轮固件链接成功且 ELF 与前批相同；新批次 Reset→main 与六阶段 REPL 重新执行通过，data/BSS CPU 写覆盖、LMA/VMA 和输入指纹检查正确；BIN 与全部 140 对象也与前批相同，独立 PT_LOAD 投影一致，差分及输入/资源/模块摘要已封存，未回退预算。此分项不代表包含运行时的总任务 RAM 已到 5～6 MiB。

Symbol 容器阶段测量：parse/sema/IR 分别累计 1923/1494/1491 个 96 字节节点，共 471168 字节；链上最大 live 与累计量不同，不能按已摘链节点直接复用。阶段 scratch 实现只在 sym_init 和显式阶段结束释放稳定 64-node 页，名字、Type、param_types 与 alias 仍留普通 arena；默认每阶段最多 8192 节点。真实 compile.c 私有对象与基线相同，arena high 从 4459552 降至 3988384；页请求峰 31×6152=190712 字节，静态状态 24 字节，按每次 arena 分配和页转换采样的 arena+Symbol 请求峰为 3988384，最终页归零。libc allocator 内部开销、IR builder 和其他 heap/运行时仍需分项，不能称总 RAM 已为 4 MiB。attempt-19 已全新编译 140/140，全部对象与 attempt-18 相同，整批最大 arena 同样为 3988384 字节；新批次 ELF 与前批相同，独立自然 Reset→main 和六阶段 REPL 重新执行通过，data/BSS 初始化与批次指纹均正确；新配置降档仍需另外验证。

attempt-20 进一步测试 4 MiB arena／7 MiB linear／ASM 1 MiB／code 256 KiB。初始执行因代理中断停止，恢复时核实 96 个固定模块成功记录，再补齐缺失 44 个，最终 140 个唯一调用均成功；未使用旧批次对象，也未回退预算。实际最大 arena 为 3988368 字节，4 MiB arena 内余量 205936 字节；同次构建 map 静态数据最高结束地址 6489196。生产链接首轮成功、ELF 与前批相同，新批次独立自然 Reset→main 与六阶段 REPL 均通过，data/BSS CPU 初始化及输入指纹检查正确；BIN 与前批相同并匹配独立 PT_LOAD 投影，GNU objcopy 的四个尾部对齐零字节差异保留。恢复及差分证据已单独封存。该模块预算仍不等于包含运行时的总任务 RAM，项目链接器继续使用独立 32 MiB 配置。

用户恢复 RAM 优化后的首个完整 xhccm 实验档为 arena4 MiB／linear10 MiB／ASM768 KiB／CODE128 KiB，project 链接上限与 make2 MiB 请求 cap 独立。PP legacy include 与 stream frames 按同步非重入合同共享完整工作区，输出缓冲独立，未转移到 heap。相同 native 对象测得 BSS 少109696字节、text多333字节；同参数 general xhccm Wasm map 静态结束地址20957084→20847644，净减109440字节，未把配置降档差额算入；生产128 KiB栈下 native/WASI 八项工作区情形及既有流式字节对照通过。新模块1084262字节，SHA d87a936ec1c76b05e23a29c2ab3380a6e66442f7f2d0b84596f71957e0f4d3b1，实际 map 静态结束地址6036508。新独立工程已用该固定模块实际完成准备、140对象与148输入ELF/BIN内部链接（588.293秒，exit0），全部对象与参考相同，BIN匹配独立PT_LOAD投影；无目标/语言/make/链接/资源检查删减，无预算回退。第二次无准备调用零编译/零链接，594个BUILD文件摘要/字节数/mtime及成员集合不变；新产物独立自然Reset→main与六阶段REPL通过，data8016/BSS2512的CPU写覆盖、LMA/VMA与清零检查正确。此结果仍不代表MCU已编译成功或总 PSRAM 达标。

继续保持同一源码/全部功能与其他限额，仅将 linear10 MiB降至9 MiB，模块SHA d648dcb2d167fe0096db47b2b2fcbd4d22a813124b113ae2819957a131aee000（1084262字节，initial=max144页），静态结束地址仍6036508。新独立工程初次统一构建exit0（262.674秒），实际准备49资源、编译140对象并完成两条148输入内部ELF/BIN链接；对象和固件与10 MiB参考逐字节相同，BIN等于独立PT_LOAD投影。第二次无准备调用零编译/零链接，594个BUILD文件及成员集合不变，9123个旧保护文件不变；新产物独立自然Reset与六阶段REPL通过，data8016/BSS2512的CPU写覆盖、LMA/VMA与清零正确。仍为host工具与ARM仿真证据，非MCU/NuttX实测；本次未启用链接堆遥测，不沿用旧峰值充当新实测。

在其他参数不变时继续下探linear8 MiB（initial=max128页），完整target-all模块SHA2c6d6e224f09d85d4a957f7b7209215c1c18e6261da8581365f61539d22d2a83。新工程实际准备49资源、成功编译140对象并产140份.P，对象均与9 MiB参考相同；首次148输入内部ELF链接以`ELF link allocation failed`失败（统一入口exit1，542.481秒）。ELF/BIN均不存在；未执行BIN链接、增量或探针，未回退预算、删功能或外部补链接。9123旧保护文件不变。该失败是实际分配失败，不是已证明超过配置4 MiB请求cap；本次全应用堆峰未测。

独立私有WASI分类探针（32 MiB linear，project相同限额，不是8 MiB全应用）重新执行baseline ELF、instrumented ELF/BIN，产物均与参考逐字节相同。ELF/BIN核心requested峰同为2735016字节，第二遍读取index25 compile.o时同刻组成：input139161＋sec90068＋sym623700＋names468407＋scriptIR62556＋text0＋image1351124；所有类别清理归零。新增测量本身另占300字节栈及21056字节静态布局，不称物理堆等同。ELF的stroff=527936，后续符号/字符串/节表尾部823188字节，是保完整输出的流式写出候选；script BIN潜在镜像差额823396字节。随后实现script ELF只驻留prefix，按旧顺序spool写全部strtab/symtab/shdr；script BIN只分配flatlen，其他路径功能保留。真实148输入独立复测ELF峰1911828字节（少823188）、BIN峰1911620字节（少823396），两产物逐字节同参考；core报告不含spool registry/stdio/文件系统开销。新专项4项、既有相关36项通过，含完整旧新bytes、18个失败/policy场景、总输出上限与零大小节。输出临时存储需完整ELF约1351124字节，不能把RAM减少说成无外存成本。

新流式模块SHA6b5e1a496eebc8a0279bfd0cb021cd456773ba535233e51e4466bbb94b23c878（1087971字节），静态结束地址6036828（较前多320）。严格8 MiB新批次完成49准备、140编译和第一条148输入ELF链接，ELF字节同参考；第二条BIN内部链接仍发生未定位site的allocation failure，BIN不存在。统一入口exit1（393.744秒），未运行增量/探针，不回退预算或删功能。9121旧保护文件不变。本次证明ELF瓶颈已降低，但完整8 MiB尚未通过，下一步需测同进程保留堆/碎片而非只套独立核心峰。

后续严格8 MiB私有集成探针复现第二BIN失败点为output-image请求527728字节，当时core used1244731、peak1247077；清理后core live=0，但重定位cache仍45944字节/22规则，make live114007字节。新进程ELF-only/BIN-only分别成功。私有控制在每次完整链接命令返回后释放可重载cache，同进程ELF/BIN均成功、字节同参考，core峰仍1911828/1911620。SDK未提供mallinfo，未测总空闲或最大连续块；控制模块heap base较观察模块多32字节、路径使make live少6/7字节，故仍需未插桩产品复验。生产make现于xh_linker_main和已验证xh_driver_main同步返回后回收cache，路径注册保留、下一命令重载；公共core API缓存语义未改。新5项实际WASI生命周期测试（成功/被忽略失败及同路径规则重载、CLI/driver两分支）通过，随后未插桩生产模块b07ee8a57a5ab032f052621e0f94cf0638aab10f651da3efb256e1226f17d282（1087975字节）在严格8 MiB/128页、原arena/ASM/CODE/stack/make/project限额下完成完整49准备、140编译、两条148输入内部ELF/BIN链接（639.283秒，exit0）。全部对象和固件与9 MiB参考逐字节相同，独立PT_LOAD投影等于BIN；没有删功能或回退预算。第二次无准备调用零编译/零链接，594个BUILD文件摘要/字节数/mtime及成员集合不变，9122旧保护文件不变；新固件独立自然Reset与六阶段REPL通过，data8016/BSS2512 CPU写覆盖、LMA/VMA与清零正确。该完整8 MiB结果为host工具与ARM仿真候选，不是MCU/NuttX/WAMR的12 MiB总任务实测。

进一步按互斥阶段把完整PP workspace与ASM文本缓冲放入同一union（XHCC only），两侧容量均保持；输出文本和CODE独立，较小ASM配置取union最大值，不缩include能力。新增PP/ASM双向租约；公开emit与汇编输入包装所有普通返回，失败acquire不破坏外层owner，non-XHCC保原布局。同参数8 MiB模块静态结束地址6036828→5905804，净减131024字节（未转heap），模块1087827字节，SHA bb7a7a1d7a5738c9df828ebc5b3df6ff708865a4fd877268ac4a3a8eb163f6d0。native/WASI两容量档各10情形、实际compiler.c WASI五个生命周期场景与旧PP/stream回归通过；后端回调harness只证明生命周期，不替代代码生成功能。新独立8 MiB全流程49/140/148x2实际成功（301.571秒），对象和固件参考byteequal，增量零编译/链接、594BUILD和9123旧保护不变；新自然Reset/六阶段REPL通过，仍是host+ARM仿真、非MCU12 MiB验收。

NuttX 锁定 WAMR 的普通 linear 路径会物理分配初始大小，并保留整份 Wasm 文件；classic/fast 的额外代码及metadata成本不同。10 MiB linear＋约1.084 MB模块文件＋native任务64 KiB＋解释器执行栈128 KiB，仅余约0.779 MiB至12 MiB，尚不包括其余元数据、WASI、文件系统与分配器开销。linear 内的C栈、WAMR执行栈与native任务栈是三个分项；未取得板配置/实测前，不宣称12 MiB总任务可运行，更不能宣称5～6 MiB已达标。

锁定WAMR 8f86b376的独立Windows classic/SSP计量已执行真实完整8 MiB模块（bb7a…，1087827字节）的load/instantiate/128 KiB exec-env及`--version`、`--list-tools`，未执行140编译。采用public Alloc_With_Allocator与ALLOC_WITH_USAGE，禁HW bounds/fast/JIT/AOT，heap_size=0；有效cur/max均128页，memory_data_size8388608，无额外app heap膨胀。version跟踪请求峰9796514字节（9.343 MiB），含观测器Header/32字节对齐额外请求的同刻backing峰9941769；list-tools分别9797831/9943581。version清理后全部归零；list-tools仍24字节/1块runtime请求残留，来源未定位，不先断言WAMR泄漏。观测器每块额外55字节、x86_64指针宽度、CRT/OS/原生任务栈/外部API堆等不在这些requested数值内；Windows计量不是NuttX实体PSRAM或全编译峰。构建仅私有修正3条Windows注释末尾反斜杠并链接bcrypt，锁定源未改。此前absolute drive映射失败保留，relative preopen后list-tools正常。

同一classic WAMR分配计量随后执行真实tiny两源编译及脚本ELF/BIN，requested峰9798375、backing峰9945115；相同流程施加12582912字节backing cap也成功，tiny对象/固件与独立Wasmtime逐字节相同，Unicorn与GNU混链对照均返回39。最大arena TU `py/compile.c`单独真实编译成功（33.728秒），对象139160字节、SHA94d267af…与原参考相同，requested峰9798944/backing9945189。tiny清理残留288字节/12块、最大TU72字节/3块，未归因源码泄漏；未计CRT/OS/native栈等，因此cap不等同全部物理PSRAM。

第一次完整140图classic WAMR运行使用128 KiB exec栈：24条命令开始、23个有效对象逐字节同参考，第24个`py/parse.c`报`wasm operand stack overflow`（182.719秒），未进入链接；backing峰9952299、cap denied=0。正确环境的128 KiB单parse复现该异常，256 KiB仅exec栈单parse诊断成功、对象字节相同（41.219秒，backing10078375），不是全图通过。异常来自WAMR执行帧/操作数栈，非linear内C栈；返回后帧已unwind，未取得真实调用链，不能凭最大3140字节frame或源码条件表达式猜定肇因函数。最初控制器环境名误拼已记录，产生的source cwd临时spool经逐文件取证/比对后精确清理。随后新fresh目录启动256 KiB exec正式全图配置，linear128页/heap0/classic与12 MiB跟踪cap保持。最终fresh2运行256.109秒，31条命令开始、30个有效对象字节同参考，第31个emitnx64.c报流式源读取失败或embedded NUL，零链接；cap denied=0，backing峰10085034。该386字节源实际无NUL，同配置单独编译成功（21.766秒，字节同参考），故未定位同进程状态原因，不能称140图通过。原生产模块未修改。两TU私有IO探针首版因观察器读取未初始化reader自身越界，日志保留；修正后不同模块前31图成功、对象同参考，无range/refill/NUL错误事件，此未复现不能反证原失败。随后原固定bb7在同256 KiB配置从新目录重跑前31也成功（275.859秒），31对象有效且字节同参考、4600文件内容不变，requested峰9932522/backing10085037、denied=0，清理残留2736字节/114块。原第31读取失败未稳定复现，根因未知；未拼接局部批次冒称完整140/148成功。进程生命周期中断和空目录启动路径错误也分别记录，不合并各批对象或峰值。

再次用原bb7/原classic库、256 KiB执行栈、同12 MiB跟踪cap从空目录运行完整图：226.797秒后第24个parse.c在汇编阶段报`/packages/arm/relocation.rules: invalid relocation rules version, syntax or bounds`，23对象有效且字节同参考，零链接，denied=0、backing峰10083375。规则实际10085字节、无NUL，4600固定输入内容及保护目录成员未变；该消息不证明磁盘规则已损坏。随后仅私有替换Windows文件适配TU建立native错误/短读环形观测，guest bb7不变；64轮API字节核对与version健康检查通过。该观测另占静态210784字节（cap之外），不改变原ReadFileEx行为、不修改原runtime库。使用新观测runtime执行前24源诊断成功（203.343秒），24对象全部同参考，零硬错误、denied=0、backing峰10083380，清理残留2232字节/93块；正常查找open失败2711及short10137不能归为根因。原规则异常未复现，完整140/148及WAMR产物运行仍未验收，未拼接局部对象或跨批峰值。完整源码、板配置与原模块未因诊断修改。

继续用私有单TU规则载荷探针记录解析前FNV与26个拒点：native原/新22条ARM规则×40次应用及7个非法输入结果一致、AST控制祖先一致；但WAMR前24诊断在编译前被资源门identity摘要不匹配拦截，尚无loader载荷证据。对应host identity文件451字节，manifest SHA与实际均400433bee79b04d53c1cf048dbb1e10d2946bffd6609c3ab3f63a4e7d78965ac、无NUL，4600输入未变；原bb7另一次同门dry-run通过，不能据此确定新TU或I/O根因。私有native payload健康程序曾观察到成功返回0字节和第二iov字节不符，旧健康程序也曾尾读长度不符；有限后续对照可通过，首次新失败日志被后续覆盖的证据缺口已披露。独立Win32 ReadFileEx(NULL)/ReadFile×单/双iov各固定100次全部通过，不能把API候选写成根因。最后只增加目标identity载荷选择的私有native V2，执行原bb7一次资源门dry-run：0.421秒即报empty manifest，零配方/编译/链接、identity载荷尚未触达。native事件为resources.manifest offset0/request1024/got0，raw Win32与WASI errno均0、无硬错误；host manifest实际505450字节、无NUL、首1024字节非零、哈希与原基线一致。41个工具/源pins及4600输入保持不变。这是成功返回零字节的直接现场，不足以确定错误句柄、完成状态或guest接收逻辑中的哪一处根因；未继续试到通过。私有原State210784与payload41496字节均在跟踪cap外。生产实现、原规则、原runtime库均未修改，资源门未绕过。

对native提交/完成状态做固定次数私有A/B/C对照：A保ReadFileEx(NULL)，health通过但资源门一次empty manifest；submit TRUE、GetOverlappedResult(TRUE) TRUE却bytes0/InternalHigh0，全4事件保留。B仅改ReadFile仍在summarize.py摘要失败；捕获iov0提交PENDING，iov1已EOF，等待iov0返回TRUE/bytes0而其Internal仍0x103/PENDING，随后库success/total0。这支持共享句柄完成信号混淆候选；成功调用后的LastError997可能为遗留，不直接当错误。ABI/长度转换/编译宏审计未发现不一致，THREAD_MGR关闭时blocking层不会跳过调用。C在ReadFile基础为每个操作分配独立manual-reset event，按已创建/已接受操作分别清理并排空pending；health一次和资源门-n一次均成功（24.656秒），只打印24配方、未编译/链接，不等于全图验收。A/B静态观测总2939264字节、C另32字节事件计数，均在跟踪cap外，内核event成本未计，绝不能拿本次深trace证明12 MiB物理PSRAM达标。A单iov和B双iov异常不一定同源；原锁定源/库、guest与板配置不改，C仅为待去除深trace并完整验证的Windows宿主候选。

板测部署另构建NuttX13.1.1专用完整8 MiB模块（no-replace强制，SHA e6001bb196d72a3e2788e9e021b1810de6ba5d8a3ae8eccab4d264340b4a538c，1087828字节），携带8272源文件、310prepared/49生成输出、235包文件、8runtime对象与4342记录资源门。旧E卡全140对象正确但ELF写I/O/Resource busy，后有Win1392、FAT交叉链与disk7坏块；用户授权CHKDSK修复中断后该卷失去文件系统识别，未格式化。新F卡从D完整副本复制8871文件54787058字节，全SHA读回一致。用Wasmtime直接从F卡新目录执行完整140编译、两条148输入ELF/BIN链接成功（305.77秒），142对象/固件逐字节同参考；tiny两源/双链接返回39、SP恢复、ELF/BIN镜像一致，完整及tiny增量0/0、拒绝覆盖且旧内容不变、错误摘要资源门编译前拒绝均通过。曾有验证脚本仅匹配no-replace字面而误判generic拒绝的AssertionError，原日志保留，以真实非零及完整快照校验修正，不重复编译掩盖。F卡未再出现旧E错误；不能严格由此区分旧卡与连接链路。仍为host读卡验证，不是WAMR完整图或板上12 MiB PSRAM验收，板用001/002输出目录保持空白。

依据板端反馈，资源门去重改为2048桶的预算内哈希链：kind+精确路径碰撞后仍strcmp，逐行失败顺序、全部内容SHA和目录算法不变；uint16链利用Record padding，4096字节桶表嵌入原records分配并同阶段释放。真实4342项清单native/WASI旧新结果摘要一致，去重探测9428653→4566、全部strcmp9134141→14322；WASI requested峰400773→404869，native501129→505225，均精确多4096字节、仍在1MiB上限，释放后0。此为CPU换4KiB内存，非RAM净减。XHCC_RESOURCE_PROGRESS=N默认关闭；开启后稀疏stderr报告completed/bytes/path及分项time_ms，WASI标monotonic/native标cpu，时钟不可用则停止后续时钟调用，不能把主机时长外推板端。旧15项及新3项native/WASI测试通过，新实际NuttX8MiB模块通过4342资源门dry-run与11项资源集成回归；新模块SHA8bf4d2abc352455181d313f534b9635392a57572fb69290cec7fcc4947e290f0（1090077字节）。SHA本身未改、未跳文件/缓存内容摘要，板端性能及完整新版本MPY仍待后续对照。

实际BK7258 AP板树位于独立且有用户改动的nuttx_bk7258，包含13.1.1基线；AP配置提供12 MiB PSRAM区域，但当前活动配置为CP_NET/非AP且WAMR关闭，本轮未切配置或构板。剩余候选ARM文本索引/CODE约64 KiB、规则解析存储约32 KiB只完成阶段审计，公共API租约未实现，不计作已节省。

577279c资源门版本的真实重TU测量：compile.c最终arena3987888字节、parse.c2198960；compile.c在assemble checkpoint3763144之后对象阶段又增224744。普通ARM ELF对象写出改为保完整布局的FsSpool顺序序列化，去掉完整out镜像及rp数组，保data/符号/重定位表、legacy私有对象与IPO路径。native/WASI旧新整文件bytes、Thumb1/2、custom节、stdout及失败保护3项专项通过，既有ARM相关8项通过。独立模块acfc4bd331a5aa80f08c5dbe2fd529be6491769fecead1e755b7f5b04e59df3e（1090884字节）实编两TU后，compile峰3848672（少139216）、parse2167136（少31824），对象SHA均同参考；减量精确为对象字节数+56。未完整重测140图；4MiB静态pool未缩，不能称物理RAM净减，3584KiB仍缺178656字节，3072KiB仍缺702944。spool另需临时存储及约1KiB结构/小scratch与stdio/registry成本；stdout尊重XHCC_TMPDIR并新增可写临时存储前提。该候选未部署卡，当前板端资源门对照包保持不变。

私有调用点账本进一步定位compile.c：parse的12741个AstNode每个160字节，累计2038560；sema另197个节点。IR仍借Type/name/init字符串且Type.vla_bound可间接借AST，不能直接整池rewind。将已审计严格0/1的20函数、9变量语义flag集中为位域，保留所有字段名、数值属性/指针/sizeof_is_vla=2；WASI节点160→80、native208→128。公开源码AST适配方须规范flag为0/1并同头重编，任意旧非规范整数不保证保持，neutral IR/wire不变。布局/极值/复制真实native/WASI测试及通用driver23+VLA6+位域6回归通过。实编compile峰3848672→2812752、parse2167136→1505136，对象字节同参考。

据此独立构建arena3MiB/linear7MiB（初始最大112页）完整alltarget NuttX候选，SHA55340c9087c483ee22e70764092aaab0a2e50b2605009110be963ecff15d2f83，1091485字节，静态结束4857516；未改默认大档或板卡。fresh完整140对象全部有效且SHA同参考，140个最终arena报告最高2812752/3145728余332976；但首次148输入内部ELF链接allocation failed，无ELF/BIN、未执行第二链接及noop，固定4605项输入不变。先前观测flag顺序setup错误0对象另保，未作预算失败。该结果证明编译阶段3MiB池可支撑此140图，不能宣完整7MiB任务成功，也不能将arena和linear各降1MiB重复相加为省2MiB。候选未部署、未启动固件probe，下一步定位链接分配；原卡资源门v2版本不变。

7MiB首次链接失败的私有诊断定位到pass2重读compile.o：请求139161字节、linker used1772667/peak1807428，make live284041；非4MiB linker requested cap拒绝。仅进入独立链接前释放可重载规则缓存的同布局控制恢复fresh140/双148链接与noop；编译期间继续复用，避免每TU重读SPI。生产通用xh_rule_caches_release保留路径与package/program配置，依赖记录先释放、template最后；make builtin linker前及driver现代纯对象链接前调用，公共core/legacy路径缓存语义未自动改变。新增6项及原5项生命周期测试通过，旧fixture只隔离no-replace子用例输出名。

无插桩生产NuttX候选SHA148a4ae66efcfde1232c5ce80ec9cb49249cd9151ddb30931b59015e8928cacc（1091543字节），arena3MiB/linear7MiB初始最大112页、静态结束4857516，fresh140与两条148输入ELF/BIN链接全部成功（264.343秒）；142产物字节同参考、PT_LOAD/BIN一致，noop0/0（4.859秒）输出SHA/mtime稳定，4605固定输入不变。全140 TU arena最高2812752，余332976；线性预算真正减少1MiB，不把其中arena减少重复加算。新固件独立自然Reset和六阶段REPL均通过，data8016/BSS2512 CPU写覆盖、LMA/VMA及清零正确，全部父输入摘要不变。当前为Wasmtime构建与ARM仿真验证，未部署卡，仍需板端12MiB总PSRAM验收。

后续next诊断沿同一7MiB/3MiB候选主线推进，非源码分叉：资源门保原reason/path并追加首失败operation、saved_errno、64位bytes_read/expected_bytes与真实type/Windows错误，清理不覆盖首读错误；无每记录新分配、预算及SHA语义不变。可选XHCC_MAKE_PROGRESS=1默认关闭，提供tool/builtin/link begin/end和overall code/计数，dry-run仅planned，ignored失败不改变原overall语义，不新增时钟依赖。资源故障注入native/WASI各5项、原manifest各15项及效率各3项通过；新make进度7项通过，通用可覆盖profile原make40项通过。NuttX no-replace配置下旧make8项覆盖重建预期冲突另保，不当产品回归或放宽断言。新7MiB模块a2cbb056b8777fbb3641c8979233fec72215cb5681ca61c5276592283fa42bbb（1094522字节）通过完整4342资源门dry-run，overall code0/started0/planned142；本次只诊断变化未重跑全140或板测。父目录fd缓存仅审计，本轮不落地：NuttX openat/fstatat仍恢复全路径，收益/capability/符号链接语义未证，不把API存在当成提速依据。

同一7MiB主线另修复依赖文件提前发布：正常TU在PP时以FsSpool串流准备并立即关闭，编译/对象失败销毁临时依赖，成功才发布正式依赖。单TU元数据约FsSpool+精确目标路径，最多64 pending仅多TU IPO按需堆分配，无静态64KiB数组/长文本缓存；临时磁盘和stdio成本另计，不声称RAM净减。deps-only保持PP时发布、stdout不可rollback。对象成功而依赖发布失败明确报告中间态并保对象，不删除旧输出、无pair atomic保证。公共frontend无外scope时自管阶段发布，有外scope时加入以保原API；IR序列化失败同样不发布正式依赖。7MiB模块0c3f220eb91d62d72103d8db2d4cd2f885a4514efb1b6fe7dd590b2896659436（1095350字节）真实WASI失败修复/仅重试TU、旧对象与依赖保护、deps-only、对象写拒绝和发布碰撞测试通过，原3项依赖回归通过；native未构，不冒称通过，未重跑完整140。板包尚无.P include、持久receipt及安全跨代恢复，本次不能称完整断点续编已实现。

显式收据续编机制沿同一7MiB主线加入：compiler opt-in在对象与依赖成功后最后写不可覆盖XHRECEIPT1，记录真实source/allheaders/object/P内容SHA（MMD也含system headers）；有界C core单收据<=256KiB/2048输入、按需请求堆<=256KiB，小收据WASI约3780B、2048输入实测92814B，释放后0。原模块/ABI/packages/effectiveflags的完整perTU contract由受信计划绑定，默认不推断跨版本兼容，无receipt旧对象不自动认可。make --reuse-receipts需原资源门，完整验证计划后将兼容对象映射为old resolved引用，新logical路径必须未存在；失效为cache miss，新代编剩余并重新最终链接，拒force组合。真实7MiB模块daf0cf7ac3cb8cb6166d28feccc728bf87298fe7636814c2a650b5a0c886a8d8（1104059字节）9项恢复测试通过：三源首代失败后next只1CC+2LD、third全复用0CC+2LD，产物与fresh3CC+2LD整bytes同，旧代SHA/mtime不变；header/object/P/receipt/contract失效与隐式叶/计划负例均覆盖，资源11和进度7回归通过。旧make8项覆盖重建与NuttXnoReplace冲突保留未改断言。核心native/WASI9项及compiler真实3项通过；这不证明完整140 MPY收据图或MCU验收，板包生成器尚未接入。默认未开收据无快照/额外文件哈希，显式模式串行验证仍增加真实SD读取，临时receipt预算与make/resource存活量需合并测，不能称总峰仍只2MiB。未部署卡，未跳SHA/资源门，未复制host旧对象伪成功。

真实140TU收据分代验证随后在同一7MiB模块daf0上通过：A从空目录完成32个真实对象及收据后recipe受控报错（非产品异常）；B验证32份旧收据、仅编剩余108对象并两次148输入内部链接；C验证140份跨A/B收据、零编译仍执行两次新148输入链接。B/C ELF/BIN均逐字节同参考，全部140对象同参考、PT_LOAD/BIN一致，旧A/B文件SHA及mtime不变、4612固定输入不变。140个perTU keys及三份计划独立与通用host工具对照一致，计划与Makefile进入新资源门、全部旧4087声明/49输出/21目录保留；缓存对象/收据不当mandatory inputs，仍由C core全内容核验。最大真实收据4934字节、48个input头，只是尺寸观察，未仪表测本次make/core额外堆峰，不能拿单元小值替代。主线新工具后置仅增加%/DEL路径早拒，算法与140keys不变，运行期冻结09a2工具与源码后置7121身份分开记录；本轮卡包固定已验证09a2。板包预置001→002一次恢复，多次失败后的混合来源需host planner生成新代，尚非纯MCU无限候选链。此为Wasmtime真实工程续编功能证据，不是板上完整MPY或12MiB物理PSRAM验收。

函数级编译、持久 IR 外存和分阶段 arena 分区是后续方案；必须先证明跨函数符号、类型、优化及诊断引用的生命周期，不能直接按函数清空共享池。以上计量仅是 arena，规则解析堆、文件缓冲、临时登记节点和运行时开销另计。

比较资源外置前后时，应保持相同编译器、优化参数、构建 profile 和输入功能，分别保存 JSON，再比较主模块 `file_bytes`、声明线性内存、静态数据结束地址以及各包资源大小。单纯主模块变小不能证明总 RAM 下降。
