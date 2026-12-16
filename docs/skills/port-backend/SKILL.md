---
name: port-backend
description: 为 xhcc 移植或扩展后端配置包、共享规则契约及必要的引擎支持，并验证标准目标文件、真实执行、资源预算与四应用 SD 部署。适用于已有 ISA 的包变体和需要诚实界定范围的新 ISA 移植。
---

# xhcc 后端移植

本 skill 是仓库文档，不安装到全局 profile。执行时从本文件定位仓库：`../../..` 是 xhcc 根目录。下列所有资源链接均相对此 skill 所在目录，不依赖仓库之外的指南或脚本。命令在 xhcc 根目录执行；工具链可安装在外部，其路径是可覆盖的环境参数。

## 1. 先读当前合同和源码

不要把本文快照当作能力清单的最终权威。2026-12-16 用户已确认 MPY 实板资源校验、C 编译与内部 ELF/BIN 链接成功，当前结果见[实板总表](../../board-validation-results.md)；下文带模块尺寸和 attempt 的记录是历史检查点，不回填旧数值。先阅读并记录当前版本：

- [包协议 v3](../../package-protocol.md)、[架构](../../architecture.md)、[后端边界审计](../../backend-engine-boundary.md)、[外置状态](../../backend-externalization.md) 和 [目标清单](../../targets.md)。
- 最接近的包清单：[ARM](../../../packages/arm/package.ini)、[RV32](../../../packages/riscv32/package.ini)、[i386](../../../packages/x86/package.ini)、[AMD64](../../../packages/x86_64/package.ini)、[C 输出](../../../packages/c/package.ini)。逐个读取实际规则文件，不仅看字段名。
- [模板接口](../../../include/xh_template.h)、[语义选择接口](../../../include/xh_semantic.h) 与 [语义选择合同](../../semantic-selector-v1.md)、[编码/标量选择接口](../../../include/xh_rules.h)。
- [目标布局接口](../../../include/xh_target_rules.h)、[目标描述合同](../../target-descriptor-v1.md)、[CPU 接口](../../../include/cpu.h)、[ABI 决策接口](../../../include/xh_abi.h)、[IR 计划与标量使用合同](../../abi-plan-ir-v2.md)。
- [对象描述接口](../../../include/xh_object_rules.h)、[重定位接口](../../../include/xh_relocation.h)、[重定位 VM 文档](../../relocation-vm-v1.md)。
- [构建入口](../../../Makefile)、[构建脚本](../../../tools/build.py)、[回归入口](../../../tools/test.py)、[make 子集](../../make-subset.md)、[SD 安装脚本](../../../tools/deploy_sd.py)、[资源预算](../../resource-budget.md)。

检查生产消费者，而不是仅确认 parser 存在。在 [引擎注册](../../../src/backend/registry.c)、[核心编译流程](../../../src/core/compiler.c)、[包加载](../../../src/packages.c) 及对应后端中追踪每个字段实际如何影响输出。若文件位置变化，先搜索并读取新位置，再更新引用；不要凭旧文件名臆造接口。

## 2. 决定移植级别和验收范围

先写一份可检查的范围说明，列出 ISA、端序、pointer/long/int 宽度、浮点、ABI、对象格式、汇编方言、运行库和支持的 IR 家族。

**已有引擎的配置包变体**：仅当现有引擎、IR wire、布局验证、寄存器/操作数和 ABI 合同能表示需求时，才允许只增加包。CPU 自定义别名、预定义宏、编码字段、有限语义选择、模板和已有 operand shape 的指令名称映射可以复用已有机制。当前 [RV 发射规则](../../rv-emission-rules.md) 的 `isa.mnemonics.r` 将 18 个 R-format mnemonic 映射到外部 encoding key/`rr_r`；复制包新增 `plus R_ADD rr_r` 已在不变主程序下实际返回 42。这是已有引擎可扩展映射的真实能力，不应写成“不能增加 mnemonic”；另有六条 immediate 和三条 shift-immediate 使用外部 `rr_i`/`rr_shamt` 映射、signed12/unsigned5 字段约束；不变主程序下新增 `newplusimm` alias 已实际返回 42。五 load、三 store、六 branch 的 `rd_mem`/`rs_mem`/`rs_rs_label` 也已外部映射，14 个编码有独立 oracle，新增 load/store/branch aliases 同主程序执行返回 42。既有这些正常指令的名称映射覆盖不能扩张为所有机器 grammar：pseudo lowering、system constants、符号/标签处理等仍有 native 机制。它们仍受已有 operand grammar、目标 ISA 与 ABI 合同约束，不是任意新 ISA；不为这次映射迁移虚构新的 manifest capability。

**新 ISA 或超出现有合同的 ABI**：当前注册、汇编 grammar、lowering、wire 和布局约束并非任意 ISA 插件系统。需要扩展共享描述/VM 合同或增加引擎实现时，明确列出主程序改动与重建要求。不要声称仅放一个目录即可支持任意 ISA，也不要为了这个说法把公共 C 前端复制到包中。

遇到难以搬出的目标专属 C 分支，定位其输入事实、选择政策、结果及副作用，再判断：

1. 目标无关的类型/图遍历、布局计算、checked arithmetic、ELF 序列化保留共享实现。
2. 目标决定的寄存器 bank、ABI 分类阈值、指令形状、编码和补丁公式应尝试用明确记录表达。
3. 现有 schema 无法表达时，改进有界共享合同及其消费者，并加入版本、预算、错误和阴性测试；不要假装把模板文本搬走就搬走了决策。
4. 暂未覆盖的分支在结果中逐项报告。不要以规则数量或目录位置代替完成度。

依据公开 ISA/ABI/ELF 文档自行实现逻辑，记录规范来源和边界。不得从 GPL 编译器复制实现代码或把受其约束的代码改名混入项目。公开规范中的规则与自行实现的算法应有可追溯依据；沿用仓库已有文件时保留其适用许可证声明。

## 3. 建立纯数据包

选择最近的生产包，用 copytree 复制配置、头文件及必要的 runtime 源码，排除 Wasm、目标文件、可执行文件和缓存。不要复制公共前端或旧子 Wasm 架构。

PowerShell 示例，仓库根目录运行；先选择实际 Python 路径：

```powershell
$Py = 'C:\Users\wth09\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe'
& $Py -c "from pathlib import Path; import shutil; source=Path('packages/riscv32'); destination=Path('packages/my-rv-board'); assert source.is_dir(); assert not destination.exists(); shutil.copytree(source,destination,ignore=shutil.ignore_patterns('*.wasm','*.o','*.obj','*.elf','*.exe','*.pyc','__pycache__'))"
```

示例名称仅表示同 RV32 引擎的板级变体，不能用它暗示新 ISA 已实现。修改新目录的 `package.ini`：

- `version=3`；`id` 必须等于目录名；`tools` 必须全局唯一，不与来源包重复。
- `target`、`cpu`、`abi`、可选 `engine` 选择实际受支持合同；未知或矛盾布局应拒绝。
- 所需资源采用包内相对路径：`include`、`options`、`encoding`、`selection`、`templates`、`object`、`relocations`、`cpus`、`target_description`、`aggregate`。以当前协议与 parser 允许字段为准，不添加猜测字段。
- `requires` 只声明生产消费者实际使用且支持的能力，如 `encoding.fields.v1`、`selection.scalar32.v2`、`codegen.templates.v1`、`semantic.selector.v1`、`abi.decision.v1`、`cpu.descriptor.v1`、`target.descriptor.v1`、`object.descriptor.v1`、`relocation.vm.v1`、`object.elf32`/`object.elf64`。不要声明尚未接入的实验能力。
- 能力名 CSV 非空、无重复、符合包协议语法。宿主只检查语法，编译器决定支持情况。缺省 legacy 接受不是新规则兼容保证。破坏记录意义时升级对应能力/schema，不能沿用旧名称静默解释。

