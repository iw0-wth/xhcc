# 后端包能力边界：新 ABI、数据模型与 ISA

> 本文按“排除可执行后端包判据”的口径重写：**不把“包能不能带后端可执行文件/子 Wasm”作为主要论据**。
> xhcc 的 v3 包协议本来就不使用子 Wasm；即使假设第三方后端代码可以被某种方式加载，
> 当前共享引擎和 schema 仍然无法表达新 ABI、新数据模型或新 ISA。

基线：当前 `xhcc` 工作区，HEAD `5be2879`（2026-11-27）；工作区有未提交修改，引用行号以当前文件为准。

---

## 0. 结论

| 变更 | 只改 package、同一 Wasm | 结论 |
|---|---|---|
| 新工具别名、包 id、头文件、runtime、options | ✅ | 包层支持 |
| 同 ISA 新 CPU 别名、编码位布局、模板文本、部分选择规则 | ✅/⚠️ | 受已有 schema/operand shape 限制 |
| 同 ISA 新 mnemonic 别名（已有 operand shape + encoding key） | ✅（RV32 已验证） | 需要引擎已有对应 grammar/key |
| 新 ABI | ❌ | 前端 wire、caller/callee、frame/varargs、对象/重定位都是 C |
| 改 pointer/long/IR 字宽 | ❌ | 只允许 5 个闭合 data model；IR 协议和槽模型只覆盖 32/64 位模式 |
| 新 ISA | ❌ | 需要 instruction grammar、IR lowering、regalloc、ABI、object/reloc |
| 新 engine | ❌ | `ArkBackend` 是 C 接口，`registry` 静态，`engine` 只认 `rv32-rule-v1` |
| 新 instruction grammar / pseudo / system constants | ❌ | 汇编语法和 lowering 仍在 C |

**一句话：**

> 当前 xhcc 的包是“已有引擎的配置/政策包”，不是“后端引擎描述语言”。
> 新 ABI、新数据模型、新 ISA 需要跨过规则 VM 进入共享引擎的 C 机制，
> 而这一层没有对应的通用 schema 或接口。

---

## 1. 分层：包能影响哪一层

```text
package.ini + rules
      ↓
规则 VM：XHTEMPLATE1 / XHENC1 / XHSELECT3 / XHRELOC1 / ABI decision
      ↓
共享引擎：ArkBackend 的 emit_asm / assemble / link（C 函数指针）
      ↓
前端、IR、对象写入、重定位、运行库
```

- **包层**：manifest、工具别名、include、options、headers、runtime、规则文件。
- **规则 VM 层**：有界模板/字段编码/选择序列/重定位公式/ABI 决策记录。
- **共享引擎层**：`backend_arm.c`、`backend_riscv32.c`、`backend_x86_64.c`、
  `backend_c.c` 以及 `compiler.c` 的目标相关分支。
- **前端/IR/对象层**：C 类型布局、IR wire、ELF/relocation、运行库约定。

包能直接写到第二层；新 ABI/ISA 需要改第三、四层。

---

## 2. 新 ABI 为什么不能只靠包

### 2.1 `target.rules` 是闭合描述，不是通用 ABI 描述

`xh_target_rules_validate()` 对每个 engine 精确校验：

- pointer/long/int/long long/slot 宽度；
- ABI 字符串；
- `va_mode`；
- `vararg_words`；
- object machine/class；
- complex 支持；
- armcc/native asm；
- `slot64_ptrs`；
- IR word bytes。

