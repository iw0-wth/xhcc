# 第三方架构级引擎 V1：合同与验收

状态：源码 SDK、中立 IR、通用 ELF writer 和有界外部引擎程序运行时已实现。固定 Wasm 双 ISA 包验收通过，主 compiler/package/CLI 已接通有界 C 整数子集的对象编译；三编译应用跨 TU 与 xhccm 配方测试通过。专用 xhlinker 已通过外部链接描述及重定位规则接通这两个 ISA 的 ELF/binary 生产链接，真实 C 端到端矩阵通过。完整 C/ABI 覆盖及旧后端全面迁移仍未完成，不能据此称全部引擎已彻底外置。现有配置包不等于第三方架构级引擎；新增头文件或回调也不构成最终验收。

## 必须达成的最终条件

冻结宿主 Wasm 后，仅增加第三方引擎包，即可为新 ISA 的已声明子集编译、链接和执行程序。第三方拥有 lowering、调用约定、栈帧、编码、符号及重定位创建；核心不得为该 ISA 新增名称分支。不采用每后端子 Wasm 应用。数据包必须通过预置且受限的引擎字节码/DSL 执行机制实现这些决策；仅增加模板键不够。

## 阶段 A：稳定源码 SDK，允许重编宿主

先打通有限而完整的纵向通路，不以任意字宽、全部 C ABI 和所有 legacy IR 迁移作为首版前置条件。

- 引擎 descriptor 版本、结构大小、引擎 ID、模型、IR profile、能力和生命周期均显式校验。
- 新中立函数 IR 独立于 C AST、Type 指针、token 和初始化器文本。首版限定 i32/u32，包含参数、局部变量、基本块、分支、直接调用、返回；块边界栈为空，非参数局部量初始化为零。
- 宿主在调用引擎前校验整个模块及能力，不支持与格式错误分别诊断。禁止退回另一个内置 ISA 冒充成功。
- open/compile_function/finalize/close 明确实例所有权和失败清理。对象事件使用 section、bytes、symbol、relocation，输出通过事务提交；失败必须 abort。
- 原 ArkBackend 与旧编译路径暂保留。新入口尚未接入 package/driver 时，不能宣称命令行已有第三方引擎能力。

当前接口见 [中立函数 IR](../include/xh_engine_ir.h) 和 [引擎宿主合同](../include/xh_engine.h)。它们是开发中的 V1，不是跨版本稳定 ABI 承诺。

开发中 API3 已补齐 implementation 绑定、section 属性、symbol binding/visibility、对象 format descriptor、CPU 表预检和事务前资源钩子，并已实现 ISA 无关的 ELF32 little-endian RELA 事务 writer。它仍不是任意对象格式/ABI 的完整实现；主 compiler/package/CLI 通过独立分支使用新合同，原内置目标继续保留旧通路。

## 独立引擎验收样例

实验 simple32 必须是独立编码、寄存器/求值模型和调用合同，不是重命名 ARM 或 RV。第三方目录仅引用公开新合同头文件，不包含 legacy C 类型或 token 头。

至少验证：

1. base/fast 两个 CPU 模型使用不同的真实指令编码，运行相同程序得到 42。
2. 三个函数覆盖参数、局部量、算术、条件分支和调用返回。
3. caller/callee 分属对象，通过未定义 symbol 与 call relocation 解析后执行。
4. 编码关键字节由独立 fixture 检查，raw image 由独立 ISA 解释器执行。
5. malformed/unsupported IR、未知 CPU、未知 relocation、位移溢出、未解析符号和资源超限都拒绝，失败不提交对象。
6. 引擎分配全部清理，输出故障即使被引擎忽略也不能 commit。

源码 SDK 通过后，接入清单可以包含第三方源和注册聚合单元，但不得为 simple32 修改核心 registry/packages/compiler/target model 的 ISA 名称判断。

API2 阶段已执行独立标准对象闭环：真实 simple32 引擎与通用 writer 在 native/WASI 各生成四个 ELF32 RELA 文件，对应输出逐字节一致；从 `.text/.symtab/.rela.text` 读取实际数据，按 LOCAL/GLOBAL 和 import/export 完成跨对象修补，base/fast 及两种对象顺序都执行得到 42。该测试解释器仅覆盖 fixture 指令子集，不能代替固定宿主包加载、通用 linker 或完整 ISA 验收。

## 阶段 B：固定宿主，外部引擎程序

开发中 API2 已补齐 program context 绑定、section 属性、symbol binding/visibility 和 object format metadata，避免注册多个包时依赖全局状态。有界引擎程序解释器及严格 loader 已实现，复用阶段 A 的 IR、服务、对象事件和错误合同；具体 wire 与验收边界见[引擎程序 V1 规范](engine-program-wire-v1.md)。独立 generic host 和三个编译应用已完成固定 Wasm 加载双 ISA 外包的受限对象编译验收。主 CLI 的真实 C 符号在跨 TU 中不依赖相同数值 ID；新架构链接执行使用独立测试消费者，xhlinker 尚未支持这些 ISA。引擎包携带版本化程序及资源，包含验证过的指令选择、合法化、ABI lowering、编码和 relocation 逻辑。

首个执行模型采用固定宽度指令、U32 寄存器、私有有界内存、包内调用深度与共享 fuel；只能读取受检 IR/配置字段及发射受 guard 检查的对象事件，不能调用任意 native 函数或访问文件。ISA 的宽度、偏移、prologue/call/return 和 encoding 均由包程序决定，宿主不识别 simple32 opcode 或 CPU 名字。第二个独立 word32 ISA 的同宿主验收已通过，防止 VM 实际写死为首个实验架构；这不扩大已声明的 IR 与 C 子集。

必须验证内存、指令燃料、循环/调用深度、事件数量和输出长度上限，禁止任意主机文件或内存访问。加载失败不得产生半个对象；程序不能绕过能力校验。两种 CPU、新 ISA、跨对象执行的同一套验收必须在宿主 SHA 不变时再次通过。

静态 SDK 成功不等于本阶段成功，通用 DSL 能加载也不等于架构程序实际可运行。

## 后续顺序

第三方引擎纵向通路和固定宿主验收后，PC GNU make/Python/xhcc 的 MicroPython 固件与有限 REPL 基线已重新验证，xhccm 也已完成真实工程编译和内部 ELF/BIN 链接。2026-12-16 用户确认 MPY 实板资源校验→C 编译→内部 ELF/BIN 链接成功，见[实板总表](board-validation-results.md)。继续维护这些基线并扩展配置范围；5～6 MiB 总编译任务 RAM 仍是优化目标，不能用线性内存上限或编译内存池用量代替总任务测量。