参考 [宿主](../../../tools/xhcc.py) 保留工具之后的完整 argv；编译器参数由包方言/选项处理，不在桌面宿主硬编码参数名和位置。可先用 `--list-tools` 和 `--dry-run --json --trace-load` 检查 alias 与统一主模块选择。

## 4. 按合同接入目标政策

逐项记录“包记录 → 共享消费者 → 生成行为 → 测试”映射：

| 部分 | 工作与边界 |
| --- | --- |
| CPU/目标 | CPU 表允许同 ISA 配置与别名；目标描述在前端解析前建立宽度、能力和宏。严格核对 engine/ABI/data model，不能只改 ELF machine 掩盖错误指令。 |
| 模板 | 通过共享模板 VM 提供文本/参数替换。模板存在不代表 IR 调度、寄存器分配、控制流和调用算法都已外置。 |
| 语义选择 | 将规范化 family/operation/width/sign/form 映射模板与 pop/push；校验实际栈效果。未匹配的操作必须明确失败或列出有测试的兼容 fallback。 |
| 编码 | 使用有界字段编码、符号范围和对齐验证。Thumb 半字顺序、x86 变长字段等要按实际目标接口处理，不把一个 32 位 scatter VM 宣称为任意编码器。 |
| ABI | 核对参数/返回、变参、聚合、间接传递、栈对齐、callee-saved、运行库和跨 TU。关系表不能自行改变前端耦合 wire 表示；有限 schema 不等于通用平台 ABI。`aggregate=aggregate.rules` 有两个 x86_64 opt-in：`-frecord-sysv-abi`/`abi.plan-record.v1` 仅记录 typed IR 元数据；`-fuse-sysv-abi-plan` 消费版本 2 `SCALAR_VERIFIED` 标量 caller/callee 计划，校验 ABI 身份和规则指纹，支持已实现的整数/FP/指针及溢栈、标量变参。需要后者的包声明 `abi.plan-scalar.v1` 并由编译器能力表验证；声明不默认启用选项。另有 `abi.plan-small-int-struct.v1` 保留自然对齐 4/8 字节整数/指针结构合同，v2 扩展为 1..8 字节；两者均要求 builder flag 2 认证，依赖不规则尺寸的包须声明 `abi.plan-small-int-struct.v2`。仅 x86_64 use 路径可消费 `IR_AUX_AGGREGATE_EXACT` 的 1..8 字节精确传输，序列化与跨引擎 guard 必须验证；其余聚合仍被 use 模式拒绝。这个窄子集不等于完整 GCC/Clang SysV 聚合互操作，默认选项仍关闭。 |
| 对象 | 生成真实标准 ELF32/ELF64，交叉检查 class/machine/endian/flags/attributes、section、symbol、relocation。不得输出自定义 ARK 容器却称标准 ELF；C 输出包应明确输出 C 源码而非伪目标文件。 |
| 重定位 | 共享有限 VM 验证跨度、范围、对齐、指令形状、配对上下文并原子提交。枚举支持公式；外部标准 ELF relocation 留给 GNU/LLVM linker，不能称已经实现全部公式。 |

共享模板/语义/编码/ABI/对象/补丁 parser 应统一错误行为。测试未知版本、重复项、缺字段、未知能力、错误效果、整数溢出、非法寄存器、越界与错位、截断、缺文件。失败必须有资源路径/规则上下文诊断，不静默成功或留下可被误用的有效输出。

保持有限记录数、有限输入字节、有限输出和有界执行。按 [模板](../../../include/xh_template.h)、[编码](../../../include/xh_rules.h)、[语义](../../../include/xh_semantic.h) 等当前 header 的上限设计；不要凭本文扩大 parser 上限。按需加载实际大小的表，在路径/目标/模板 generation 变化时失效并释放旧缓存；不要静态装入所有包，也不要保留悬空模板指针。4 MiB 是 compact 的线性内存配置，general 默认 32 MiB，完整 MPY 主线为 7 MiB linear／3 MiB arena；按[工程预算](../../general-project-budgets.md)选择配置，并按[实板总表](../../board-validation-results.md)区分版本及测量范围。完整 MCU RAM 还含 runtime、WASI、文件系统和任务栈，不能从文件大小推断。

## 5. 构建四个独立应用

修改源代码/共享 schema 后统一重建，避免并发测试脚本覆盖公共产物。仅数据变体的 same-SHA 实验必须在基线构建完成后进行，实验中不得重建。

以下工具路径是当前 Windows 工作环境示例，可通过变量与脚本选项覆盖。先验证存在，不下载或安装未授权软件：

```powershell
$Py = 'C:\Users\wth09\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe'
$Sdk = 'D:\wasi-sdk-34.0-x86_64-windows'
$env:WASMTIME = 'C:\Program Files\Wasmtime\bin\wasmtime.exe'
$env:WASM_VALIDATE = 'D:\wabt-1.0.42\bin\wasm-validate.exe'
$env:WASM_OPT = 'D:\binaryen-version_133\bin\wasm-opt.exe'
& $Py tools/build.py --app all-apps --target all --sdk $Sdk --memory-mib 4
if ($LASTEXITCODE) { throw 'build failed' }
```

[根 Makefile](../../../Makefile) 默认构建四应用，也可分别构建 `xhcc`、`xhccm`、`xhccn`、`xhlinker`。`xhcc` 提供编译与受限链接；`xhccm` 加入进程内 make；`xhccn` 保留编译、排除链接；`xhlinker` 是独立 ARM Thumb/RV32 ELF 链接器，不带前端、IR/codegen 后端或 make。它们共享外部包目录，并非逐后端 Wasm。用 [四应用测试](../../../tests/test_four_apps.py) 验证真实行为和一致输出，并核对 map 中 xhccn 无链接器、xhlinker 无前端；本轮六项资源/隔离审计已通过，后续构建仍须重跑，不能只凭名称宣称隔离。

[无 Python 构建合同](../../no-python-build.md) 给出 [Makefile.nopy](../../../Makefile.nopy) 的直接 GNU Make→Clang→Binaryen→WABT 路径，不依赖 Python 生成源清单或必要中间件。Windows 可用 `D:/msys64/usr/bin/make.exe -f Makefile.nopy all`，并按机器覆盖 `WASI_SDK_PATH`、`WASI_CC`、`WASM_OPT`、`WASM_VALIDATE`、`MEMORY_BYTES`、`WINDOWS_BASH`、`HOST_TOOLS_DIR`、可选 `DLL_DIR`。实际无 Python 四应用构建及独立四应用功能测试已通过；最终 Python 四应用构建与完整回归也全部通过，两条构建路径的证据分别保留，不互相替代。四个模块各自遵守 4 MiB 线性内存预算，不能据此推断同时驻留只需 4 MiB。宿主 Clang 构建 Wasm 不等于 xhcc 生成 Wasm 或完成自举；未来闭环参见 [Wasm 自举计划](../../wasm-bootstrap-plan.md)。