见 [target_rules.c:19](../src/backend/rules/target_rules.c#L19)。

它只接受：

```text
arm
riscv32
x86
x86_64
c
```

这五个模型。未知 engine 直接拒绝。

`package.ini` 的 `target` 也只有这五个，`abi` 还要和目标精确匹配：

```c
if (!strcmp(p->target, descriptors[i].target)) {
    if (strcmp(p->abi, descriptors[i].abi) || !*p->cpu) ...
    if (*p->engine && (strcmp(p->engine, "rv32-rule-v1") ||
                       strcmp(p->target, "riscv32"))) ...
    if ((*p->encoding && !strcmp(p->target, "c")) ||
        (*p->selection && strcmp(p->target, "riscv32"))) ...
}
```

见 [packages.c:80](../src/packages.c#L80)。

所以：

> 不是“包里的 target.rules 写什么，编译器就支持什么”；
> 而是“包里的 target.rules 必须和主 Wasm 已编译的 5 个模型之一完全一致”。

### 2.2 ABI 的“决策记录”不等于 ABI 实现

当前有：

- `abi.decision.v1` 的 first-match 参数/返回分类记录；
- x86-64 的 `aggregate=aggregate.rules`；
- 可选的 `-frecord-sysv-abi` / `-fuse-sysv-abi-plan`。

但这些只覆盖 x86-64 的一个窄子集，而且：

- 显式 opt-in；
- 不能改变前端耦合的 wire 表示；
- 聚合、varargs、sret、寄存器 bank、栈对齐仍有大量 C 分支；
- 其他架构没有同样的通用 ABI 决策消费者。

`compiler.c` 的 varargs/va 处理直接按 target 名字分支：

```c
if (vbe->name == "arm" || "riscv32" || "x86") { ... }
if (vbe->name == "x86_64") { ... __ARK_VA_SYSV ... }
```

见 [compiler.c:1979](../src/core/compiler.c#L1979)、
[compiler.c:2024](../src/core/compiler.c#L2024)。

这不是“包给一张 ABI 表”能替代的。新 ABI 需要改：

- caller/callee 参数分配；
- 寄存器/栈传递；
- 返回值和 sret；
- varargs/va_list；
- 聚合分类；
- 栈对齐/frame；
- 对象符号/重定位；
- 运行库约定。

这些都没有通用 schema。

### 2.3 ABI 是跨层合同，不是 manifest 字段

一个 ABI 至少同时约束：

```text
C 源码语义
  -> 类型大小/对齐
  -> IR 参数 wire
  -> caller/callee lowering
  -> 寄存器分配
  -> frame/栈布局
  -> 对象符号/relocation
  -> 运行库 helper
```

`target.rules` 只有其中少量描述字段；真正决定调用约定的是
`backend_*.c` 和 `compiler.c` 的 C 代码。

因此新 ABI 不只是几张 policy 表，还需要可执行的 lowering 合同与算法。它可以由第三方引擎代码或受检引擎程序实现，并不要求永远写在宿主的目标专用 C 分支中；当前缺少的是对应的开放合同与消费者。

---

## 3. 改 pointer/long/IR 字宽为什么不能只靠包

### 3.1 前端确实会动态设置 pointer/long

`compiler.c` 会读 `target.rules`：

```c
type_set_ptr_size(td->pointer_bytes);
type_set_long_size(td->long_bytes);
irgen_set_64bit_slots(td->ir_word_bytes == 8);
irgen_set_slot64_ptrs(td->slot64_ptrs);
irgen_set_complex_words(td->complex_words);
```

见 [compiler.c:2307](../src/core/compiler.c#L2307)。

这说明设计上留了“数据模型参数”的口子，**但参数只覆盖 5 个已实现模型**。

### 3.2 IR 槽只有 32/64 两态，不是任意宽度

`irgen` 只有：

```c
static int g_irgen_64bit_slots = 0;
static int g_irgen_slot64_ptrs = 0;
static int g_irgen_complex_words = 4;
```

见 [irgen.c:986](../src/ir/irgen.c#L986)、
[irgen.c:990](../src/ir/irgen.c#L990)、
[irgen.c:1007](../src/ir/irgen.c#L1007)。

- `64bit_slots` 是 0/1；
- `slot64_ptrs` 只针对 x86-64 的“8 字节指针占一个 32 位 IR 槽”；
- `complex_words` 只有 1/4；
- 其余 `int`/`long long`/slot 宽度、栈槽布局、对象字段宽度，仍有大量 C 假设。

所以：

- 改 `pointer=2`、`long=8`、`IR word=16` 这类新模型，validator 会先拒绝；
- 即使绕过 validator，IR 生成、后端指令选择、栈槽、对象重定位也没有对应实现；
- `type_set_ptr_size/long_size` 只让类型大小变化，不会自动生成新 ABI/后端。

### 3.3 IR 协议把 target/data model 写进了二进制

`XHIR` 阶段文件头包含：

```text
target id
pointer size
long size
ABI
request fingerprint
```

见 [compiler.c:3554](../src/core/compiler.c#L3554)。

读回时逐项校验，不匹配直接报：

```text
stage IR protocol, target or data-model mismatch
```

见 [compiler.c:3566](../src/core/compiler.c#L3566)。

`xh_target_id()` 也只返回 1..5 五个值：

```c
arm=1, riscv32=2, x86=3, x86_64=4, c=5
```

见 [compiler.c:3549](../src/core/compiler.c#L3549)。

这意味着：

> 新 ABI / 新 pointer-long-IR 宽度不是“运行时读一个包参数”这么简单，
> 它同时是 **IR 二进制协议的一部分**。改它就要改协议、改所有消费者、改后端。

### 3.4 对象输出也按 target 名字分派

`compiler.c` 只对：

```text
arm / x86 / x86_64 / riscv32
```

有标准 ELF 输出路径：

```c
if (be->name == "arm")  return xhcc_arm_write_elf(...);
if (be->name == "x86" || "x86_64") return xhcc_x86_write_elf(...);
if (be->name == "riscv32") return xhcc_rv_write_elf(...);
```

见 [compiler.c:988](../src/core/compiler.c#L988)。

新 ABI/新数据模型即使前端能生成 IR，也没有对应的对象写入器、
重定位记录和运行库约定。

---

## 4. 新 ISA / 新 engine 为什么不能只靠包

### 4.1 引擎接口是 C 函数指针

`ArkBackend` 只有：

```c
emit_asm
assemble
link
```

见 [backend.h:32](../include/backend.h#L32)。

`registry.c` 是静态数组 + 编译期宏：

```c
g_backends[g_count++] = ark_backend_arm();
g_backends[g_count++] = ark_backend_i386();
g_backends[g_count++] = ark_backend_amd64();
g_backends[g_count++] = ark_backend_riscv32();
g_backends[g_count++] = ark_backend_c();
```

见 [registry.c:46](../src/backend/registry.c#L46)。

包只能选择已有 engine；`engine` 字段当前只接受 `rv32-rule-v1`，
且只配 `riscv32`：

```c
if (*p->engine && (strcmp(p->engine, "rv32-rule-v1") ||
                   strcmp(p->target, "riscv32"))) ...
```

见 [packages.c:82](../src/packages.c#L82)。

此外 `selection` 只允许 `riscv32`，`cpus` 只允许 `arm`，
`aggregate` 只允许 `x86_64`，`encoding` 不允许 `c`：

见 [packages.c:83](../src/packages.c#L83)、
[packages.c:308](../src/packages.c#L308)、
[packages.c:322](../src/packages.c#L322)、
[packages.c:327](../src/packages.c#L327)。

### 4.2 规则 VM 只覆盖“政策”，不覆盖“机制”

| VM | 能表达 | 不能表达 |
|---|---|---|
| `XHTEMPLATE1` | 键表、文本替换、`${N}` | 指令语义、IR lowering、寄存器分配 |
| `XHENC1` | 16/32 位字段散布、范围/对齐 | 指令 grammar、操作数解析、选哪条指令 |
| `XHSELECT3` | 有限 `scalar32` 操作序列 | 通用 IR 操作、ABI、regalloc、控制流 |
| `XHRELOC1` | 有限重定位公式 | 何时创建 relocation、addend/配对上下文 |
| ABI decision | first-match 参数/返回分类 | 通用调用约定、栈/frame、聚合 ABI |

具体：

- `XHTEMPLATE1` 只替换 C 已经引用的规则键；新键没有 C 消费者不会产生行为。
- `XHENC1` 是字段编码器，不是汇编器；它不知道 `add r0,r1` 的 operand 语法。
- `XHSELECT3` 只接 `IR_BINARY` 这类 `scalar32` 操作，且生产上只给 RV32 用；
  它输出文本，仍要目标汇编器接受。
- `XHRELOC1` 只算公式，不负责“这条指令该生成哪种 relocation”。

所以：

> 包能改“已有引擎已定义的决策点”；
> 不能新增“引擎的决策机制”。

### 4.3 新 ISA 需要改的 C 点

至少：

1. `src/backend/<isa>/backend_<isa>.c`；
2. `src/backend/rules/<isa>_rules.c`；
3. `registry.c` 注册；
4. `target_rules.c` 的 engine/data-model 合同；
5. `packages.c` 的 target/ABI 列表、engine 校验；
6. `compiler.c` 的对象写入、预定义、varargs/ABI 分支；
7. `build.py` 的 target/source 选择；
8. 重建 `xhcc.wasm`/`xhccm`/`xhccn`/`xhlinker`。

这不是“包内加目录”，而是“新增共享引擎代码”。

### 4.4 可以新增的 mnemonic 别名不等于通用 grammar

RV32 的 `rv.rules` 有 `isa.mnemonics.*`，把助记符映射到外部
encoding key 和 operand shape。复制包加：

```text
plus R_ADD rr_r
```

不变主程序实际返回 42；加 immediate、load/store、branch 别名也有执行验证。
见 [SKILL.md:27](skills/port-backend/SKILL.md#L27)。

但这是**已有 operand shape + 已有 encoding key** 的别名：

- 新 grammar（新的寻址模式、新的操作数组合）不行；
- 新 pseudo/lowering、system constants、标签/符号处理不行；
- 其他引擎是否有同样的外部 mnemonic 消费者，要按实际代码确认。

> 所以：**可以加别名，不能把“别名”扩张成“任意新 ISA”。**

---

## 5. 外移问题：搬走的是 policy，没搬走的是 mechanism

### 5.1 已外移

- ARM：551 条模板、227 条编码、语义选择、ABI/frame 描述；
- RV32：R/I/S/B/U/J 编码、scalar32 选择、模板、部分重定位；
- x86：模板、寄存器/opcode 字段、ABI bank/记录、部分选择；
- C：249 条语义/模板、类型生成政策；
- 对象：ELF machine/class/endian/flags/属性、内部 relocation 映射；
- CPU：ARM CPU 名称/别名/能力；
- 包层：manifest、别名、options、headers、runtime、路径。

这些确实让同一个 Wasm 能通过改包产生不同输出，测试也验证了：

- RV32 改 encoding，同一 compiler SHA 下结果 4096 → 8192；
- RV32 改 selection，`ADD` 从 `add` 变 `sub`，结果 13 → 7；
- 复制 ARM 包、无 `.wasm`，同一 `xhcc.wasm` 编译出 ELF。

见 [test_rules.py:92](../tests/test_rules.py#L92)、
[test_rules.py:128](../tests/test_rules.py#L128)、
[test_host.py:159](../tests/test_host.py#L159)。

### 5.2 没外移

- engine 注册、engine 选择；
- target/ABI/data-model 校验；
- 指令 grammar / 汇编器；
- IR lowering / 指令选择；
- 寄存器分配；
- 调用约定 / frame / varargs / sret；
- 聚合分类；
- 对象布局 / relocation 创建；
- 目标专用优化/legalization。

文档自己列得很清楚：

> ARM 优化器、复杂 IR/ABI/数据布局选择、部分位置计算、剩余合法化；
> RV32 其余 IR/ABI/汇编调度/重定位；
> x86 聚合八字节 class、frame/varargs/sret 部分算法、地址模式选择；
> C 的 IR 规范化调度和通用类型图遍历；
> 标准对象布局、literal/address 选择、addend 准备仍 C。

见 [backend-externalization.md:24](backend-externalization.md#L24)。

### 5.3 关键判断

**外移干净不干净，不是看“规则文件多不多”，而是看“决策有没有被包拥有”。**

当前状态：

- 模板文本、字段位、部分操作序列、部分 ABI 政策：包拥有；
- 选哪条指令、用什么 ABI、怎么分配寄存器、怎么布局对象、怎么创建 relocation：仍 C。

所以新 ABI、新数据模型、新 ISA 正好落在“没外移”的那一侧。

项目文档也明确承认：

> 当前所有后端均已有真实外部规则路径，但不能说所有后端算法已完全外置，
> 也不能说任意新 ISA 仅靠现有规则即可加入。

见 [backend-externalization.md:26](backend-externalization.md#L26)。

> 包可以修改已有引擎支持范围内的 CPU 别名、目标身份、宏、发射文本、
> 编码字段、部分操作选择和受限 ABI 政策。这与“同一宿主无需任何新引擎
> C 分支，只增加一个包即可支持任意新 ISA”是不同的完成条件；
> 后一条件**尚未实现**。

见 [backend-engine-boundary.md:12](backend-engine-boundary.md#L12)。

---

## 6. 重设验收标准后的判定

| 验收项 | 当前 |
|---|---|
| 同一 Wasm SHA，包改别名/头文件/runtime/options | ✅ |
| 同一 Wasm SHA，包改模板/编码/部分选择，输出改变 | ✅ 已验证 |
| 同一 Wasm SHA，同 ISA 新 CPU 别名 | ✅（ARM） |
| 同一 Wasm SHA，同 ISA 新 mnemonic 别名（已有 operand shape） | ✅（RV32 已验证） |
| 同一 Wasm SHA，新 instruction grammar / pseudo / lowering | ❌ |
| 同一 Wasm SHA，新 ABI | ❌ |
| 同一 Wasm SHA，新 pointer/long/IR 字宽 | ❌ |
| 同一 Wasm SHA，新 ISA | ❌ |
| 同一 Wasm SHA，新 engine | ❌ |

注意：这些“❌”**不是因为 Wasm 不能调用另一个 Wasm**。
WAMR 有 multi-module 能力，但 xhcc 当前包协议不使用子 Wasm；即使假设第三方
后端代码可以被加载，当前仍缺少：

- engine 注册/生命周期 ABI；
- 指令 grammar / operand parser；
- IR lowering / regalloc 钩子；
- ABI/对象/relocation 合同；
- 包到 engine 的版本化接口。

障碍在**共享引擎的表达能力和消费者耦合**，不在“包是否能带可执行文件”。

---

## 7. 第三方架构级引擎的实施顺序与验收

本节为审阅后的行动调整；前文对旧实现的能力判断保留，不因新接口草案而视为已解决。具体合同和未完成项见[第三方引擎 V1 计划](third-party-engine-v1-plan.md)。

最终验收是：**固定宿主 Wasm，只增加第三方引擎包，即可编译、链接并执行新 ISA 的已声明子集，核心不增加该 ISA 的名称判断。** 静态 SDK 是前置验证，不是最终目标。

先做有限而完整的纵向通路：版本化 descriptor/注册、能力预检、独立于 C AST/Type/token 的函数 IR、引擎实例生命周期和事务对象事件。第一子集支持 i32/u32、参数、局部量、基本块、分支、直接调用与返回；其他能力明确拒绝。不能把任意字宽、完整 C ABI、所有现有后端迁移设为第一个子集的前置条件。

独立第三方目录实现真正的新 simple32 ISA、两种 CPU 模型和独立解释器，验证跨函数及跨对象调用、重定位、失败不提交。基础设施冻结后，接入变更只能位于第三方源码/资源/注册清单，不允许为该 ISA 再改 registry/packages/compiler/target-model 分支。直接生成对象的引擎不必先实现文本汇编 grammar。

随后接有界引擎字节码/DSL 执行机制，包携带 lowering、ABI、编码及 relocation 程序，不采用子 Wasm 应用；复用同一合同、燃料/内存/深度限制和上述新 ISA 验收，以宿主 SHA 不变为证。ABI 是可由第三方实现的政策与算法合同，并非必须永远留在宿主 C 中。

下面四项是需要逐步去除的跨层耦合，不能用“先全部实现”替代上述可执行的阶段验收：

### 7.1 把 target/data model 变成运行时合同

- 前端、IR、后端、对象写入都消费同一个 `TargetModel`；
- IR 协议显式携带并校验版本；
- 去掉 `target_rules_validate` 的 5 组精确分支；
- 支持 pointer/long/IR word 的通用布局，而不是 32/64 两态。

### 7.2 把 ABI 变成通用描述 + 通用 lowering

- 寄存器 bank/分类、参数/返回、varargs、sret、聚合、栈对齐；
- 不能只靠 first-match 记录；
- 必须能改变前端 wire 和 caller/callee。

### 7.3 把 ISA 变成通用 instruction grammar + lowering

- operand 语法、寻址模式、寄存器/立即数约束；
- IR 指令到目标序列的合法化；
- 寄存器分配接口；
- 对象/relocation 创建合同。

### 7.4 定义 engine 插件 ABI

- 即使是静态链接的第三方 engine，也要有稳定接口；
- 当前 `ArkBackend` 只有 3 个函数，不足以表达上述内容。

当前 `XHTEMPLATE1`/`XHENC1`/`XHSELECT3`/`XHRELOC1` 是很好的**有界 policy VM**，
但还不是**backend description language**。

---

## 8. 最终结论

- **排除“包不能带可执行后端”这个论据后，结论仍然是：**
  - 新 ABI、改 pointer/long/IR 字宽、新 ISA、新 engine **不能只靠包完成**；
  - 现有 Wasm 里的 target 模型是闭合的，IR 协议和 ABI/对象/后端消费者是写死的；
  - 规则解释器只外移了 template/encoding/selection/reloc 的**政策**，
    没有外移 instruction grammar、lowering、regalloc、ABI 和 object layout 的**机制**。
- **外移没有干净**：包层和数据/政策层较干净；engine/ABI/ISA 机制仍在 C。
- **第三方能做的是“已有引擎的独立配置包”**，不是“独立后端引擎”。

---

## 9. 证据索引

| 主题 | 文件 |
|---|---|
| 包协议、无子 Wasm、无 per-package loading | [package-protocol.md](package-protocol.md) |
| 外移状态与未外移清单 | [backend-externalization.md](backend-externalization.md) |
| 后端/引擎验收边界 | [backend-engine-boundary.md](backend-engine-boundary.md) |
| 后端移植步骤与“已有引擎/新 ISA”区分 | [port-backend/SKILL.md](skills/port-backend/SKILL.md) |
| target/ABI/data model 精确校验 | [target_rules.c](../src/backend/rules/target_rules.c#L19) |
| package target/engine/规则门禁 | [packages.c](../src/packages.c#L80) |
| 前端消费 pointer/long、IR 槽开关 | [compiler.c](../src/core/compiler.c#L2307) |
| IR 阶段协议与 data-model 校验 | [compiler.c](../src/core/compiler.c#L3554) |
| IR 槽只有 32/64 两态 | [irgen.c](../src/ir/irgen.c#L986) |
| 静态 engine 注册 | [registry.c](../src/backend/registry.c#L46) |
| `ArkBackend` C 接口 | [backend.h](../include/backend.h#L32) |
| 对象写入按 target 名字分派 | [compiler.c](../src/core/compiler.c#L988) |
| 同 Wasm SHA 下改包生效 | [test_rules.py](../tests/test_rules.py#L92)、[test_host.py](../tests/test_host.py#L159) |