## 6. 用真实执行和阴性用例验收

先跑小范围规则测试，再按 [完整回归入口](../../../tools/test.py) 串行运行要求的 gates；该入口中的测试可能构建/覆盖产物，不得与另一构建并发。保留命令、退出码、SHA、工具链版本和结果，未运行的测试明确列出。

- [host](../../../tests/test_host.py)、[包选项](../../../tests/test_package_options.py)、[能力](../../../tests/test_package_capabilities.py)：纯配置复制 alias，无包内 Wasm；raw argv、未知能力与坏清单失败。
- [CPU](../../../tests/test_cpu_rules.py)、[目标布局](../../../tests/test_target_rules.py)、[宏顺序](../../../tests/test_predefine_order.py)、[ABI](../../../tests/test_abi_rules.py)：布局/宏与真正消费者一致；实验库测试通过不代表生产已接入。
- [语义缓存](../../../tests/test_semantic_cache.py)、[字段/选择](../../../tests/test_rules.py)、[对象](../../../tests/test_object_rules.py)、[补丁](../../../tests/test_relocation_rules.py)：真实 C VM 和坏输入边界。
- [ARM](../../../tests/test_arm_rules.py)、[ARM relocation](../../../tests/test_arm_relocation.py)、[RV](../../../tests/test_rv_templates.py)、[x86](../../../tests/test_x86_rules.py)、[C 输出](../../../tests/test_c_rules.py)、[跨目标](../../../tests/test_targets.py)：真实编译、链接、执行，而非仅断言字符串。

新增 ABI 子集时先按接口阶段记录候选能力，再由实际互操作测试决定是否宣称支持。已接入的 `abi.plan-small-int-struct.v1` 保留 4/8 字节自然对齐整数/指针结构的兼容合同，`abi.plan-small-int-struct.v2` 扩展为 1..8 字节同类结构；依赖精确不规则尺寸传输的新包要求 v2，不因新二进制同时支持 v1 就把旧能力合同扩大。两者排除 packed、浮点字段、bitfield、union、array、变参聚合及超范围尺寸。计划 `SMALL_INTEGER_AGGREGATE_VERIFIED=2` 必须来自 builder 对原始类型图的认证，不得从单个 INTEGER fragment 猜测。后续扩展仍须验证 capability 注册、caller/callee 消费、非法/伪造计划拒绝、实际 Clang 双向混链；通过前保留 pending，不扩展既有测试证据，不默认启用选项。

已验证的 `abi.plan-small-sse-struct.v1` 仅覆盖自然对齐 F4 单 float、FPair8 双 float 和 D8 单 double；builder 必须同时验证原始类型与 single-SSE 分类。签名认证 flag 仅允许互斥 0/1/2/4/8/16/32，3 等组合或未知值拒绝。签名可同时含既有整数结构与 SSE 结构，并采用最高 flag 4；这不是允许单个结构混合 integer/float 字段，也不是全部 SSE word 组合。packed、bitfield、union、array、变参聚合仍排除。实际 906911 字节根产物在启用 Clang 且无跳过的八项 codegen 测试中全部通过，F4/FPair8/D8 参数/返回三条工具链路线、SSE 八寄存器后溢栈（结果 51）、GP 混合签名（15）和 canary 均通过，返回值包括 2.5、4.5/6.5、8.5。标量与已认证整数结构可同签名共存；这不是单结构混合字段或全部 SSE 组合支持，默认不启用。

`abi.plan-int-pair.v1` 另行认证且仅认证自然对齐 16 字节、offset 0/8 两个 64 位 `TYPE_LONG` 字段的结构，源类型及双 INTEGER 分类认证产生最高 eligible 签名 flag 8。不是全部 16B、long long 字段变体或 mixed-bank 结构。参数 `BYVALUE_ADDRESS=0x80000` 搭配低 16 位 size=16、无 FP-slot 标志，仅限 x86_64 use；它是内部源地址，不是 ABI 指针参数。两 GP 不足则整个 16B 入栈并回滚 GP 分配，后续标量可复用剩余寄存器；结果 RAX/RDX。caller bit36 仅申请内部返回缓冲，计划 `sret=0`，不新增隐藏 RDI 参数。评审时必须把这些内部表示与真实 ABI 显式区分，验证序列化和跨引擎/模式 guard，不能因为得到 buffer 地址就把指针传给外部函数。实际 910138 字节根产物 Clang 九项 codegen 测试全部通过，Pair16 三路线覆盖多 live buffer、嵌套调用、rollback 与 canary；不扩大为完整 SysV。

`abi.plan-mixed-pair.v1` 单独认证自然对齐 16B、offset 0/8 的三类 64 位字段组合：LONG/DOUBLE、DOUBLE/LONG、DOUBLE/DOUBLE，最高 eligible 签名 flag16。保留 flag8 twoLONG 合同，不扩大为其它 mixed fields。返回值按 bank 独立编号：INTEGER 用 RAX/RDX，SSE 用 XMM0/XMM1；DL 的第二个对象 fragment 仍是该 bank 的第一个，因此用 RAX 而非 RDX。参数无法完整入寄存器时两 bank 都回滚；BYVALUE_ADDRESS16、内部 buffer 与 plan.sret0 协议不变。实际 911959 字节生产根产物在 Clang 无跳过的十项 codegen 测试中全通过（6.966 秒），包括 LD/DL/DD 三路线、both-bank rollback、多 buffer 与 canary。默认 off，不等于任意 16B 或完整 SysV。

`abi.plan-small-mixed.v1` 仅认证自然对齐 8B、offset 0/4 的 INT32/FLOAT32 或 FLOAT32/INT32 原始字段组合，并要求 classifier 合并为 single INTEGER。最高签名证明级别 flag32 不是 OR，也不能因另一类型具有相同 placement shape 就放宽。浮点字段以原始位随 GPR/栈复制，不做数值转换。实际 911911 字节根产物 Clang 十一项 codegen 全通过无跳过，三路线 IF/FI identity 保持负零 0x80000000 和 qNaN 0x7fc12345，GPR fits/spill、canary、多 copies fixture 全返回 0。默认 off，非任意小混合结构或完整 SysV；后续扩展须有独立源类型证明与阴性边界。

ABI 计划改动还需依据 [计划 codegen 测试](../../../tests/test_abi_plan_codegen.py) 验证双 TU、Clang 双向混链、超范围 aggregate use 拒绝与过期指纹拒绝。实际 906421 字节根产物已在启用 Clang 的七项测试中全部通过：保留标量、4/8 字节参数/返回、GPR 溢栈、指针字段及三条工具链路线，并覆盖 1/2/3/5/6/7 字节不规则结构的 guard page、canary 与 GPR spill。`IR_AUX_AGGREGATE_EXACT` 的序列化、1..8 合法范围和仅 x86_64 use 消费约束须保留；不要以对齐后的 8 字节访问替代精确长度。该七项结果属于整数结构阶段：其中 float 聚合当时仍拒绝；后续八项结果仅另行认证上段三种纯 SSE 结构。packed、bitfield、union、array、超范围及变参聚合继续拒绝。不能将该结果扩展为 <=16 字节混合聚合、完整 SysV、刷新后的 SD 或实机支持结论；记录模式、标量 use、窄结构 use 和其余聚合未支持须分开验收。

布局评审还必须验证完整分配结果：重复寄存器、stack overlap、sret 预留寄存器和 finish 状态。SSEUP 只有同一参数且带显式 class proof 才可共享寄存器；当前 canonical plan 不含这些 class，重复寄存器应拒绝，不能猜测为合法 SSEUP。该一致性校验与 FNV 规则指纹都不是密码学签名安全。

IR/LTO 验收必须包含真实重载后的正例执行，不能仅测 round-trip 解码和阴性。实际 913259 字节生产根产物十二项 Clang codegen 全通过（6.498 秒）：LTO reload → Clang assemble → LLVM link → Unicorn 执行，entry=1。过期 FNV 阴性要求明确 stale-fingerprint 诊断，并排除模板缺失和文件 missing 等早期失败。重载必须补齐 default rule 注册且保留 custom alias，IPO/codegen 必须通过共享 target descriptor 恢复 pointer/long 宽度；这些初始化错误也应有正例捕获。此次流程验证不新增能力、不扩大 ABI 范围。

函数边界还必须在 native emission 前由持久化 source Type 重建 expected named-signature plan，使用共享 `plan_equal` 分别核对 parameter/result 引用。等价内容位于不同表索引应接受；独立布局合法但属于另一函数签名的计划应拒绝。实际 914446 字节根产物十三项 native codegen 与两项 IR 测试全通过：original 和 equivalent-different-index LTO 重发射后均执行 entry=1；单独替换 parameter 或 result 引用为 double 他函数计划，均得到精确 source signature mismatch 诊断。CALL 实参 Type 未持久化，调用点只能检查布局一致性，不能将函数重建检验扩张为全调用源类型认证或密码学安全。这不增加 schema/capability，也不扩大 ABI 类型范围。

输出与构建流程也要有真实失败注入和独立 oracle。[原子输出测试](../../../tests/test_atomic_output.py) 已在实际 WASI 故障用例中验证普通文件采用临时写入再 replace，写入/提交失败保留旧文件；stdout 不具备此原子替换语义，也不承诺 fsync、崩溃持久性或 I/O 安全隔离。当前 916162 字节构建的主 platform 7 项、make 35 项和 RV system 17 项已通过，完整回归仍按实际 runner 状态报告。[make 合同](../../make-subset.md) 的 `$+` 必须保留重复普通依赖、排除 order-only，重复声明以 recipe 声明依赖优先的 GNU 顺序输出；该行为已用 GNU 对照验证，不能以 `$^` 的去重输出冒充。RV ECALL/EBREAK/FENCE/FENCE.I 四个无操作数映射来自外表，额外操作数拒绝；不变主模块新增零参数 `systemnop` alias 已实际执行返回 42。trap 拼写只检查字节不执行，pseudo lowering 仍保留 native，不能扩大为 CSR、完整 FENCE grammar 或任意 ISA。后续进展按 [进度与路线图](../../progress-and-roadmap.md) 对照当前证据。

标准 ELF 的 ARM/RV32 共享 core 已有生产消费者：`xhcc`/`xhccm` 的显式 `.o` 链接路径和独立 `xhlinker` 调用同一 [有界 link core](../../../include/xh_elf_link.h) 与 [脚本解析合同](../../../include/xh_ld_script.h)，不再只是 reader/补丁基础组件。先读 [首阶段范围](../../elf-linker-first-stage.md) 并核对当前源码；若该早期计划仍有“尚未接驱动”的历史句，不可覆盖实际入口及测试证据。显式对象限于 ELF32 little-endian：ARM Thumb EABI5/base soft-float，或 RV32IM/ILP32 flags=0、无 RVC/RVE；不支持 `.c` 自动编译链接/混合输入、archive 自动提取、完整 GNU ld script 或自动提供 runtime。ARM 六类 REL 解码 ELF 隐式 addend，RV [标准 RELA 适配器](../../rv-elf-relocations.md) 使用显式 addend 和外部 VM；PCREL_LO 必须找到唯一同节 HI20 local anchor 且 LO addend=0，RELAX 只验证关联、不缩短指令。两者不能套用私有公式；受限 MEMORY/SECTIONS 脚本、ELF PT_LOAD 与按 Flash LMA 的 `.bin` 需要逐项验收，启动代码、data/BSS 初始化和 runtime 对象由调用者提供。

[借用式 reader](../../../include/xh_elf_read.h) 要求缓冲在视图生命周期内有效且不变；[reader 测试](../../../tests/test_elf_reader.py) 的 4950 检查与 [ARM ELF REL 测试](../../../tests/test_arm_elf_reloc.py) 的四项 GNU 对照是底层证据。实际 core 七项测试已通过 GNU 双布局、startup 符号、重定位执行及 objcopy binary 对照，脚本 parser 六项通过；无 Python 四应用功能测试已验证脚本驱动 ELF/bin 一致及 xhccn 拒绝链接。后续改动仍须测符号决议、节布局、PT_LOAD、两布局执行、聚合内存预算和错误保留旧输出。本轮最终 Python 完整回归全部通过，包括 core 7 项、parser 6 项、driver 21 项、four-app 1 项，以及四应用 SD 脚本/bin 与六项资源审计。四产物 xhcc/xhccm/xhccn/xhlinker 分别为 943305/973598/886226/288576 字节，各自声明 4 MiB 上限；map 确认 xhccn 无 linker、xhlinker 无 frontend。它们是该轮快照而非固定规格，当时实际设备峰值尚未测量；后续分场景记录见[实板总表](../../board-validation-results.md)；这些首版功能不增加未定义的 target-independent `requires` 名称，也不宣称任意 GNU 工程链接兼容。

后续脚本/预算验收以新增消费者的真实结果为准：本次四应用 945346/975635/886223/290669 字节快照已构建，ASSERT 消费七项与 parser 八项、SD 和七项资源测试已通过，最终完整 runner 也已全部通过。脚本支持有界最多 32 个 ASSERT；标准案例与 GNU 对照通过，但 `&&`/`||` 的短路求值是本子集明示合同，与 GNU ld 对未定义符号可能采用 eager 查找的行为有差异，不能宣称 drop-in/full GNU script。现代链接和独立链接入口的 `--memory-report` 仅统计 link-core 自有 requested heap：metadata、当前 input、script 和 output；不含 relocation VM/rules heap、runtime、stack、文件系统或 allocator 开销，非 MCU 总 RAM。实测 8 对象/64 globals 加 pointers，两入口峰值同为 58506/524288 bytes；1024-byte 小预算失败、旧输出保留且报告可读的测试已通过。每次扩展应重跑成功与故障报告，不用这一 fixture 推断其它输入峰值。

新增后端消费者应先读 [中立 IR 合同](../../ir-core-v1.md)、[独立类型/操作接口](../../../include/xh_ir_contract.h) 与 [legacy adapter](../../../include/xh_ir_legacy_adapter.h)，把 C token/Type 知识限制在显式兼容边界，不在新消费者中复制 TOK 数值解释。当前生产整数 `IR_BINARY` 消费者已覆盖五个引擎 i386/AMD64、ARM、RV 和 C，经 `xh_ir_legacy_binary` 取得 16 个中立操作 ID，再以 typed neutral enum 发射。ARM 的 reg-top、立即数和分支优化快路也必须在优化前预验证并消费中立操作；不得日后绕过验证重新按 raw token 任意判断。C 入口也须在 rules begin/CFG 处理前预验证全 program；其 8 字节槽位不自动把 int32 运算变成 64 位，SLOT64 资格按 target descriptor 的 ir-word=8 合同校验。C 发射无符号 32 位 DIV/REM 时必须先按 uint32 语义转换操作数，不能让 raw -1 的宿主槽位宽度改变结果。unknown token/aux 必须直接诊断拒绝，不能靠优化快路或包定义 `scalar.invalid` 规则绕过。legacy aux 和 ARKIR 数值保持兼容、不静默重解释。中立 core 本体不依赖 C Type/TOK，但 wide/FP/complex/unary、控制流等其它 opcode、C producer、优化器和 Type graph 耦合尚未全部迁移，不能据此宣称全 IR 已语言无关或已成为 SSA。实际 946354/976641/887207/290669 字节四应用完整回归与 SD 七项通过，各模块声明 4 MiB；C 完整十九项、独立 raw-negative uDIV/REM 与 SLOT64 五项也通过。无 C AST 的 core→legacy/codec→真实后端执行矩阵共十三个 CPU 用例通过（33.397 秒），保留 AMD64/ARM/RV 的 signed MUL=42、u32 DIV=2147483647、unsigned compare=1、RV 空 XHSELECT2 fallback，并加入 C 的三个真实执行用例；ARM/RV 非法 aux 拒绝仍保持。并发测试须使用每进程 TemporaryDirectory，并通过 `XH_IR_TEST_DIR` 等明确接口隔离发射汇编和对象，不能共用 output.s；此前共享路径竞态的失败不能算作成功证据。无 Python 路径的四应用全量构建也已实际 exit 0，其产物通过四应用功能 1/1 和真实 x86 规则 15/15；tiny dependency 三项另行通过。两条构建路径的证据独立保留，恢复 Python 产物后的 maps/SD 审计仍按其本轮最终日志报告，不由先前构建结果代替。此迁移不增加 capability 或扩大 ABI 范围。

共享链接的跨目标进展应看真实产物而非命名：本次专项 make 37/37 已验证精确 `xhlinker` 配方经共享 CLI 同进程执行，ARM/RV 两条 `.c → .o → ET_EXEC` 和增量构建均通过；这不改变单次现代驱动拒绝自动编译链接混合输入的边界。RV generic link 三项、标准 section writer 一项和 RELA adapter 四项已通过，分别覆盖共享布局/执行、RX text/RW data/NOBITS bss 与独立 data RELA、rodata/custom section，不能把修正 machine 字段当作跨架构支持。ARM [Thumb-1 baseline](../../arm-thumb1.md) 的生产 C→汇编→GNU M0 assembler/linker→CPU 及独立 IR 两项、direct-object 属性四项和 profile 三项已通过。它支持受限标量/局部控制流/直接调用；整数 DIV/REM 现通过外部 AEABI helper 记录生成调用，必须显式提供兼容的 helper runtime，生产四项 Thumb-1 测试中的七个 CPU 用例已用真实 GNU v6-M libgcc 验证。M0 raw SDIV 仍拒绝，global、FP/64-bit 和长分支 trampoline 仍不支持；MicroPython 仅作为公开逻辑策略参考、没有复制实现或 Python import 依赖。本次 DIV/REM 验证的四应用 959330/992370/897325/293905 字节快照已通过完整回归，各自声明 4 MiB；SD ARM/RV 的 CC/LD make 链及七项资源审计也全部通过，使用共享 generic link 符号检查且 xhccn 无链接器的负证保持。Thumb-1 C 证据仍仅为上述 M0 局部标量 baseline，不能扩大到其它 C 操作；本轮不添加 capability 或扩大 ABI 范围。

流式工作须按实际消费者分层验收：默认 XHCC 文件前端现已接通主文件/include source-pull → 1024B 有界 PP sink → 临时 spool → 1024B window lexer，而非仅 unused reader 基础。修复异常退出清理后的四应用 969817/1002861/907818/295810 字节最终完整回归及新部署版本的 SD 七项均通过，各自声明 4 MiB；生产 stream-compile 四项以 >1MiB 主文件和 header 在 ARM/RV 真正生成目标并链接执行尾函数返回 73，覆盖 >1MiB `-E`/stdout 字节一致、NUL 明确诊断、失败保旧输出、临时清理与故障注入。PP 两项保留 whitespace/hash/raw-asm 等 legacy 输出字节语义，lexer 两项、诊断四项及 ARM relocation 七项原预期也通过。spool 正常 destroy/publish 会摘除活动注册，`exit` 的 atexit 清理使用自有 heap path 节点而非栈指针；open/finished spool 的 exit(7) 和生产 arena OOM 无新增临时文件断言均通过。不得扩大为 `_Exit`、trap、断电或文件系统删除失败时必然清理。reader native/WASI 两项也通过，分配 poison 仅作用 source-reader 单元；文件系统清理 registry 允许分配。1MiB/1024B window、WASI 56B metadata 加 window 共 1080B 的无分配测量仍仅描述 reader，不是整个编译器或文件系统 RAM。

该流式输入/输出前端必须有可写 SD/临时目录，磁盘需容纳完整展开 TU；spool 后才词法分析，不是无外存的在线 PP/lexer 管道。当前仍有 8190B 预处理单元、4096B token 和 65536B asm body 等显式上限，超限应诊断；AST/IR 与代码生成内存随程序复杂度增长，长文件测试不等于任意复杂 TU 可在固定 RAM 编译。`#line` 仍按既有行为忽略，不能声称精确 physical/expansion origin 映射。range API 不自动提供 `.a` 提取。以下为流式前端初期的工程快照：当时 MicroPython 原始 Makefile 的 MCU 工程尚未构建验收；宿主 Python/预生成工具可以使用，可选 freeze 可通过副本中的明确小补丁禁用；SD MicroPython 镜像的 62060 个文件、2078336738B 已逐文件 SHA/size 校验零差异，原仓 HEAD/status 未变；这只证明完整复制，原始 Makefile MCU 工程仍未构建，不能冒充编译链接成功。

真实工程验收必须保留原入口和逐阶段证据。本轮 Python 四应用 970584/1005343/908589/295810 字节完整回归与 SD 七项通过，make 39/39 验证新增 `lastword`/`abspath`/`info`、`MAKEFILE_LIST`、quoted ifeq/else-chain 及变量开头规则一次展开；不能把它扩大为本轮无 Python 四应用重验。MicroPython 副本的显式 MCU-only profile 不启 freeze，原生成器预生成六个 headers，219 个输入/49 个 artifact 的摘要校验通过，宿主 Python/预生成工具允许使用。但原 minimal `-n` 入口仍在完整 OBJECT 展开时遇到 2047 text limit；`OBJ=` 只是定位后续 vpath 的诊断探针，不是原工程成功。真实 `obj.c` 在同 O0 下 GCC text=2864，新 xhcc `-E` 产生 24961 行，该阶段 bitfield width constexpr 31/29/30 的 parser 错误曾阻止生成 xhcc `.o`，后续结果见下段；不能把阶段性 `-E` 成功当作编译成功。assert/端序七项与 alloca guard 七项通过只证明各自合同，尤其 alloca 头识别/执行拒绝 guard 不等于支持其执行。保留失败位置和原输出，后续修复须重跑真实 TU/原 Makefile，不以删源清单、空 OBJ 或单项识别测试冒充整仓编译成功；本轮不改变 ABI。

该历史检查点的 Python 四应用 972625/1007543/910630/295810 字节完整回归与 SD 七项均通过。make A 40/40 已验证变量成功替换后释放旧值、失败保留旧值的 budget 行为；B–D 长列表流式表示尚未开始，完整 OBJECT 的 2047 限制尚未解决。位域 constexpr 六项通过真实 GNU ARM/CPU 返回 73：只支持明确整数表达式子集，base≤4B、32-bit container，目标宽度转换/unsigned wrap 和 `&&`/`||`/`?:` 短路有验证；binary shift/bitwise/compare/equality 尚不支持，非全 C99 ICE。MicroPython `obj.c` attempt3 预处理通过且原位域首错消失，但正常编译和 syntax-only 均在 IR 之前 arena OOM，没有 `.o`；未修改源 TU 或加大池来冒充通过。允许后续以独立开发 profile 尝试 8 MiB linear/2 MiB arena，再优化回目标预算，但该 profile 本轮未实施，也无扩容或新无 Python 构建验收结论。此检查点不扩大 ABI 或 capability。

后续成熟批次的默认四应用 974519/1009368/912526/296452 字节完整回归及 SD 七项均通过，默认仍为 4 MiB linear/1 MiB arena；language 24 项中的一个既有默认 skip 应如实保留，不写成无跳过。runtime typename/VLA sizeof 六项、MIR scope 回收四项、文件策略故障十二项和旧 atomic 七项均通过。RAM 改动释放不可达队列和整 CFG 标记的真实 pool 临时寿命，不转存新 heap/static；同 100-block CFG 重复十二次的 fixture 曾从 used/high=4800/4800 降到 0/400，不能把 fixture 数字当全部 TU 的峰值。driver 的阶段报告传递已通过真实 attempt7 snapshots 验证。文件输出 `no-replace` 对已存在目标明确拒绝、rename 次数为零，不隐式删除目标；stat 后 rename 不是原子 no-replace，需独占 namespace。默认 atomic 替换依赖已验证的文件系统，不能外推 NuttX 所有挂载或崩溃持久性。

该历史阶段的工程路线优先 host GNU make + host Python 预生成 + 直接 xhcc CC/LD；README 的相对路径命令已用 GNU make dry-run 验证，不依赖本机绝对工程目录。独立开发 profile 现已实际构建为 8 MiB linear/2 MiB arena，隔离默认产物/SD，非目标预算达标证明；真实 MicroPython attempt8 已完成 opt（used=2080792、high=2083344），随后申请 emit 16 KiB arena 失败，仍没有 `.o`，更没有完整固件。该 attempt8 阶段 caller-output buffer 仍只完成审计；后续生产实现与更大 profile 的结果见下段，不把后续成果回填为旧阶段通过。保留阶段数据、原 TU 与失败产物状态，继续优化回用户目标预算；本批不改变 wire、capability 或 ABI。

本次成熟缓冲优化的默认四应用 974281/1009130/912288/296452 字节完整回归及 SD 七项通过，默认仍为 4 MiB linear/1 MiB arena，未新增本轮无 Python 重验。common fixed-output/ARM caller-owned Thumb2 主文本路径已由两项生产测试验证：O0/O2、dense 180 分支且 >4KiB 文本与原动态路径逐字节一致，canary、zero-allocation 和容量失败均通过，不用新 heap 副本挪账；Thumb1 主文本及局部 rewrite 仍有动态路径，固定缓冲容量还须容纳 O2 中间峰值。真实 attempt9 同 8 MiB linear/2 MiB arena 下 emit 首次通过，used 净增零、high=2083344 不增，随后 assemble 申请 1536B、used=2096936/剩余216B 时 OOM，无对象。

随后独立开发 attempt10 采用 16 MiB linear/4 MiB arena，未改变默认或 SD 预算；同一 MicroPython `obj.c` exit=0，峰值 2154808B（超过 2 MiB 57656B），首次产生 25492B 对象。readelf/nm 均返回 0，确认 ELF32 little-endian ET_REL、EM_ARM=40、EABI5 flags=0x05000000，`.text`=9946B、`.data`=72B；六个核心真实 GLOBAL FUNC 位于 text 且带 Thumb bit，但符号 st_size=0 的限制需保留。192 条标准 ARM relocation 包括 76 CALL、51 MOVW、51 MOVT、14 ABS32。该结果只验对象结构，没有链接或运行，不是固件成功，也未达到原目标 RAM。下一阶段沿 host GNU make/host Python/直接 CC/LD 主线扩大真实 TU，继续记录资源与失败边界，不以开发 profile 成功代替默认预算优化。

最新成熟批次默认四应用 973836/1008682/911837/296452 字节完整回归与新部署 SD 七项均通过，默认仍为 4 MiB linear/1 MiB arena。宏最多 64 参数、参数聚合 8 KiB 与受限 unistd/ssize_t 四项 native/WASI 测试通过；这不是所有 GNU 扩展兼容。symbol borrowed-name unit 及真实同 PP 反事实验证减少 arena 峰值 29056B（2154808→2125752，1.35%），对象 SHA 相同，sema/IR 阶段增量分别保持 14496/14560B；借用必须满足 AST 名字生命周期，不以复制到其它未计内存挪账。真实 host GNU make attempt2 fresh 八个 TU 仍仅 5/8 成功，GNU 对照为 8/8；旧三类 PP 错误已消失，但 flexible global initializer、GNU 零长度数组及 aggregate/表达式诊断的三个新根因仅完成审计、未实施源码修复。增量构建只重试三项失败、五个成功对象 SHA 稳定。真实 `obj.c` 三条小整数路径的隔离测试共 66 xhcc/66 GNU 个 oracle/ABI 检查通过，但全对象严格链接仍因 unresolved symbols 失败；no-inhibit 诊断映像不算完整链接或固件。报告须同时保留成功、失败、诊断与资源数据，不能用隔离函数成功或小范围头文件兼容替代整个原工程验收。

该历史阶段优先级为 host GNU make 整固件 → RAM 5–6 MiB 优化 → xhccm 渐进兼容。当前已完成 xhccm 及用户实板 MPY 校验、编译和内部链接，见[实板总表](../../board-validation-results.md)。新成熟批次默认四应用 982389/1017240/920347/296452 字节完整回归及 SD 七项通过；默认仍是 4 MiB linear/1 MiB arena、128 KiB asm/32 KiB code。GNU zero-tail 六项、static flexible-tail 三项、checked constexpr 四项、CFG 二十六项、ARM alloca CPU O0/O2 共六百次及旧 builtin 七项、raw `##` 参数先拼接再 rescan 的 native/WASI 对照均通过。尾数组支持是明确的 GNU/static-storage 子集，私有 IR 对 `[0]` 仍拒绝；不是任意数组或序列化格式放宽。ARM alloca 有独立 CFG 资格/栈深约束，工作区需额外约 12*n heap，不能算作 arena 节省；其他四引擎 guard 和 Thumb1 限制保持。

固定 expanded 4 MiB arena/16 MiB linear、asm 512 KiB 的 920769 字节模块封存了真实原入口 139 TU 检查点：xhcc 120/139（120 个非空对象），GNU 139/139（71 非空、68 零代码）。模块/配置及 235 个资源在批次前后保持一致。全部 GNU 零代码对照中，61 个 xhcc 成功对象仅多出无条件复制 helper 相关 `.Lmcpyloop`/`.Lmcpydone`/`__aeabi_memcpy` 符号，另七项无对象；不能把 helper 冗余误判为 disabled 模块 PP 错误。十九项失败分类为 include 8、arena/IR 2、alloca CFG 2、ELF generic 2、extended asm 1、parser 1、declaration 1、runtime code-cap 1、vm 1。runtime 在该 profile 中 emit 通过，但 assemble 出现 site-outside-buffer 与汇编错误，无输出，非 arena OOM。`code-kib=256` 工具七项测试通过但尚未实际构建，不能声称已解除该失败。此检查点没有完整链接或固件；后续清除失败须保留原入口、原 TU、同配置/GNU 对照和严格链接证据，不用诊断映像或单函数执行代替。

新的成熟编译检查点已用默认四应用 987369/1022220/925277/296468 字节通过完整回归和 SD 七项，默认仍为 4 MiB linear/1 MiB arena；guard cache、宏注释、容量错误、void/unreachable、tentative-global、aggregate address、ARM pointer asm input 和 warning policy 等新增专项均通过，开发 profile 工具八项通过。const global 沿用现有 writer 的 `.data` 布局限制，不将该历史布局称为 const 语义丢失或已修只读节。

真实 host GNU make 原入口已在固定开发 compiler 925719 字节、8 MiB arena/32 MiB linear、asm 2 MiB/code 1 MiB 下完成 fresh 139/139 CC；模块、配置、资源及 GNU 对照保持可核验，原工程源码只读。最大 TU arena 峰值 6042144B 仅是 arena，不含 heap/runtime/stack，不能宣称总 RAM 已满足 5–6 MiB。下一真实 project linker 296531 字节已读入全部 139 对象、1948 sections、22284 symbols，requested heap 峰值 1227839/4194304B；原 `-nostdlib` 等 CLI 先被拒后，显式 `-T` 且不声称 GNU GC/map/cref 的适配调用仍在未修改的原脚本 `AT(_sidata)`（line 38、byte 1320）解析失败，无输出。AT 表达式支持当时仅在审计、未实施；全 TU 编译成功不等于完整链接或固件。保留原参数失败与适配参数边界，下一阶段继续原脚本链接验收，不暂停在“139 编译完成”，也不以更大开发预算替代后续目标 RAM 优化。

后续 AT 表达式小范围检查点已构建默认四应用 988656/1023505/925277/297724 字节（4 MiB linear/1 MiB arena），focused AT/parser/ARM/RV 共二十五项含 GNU oracle 通过，SD 七项与 247 managed resources 通过；本批没有重跑整套 tools，上一大批的完整回归证据应独立保留。regionless 输出仅验证非 alloc ARM attributes、不转发也不生成 PT_LOAD；explicit LMA 必须受 MEMORY 区域包含与非重叠约束。实际 link2 已用相同 139 对象/原脚本越过 `AT(_sidata)`，扫描 1948 sections/22284 symbols，requested heap 峰值 2594183/4194304B，仍 out=0 并在首个 undefined `__builtin_clz` 失败。原 `-nostdlib` 等 flags 拒绝与 `-T`/不提供 GC、map、cref 的适配调用须分别报告；入口阶段尚未触及，不能伪补 Reset_Handler 调用或声称入口已验证。真正 alloc 引用缺口为八个名称/四十一个引用（clz、expect 及六个 AEABI 名称），不是任意 libc/port 符号清单；内建实现与外部 GNU libgcc 对象/许可闭包此时尚未生产接入，不能假称已解决或混入项目 MIT 源码。该链接检查点没有固件，下一批须继续明确实现、外部 runtime 来源/许可及严格链接证据。

内建/PREL31 成熟检查点的默认四应用 991511/1026367/926280/299562 字节（4 MiB linear/1 MiB arena）已通过完整回归及 SD 七项。builtin clz/expect 四项与 fresh 139/139 CC 通过，真实 alloc 引用中两内建归零、余六个 AEABI 名称/三十七个引用；PREL31 十项、EXIDX 五项 CANTUNWIND-only、reader 4950 检查及原回归均通过。SD 中八个 GNU 15.2.1 multilib 对象组成约 9 KiB 外部 runtime 闭包，不是 xhcc 生成对象或项目核心 MIT 代码；保留 GPLv3 与 GCC Runtime Library Exception、vendor 来源和提取记录，vendor 对应源码尚未核验，不得把来源记录误写成已履行所有分发义务。实际链接采用显式 EXIDX profile，保留原脚本差异和异常表，data 使用 AT>FLASH/LOADADDR，不删除段、造 stub 或混入 GNU 用户对象来隐藏缺口。

真实 link3 扫描 147 对象、2033 sections、22364 symbols，requested heap 峰值 2748435/4194304B，在唯一 pyexec 复制-helper 完成标签处拒绝：symbol value=5668，text size=5658，超出十字节，不是合法 end-label。私有布局审计已定位 `.asciz` 的 hex escape 在 pass1 长度规划与 pass2 解码不一致，修复当时尚未生产实施，不能声称标签已修。该链接仍无 ELF/BIN/固件；PREL31/runtime 独立通过不等于最终已重定位异常表完成验收。提交成熟阶段后继续尺寸一致性、真实链接与执行，不暂停目标，也不将工具链外部闭包替代目标 RAM 优化。

字符串布局成熟批次以共享 decoder 统一 ARM pass1 长度规划与 pass2 字节生成，保持既有 escape 合同；GNU exact bytes/labels、容量阴性和分支 CPU=42 均通过。默认四应用 991331/1026187/926094/299562 字节（4 MiB linear/1 MiB arena）完整回归及 SD 七项通过。固定开发 compiler 926540 字节下 attempt9 fresh 139/139 CC 通过，8956 个 defined alloc symbols 全无越界，原 pyexec 完成标签变为 5654/text5658。相同 147 输入的 link4 实际 LD make 与 size 均 exit 0，首次产生 1360836B 标准 ARM ET_EXEC，vector/entry/`_sidata` 等结构布局通过；requested heap=2748435/4194304B。实际 xhlinker BIN=534168B，PT_LOAD flatten 逐字节一致；GNU objcopy=534164B，严格全等为 false，公共前缀一致，末尾四个零来自 `.data` PT_LOAD filesz=8016 含到 `_edata` 的 ALIGN padding，而 GNU section projection 不带。必须保留该差异，不能截 BIN 伪造 strict equal。

最重要的执行边界：独立 Unicorn 从原 vector Reset 启动，仅六条指令后在 Reset+0xe 的 `str r0,[r6]` 写地址零失败，裸 C 路径没有建立所需 frame；data copy、BSS zero、MMIO 和 main 均未到达。没有 ROM patch 或造寄存器值来绕过，也没有板上验收。因而本批只证明真实 ELF/BIN 文件结构与布局成功，不是可运行 MicroPython 固件、更不是 REPL 成功。后续必须继续修复真实启动路径并重跑原 vector，而不是将 linker exit 0、section 结构或 main 单函数 probe 当作目标完成；未归属的旁路报告也不作实现证据。

新启动成熟批次修复 ARM extern cache 达 128 条后静默遗漏：保留固定表，并以完整 program lookup fallback 查询，不增静态表；未知符号直接诊断，129/257 外部符号和私有 270-TU/clear 用例通过。默认四应用 991763/1026619/926520/299562 字节（4 MiB linear/1 MiB arena）完整回归与 SD 七项通过。SD 启动副本采用可审阅的四文件 profile 适配：basic ASM trampoline 只设置 SP/分支到普通 C 的 volatile data copy/BSS zero，再进入 `_start`；默认原 profile 和原仓只读状态保留。这不是通用 naked C 混合语句支持；新 140-TU manifest 明确允许这四个变更，不冒用旧 219 输入摘要声称完全相同。xhcc/GNU 各 fresh 140/140 成功，startup 七个符号引用无缺失。

148 输入 link5 的 LD make 与 size 均返回 0，requested heap=2735016/4194304B，产生 1351124B ELF 和实际 xhlinker 527728B BIN；PT_LOAD flatten 逐字节一致。GNU objcopy 为 527724B，严格全等仍为 false，尾四字节为动态 ALIGN 零填充，保留不截断。新 ELF 从真实 vector Reset 到 main 的 Unicorn probe 通过（128853 hooks、7.533 秒）：不造 r6、不预先复制 data、不 patch ROM；8016B data 都有 CPU write 覆盖且与 Flash/LMA 逐字节一致，2512B BSS 都由 CPU 写入并全零，真实 `_start`/stm32/gpio 路径只使用精确 MMIO 白名单的零读写模型。到 main 时 PC=134709536、SP=0x2001ffd0、r0=r1=0。此证据完成该适配 profile 的 host 编译链接与启动到 main 阶段，不等于 REPL 行为、真实外设或板上验收。下一步仍须验证基础 REPL，再优化总 RAM 至 5–6 MiB，不能将阶段成功标为整体目标完成。

今天仅编译修复的最终检查点：ARM naked 入口保留 raw asm、拒绝不受支持的混合形状，两项 focused 用例验证 CPU 结果 38、SP 回收与阴性拒绝。默认四应用 992303/1027159/927054/299562 字节（4 MiB linear/1 MiB arena）完整回归及新 SD 七项/247 managed resources 均通过。固定开发 compiler 927500 字节下 fresh 140/140 CC 通过，nlr 首指令为原期望 c460，startup 七个符号引用完整；相同 148 输入 link6 的 LD make/size 均 exit 0，ELF=1351124B、实际 BIN=527728B，PT_LOAD flatten exact。GNU objcopy=527724B，公共前缀相同、末四个 ALIGN padding 仍使 strict equal=false，保持原结果不截断。

新 ROM 在相同 Unicorn 模型中六个 REPL 阶段全部通过（68463 blocks、14.069 秒）：cold prompt、`print(3)`、变量值 7、输出 42、`1/0` 得到 TypeError 后恢复 prompt、再输出 6。TypeError 与 GNU minimal profile 的无浮点配置一致，不冒称 ZeroDivisionError，也不据此证明完整 Python 语义。ROM 前后 SHA 相同，无 fault/timeout、ROM patch、函数替换或寄存器补值；这是基本 REPL 的真实执行证据，仍非板上或全部外设验收。本日范围到此冻结，后端开放、RAM 5–6 MiB 和内置 make 等后续工作推迟，不混入本次提交，也不能把这个编译修复检查点写成整体目标完成。旁路后端报告和 RAM 原稿不作为本批实现或验收证据。

必须加入与本次变更匹配的 same-SHA 实验：对主 Wasm 做 SHA256；复制包，只改一条有效选择/编码/ABI/对象/补丁规则；用不变主模块生成代码；检查二进制/链接执行行为按预期改变；最后主模块 SHA 必须相同。至少一个坏规则应失败且不产有效输出。不能把规则记录数增加当作生效证据。

对机器码用 GNU assembler/linker 或 LLVM 的对应目标作为独立 oracle，比较实际指令字节和标准 ELF header/sections/symbols/relocation；用 Unicorn 在有支持的目标上执行算术、分支、内存、调用和边界样例。Unicorn 不支持的新 ISA 使用独立模拟器/硬件，说明覆盖限制；不要为了得到绿色结果伪装执行。C 输出交给独立宿主 C 编译器并验证运行。浮点、64 位、聚合、varargs、跨 TU 混编要按声明能力单独覆盖。

```powershell
& $Py tools/test.py
if ($LASTEXITCODE) { throw 'integration gates failed' }
& $Py tools/wasm_audit.py build/wasm/xhcc.wasm
if ($LASTEXITCODE) { throw 'xhcc WASI audit failed' }
& $Py tools/wasm_audit.py build/wasm/xhccm.wasm
if ($LASTEXITCODE) { throw 'xhccm WASI audit failed' }
& $Py tools/wasm_audit.py build/wasm/xhccn.wasm
if ($LASTEXITCODE) { throw 'xhccn WASI audit failed' }
& $Py tools/wasm_audit.py build/wasm/xhlinker.wasm
if ($LASTEXITCODE) { throw 'xhlinker WASI audit failed' }
& $Py tools/resource_report.py --self-test --json build/reports/resources.json --markdown build/reports/resources.md
if ($LASTEXITCODE) { throw 'resource report failed' }
```

[Wasm 审计](../../../tools/wasm_audit.py) 检查声明内存与导入/特性，构建脚本另用 WABT 做实际验证。记录四应用最终 SHA、线性内存和相关 map。审计不是 NuttX 实机运行证明；能力导入、指令支持与额外 runtime 内存需要目标环境验证。

## 7. 四应用 SD 部署和验收

选择可检查的安装目录，先构建再部署。不要在未确认路径时清空目录。部署脚本会写入四个应用和共享纯数据包，不安装忽略的子 Wasm：

```powershell
$Sd = 'D:\c_compiler_make_on_mcu\sd\xhcc'
& $Py tools/deploy_sd.py --sd $Sd
if ($LASTEXITCODE) { throw 'SD deploy failed' }
& $Py tests/test_sd.py --sd $Sd
if ($LASTEXITCODE) { throw 'SD simulation failed' }
```

也可使用根 Makefile 的 `deploy-sd`、`test-sd` 目标并覆盖 `SD_ROOT`。先确认部署目录有 sibling `xhcc.wasm`/`xhccm.wasm`/`xhccn.wasm`/`xhlinker.wasm` 和唯一 `packages` 目录。保持 guest `XHCC_PACKAGE_ROOT` 与 preopen 一致，尤其 make 的 `-C` 后仍能发现包。

[SD 测试](../../../tests/test_sd.py) 在一个预打开目录中模拟直接编译、make、多源、增量与替换 CC；它是桌面模拟，不是实机支持声明。为新包增加同样的直接与 make 构建、输出格式、增量和失败传播测试。检查部署清单哈希，设备侧再测实际 WASI imports、文件系统、峰值 RAM 与重复命令缓存释放。

## 8. 交付证据

最终报告给出：新增/修改文件；包与引擎/ISA/ABI 边界；新增或升级的 schema/capability 及旧包兼容策略；仍在 C 的目标决定；same-SHA 差异；GNU/LLVM oracle、执行、错误/资源/WASI/四应用部署的实际结果；未覆盖项和实机状态。只交付实际完成的结论，不把建议、静态审计、模板数量或模拟 SD 测试写成已完成的全 ISA/硬件支持。
