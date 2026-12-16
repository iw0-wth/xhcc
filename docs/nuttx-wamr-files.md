# NuttX/WAMR 文件访问与输出发布

本说明用于配置 xhcc 的 WASI 文件接口。它依据工作区审计文件 `NUTTX-WAMR-XHCC-API-COMPAT.md` 的源码调用链分析，并非真机验证报告。原审计文件不属于本仓库，因此这里保留版本和关键结论，不链接外部工作区路径。

| 来源 | 核对版本 / commit |
|---|---|
| NuttX `nuttx-13.1.1` | `4268617f28ad0ed7e900a081ea1b33c9347458b3` |
| NuttX master 快照 | `d729a200002ba9b5551c8f319d284e09504cd980` |
| nuttx-apps `nuttx-apps-13.1.1` | `3c772ea35b9245972e18999828f7b533e6fc57cc` |
| nuttx-apps master 快照 | `f0dc662c0152028d2796beb6b8533be26cf079d2` |
| 本地 WAMR 调用链 | `fd3c104`，2026-11-19 快照 |

冻结部署使用 WAMR `WAMR-2.1.0` 对应的完整 commit `8f86b37616f4fe52367b6b0ab05bc869ec403058`（[tag API 来源](https://api.github.com/repos/bytecodealliance/wasm-micro-runtime/git/ref/tags/WAMR-2.1.0)），与上表历史调用链快照不同；配置写 commit，不写浮动 `main`。原审计时没有板级 `.config`，这是当时的审计范围。2026-12-16 用户已确认 MPY 实板资源校验、C 编译与内部 ELF/BIN 链接成功，见[实板总表](board-validation-results.md)。历史 API 审计不能自动认证另一版本或配置的全部文件语义；配置片段和运行命令见[冻结模板](../runtime/nuttx-13.1.1/README.md)。

## 配置与目录

启用 WAMR 的 WASI libc，并按实际 NuttX 版本核对相关配置项：

```text
CONFIG_INTERPRETERS_WAMR=y
CONFIG_INTERPRETERS_IWASM_TASK=y
CONFIG_INTERPRETERS_WAMR_LIBC_WASI=y
CONFIG_INTERPRETERS_WAMR_VERSION="8f86b37616f4fe52367b6b0ab05bc869ec403058"
CONFIG_INTERPRETERS_WAMR_CLASSIC=y
# CONFIG_INTERPRETERS_WAMR_FAST is not set
# CONFIG_INTERPRETERS_NONE is not set
CONFIG_INTERPRETERS_WAMR_STACKSIZE=65536
CONFIG_FS_FAT=y
CONFIG_FAT_LFN=y
```

这是配置片段，须合并进所选板配置并解析依赖，不能视为完整 defconfig 或已生效的 `.config`。可选 `CONFIG_INTERPRETERS_WAMR_GLOBAL_HEAP_POOL` 默认关闭；如启用，`CONFIG_INTERPRETERS_WAMR_GLOBAL_HEAP_POOL_SIZE` 单位为 KiB，需按模块、线性内存和运行时总开销测量设定。

所审计的 NuttX master 还需要 `CONFIG_FS_IOCTL_FILEPATH=y`。WAMR 使用预打开目录的 dirfd 调用路径接口，NuttX 再经 `F_GETPATH` 还原目录；关闭此选项会使相关 `openat/statat/renameat/unlinkat` 路径失败。`DEFAULT_SMALL=y` 时尤其要显式检查。冻结的 13.1.1 没有同名配置门（`F_GETPATH` 无条件编译，不要设置 `CONFIG_FS_IOCTL_FILEPATH`），但文件系统仍须实现相应路径查询能力；xhcc 的 C 文件接口不能绕过该部署约束。

给 WAMR 预开放源码、包、输出与临时文件所在目录，并保证临时目录可写且有足够空间。示例使用 guest 可见路径：

```sh
mkdir -p /mnt/sd/tmp
mkdir -p /mnt/sd/out/build-001
iwasm --stack-size=131072 --dir=/mnt/sd \
  --env=XHCC_PACKAGE_ROOT=/mnt/sd/packages \
  --env=XHCC_TMPDIR=/mnt/sd/tmp \
  --env=XHCC_OUTPUT_POLICY=no-replace \
  /mnt/sd/xhcc.wasm arm-none-eabi-gcc -c \
  /mnt/sd/src/add.c -o /mnt/sd/out/build-001/add.o
```

每次选择新的 BUILD_ID 目录，并在任务间独占该输出命名空间，不复用已有 `.o`。上述续行形式供 POSIX shell 参考；NSH 逐行字面命令见 [模板 README](../runtime/nuttx-13.1.1/README.md)，不假定 NSH 支持 export、函数、命令替换或 `/bin/sh`。各版本 iwasm 的 `--dir`/`--map-dir` 和环境变量语法需按所固定版本确认。桌面参考宿主 [tools/xhcc.py](../tools/xhcc.py) 会把宿主环境中的 `XHCC_TMPDIR`、`XHCC_OUTPUT_POLICY` 显式传给 guest；路径仍必须处于允许访问的目录映射中。

宿主任务栈与 Wasm 线性内存中的 C 栈是不同预算。原调用链分析建议以 64 KiB 宿主 WAMR 任务栈作为待测起点，不能将它视为已经证明的最低值，也不能与应用构建的 Wasm C 栈大小等同。请在目标板、解释器/AOT 模式和代表性编译任务上测量栈与总内存。当前 general 构建默认 32 MiB 线性内存和 16 MiB arena；冻结建议显式选择 `--runtime nuttx-13.1.1 --budget compact`，其配置为 4 MiB 线性内存、1 MiB arena。compact 的可用 RAM ≥8 MiB 只是规划建议，不能作为所有应用或板的内存证明。

## 选择输出发布策略

[flash_fs.h](../include/flash_fs.h) 和 [文件适配器](../src/platform/wasi/flash_fs_host.c) 为普通文件写入与 `fs_spool_publish` 统一使用以下策略：

| `XHCC_OUTPUT_POLICY` | 行为与前提 |
|---|---|
| 一般构建未设置或 `atomic-replace` | 完整写入、flush、close 临时文件后，调用平台替换接口。只有已经验证其覆盖和失败行为的 VFS 与文件系统组合才能支持所需原子可见性；名称不是能力探测或平台保证。冻结构建定义 `XH_NUTTX_13_1_1` 后默认 no-replace，并拒绝显式 `atomic-replace`。 |
| `no-replace` | 发布前发现目标存在就返回错误，不调用 rename。仅目标明确不存在时才继续。要求本任务独占输出名称，检查至 rename 完成期间没有其他写入者。 |
| 空值或其他值 | 配置错误，拒绝发布，不静默回退。 |

所核对的 NuttX 13.1.1 VFS 在覆盖 rename 时先删除目标。master 快照先尝试文件系统 rename，失败且目标存在时删除再重试；FAT 的已有目标会触发此路径。因此这些 NuttX/FAT 组合不能依靠普通覆盖 rename 满足“失败保留旧文件”。部署时应显式使用 `no-replace`，不能通过一次成功覆盖试验自动推断失败时也安全。

`no-replace` 会拒绝已有输出，直接重复覆盖的增量构建因此不能照旧运行。可使用每次构建独立目录或带版本的对象/镜像名称，或由宿主采用经过验证的发布接口完成更新。不要用“备份旧文件、删除或改名、再发布”的流程冒充原子替换。

存在性检查加 rename **不是原子 rename-noreplace**。WASI Preview1 不提供该并发保证；其他任务在检查之后创建同名文件仍可能受底层 rename 行为影响。必须独占输出名称；需要并发更新时应由宿主提供并验证更强的发布原语。

`fd_fdstat_set_flags` 的 SYNC/DSYNC/RSYNC 标志及 flush/close 成功也不等于数据已经在断电后持久保存，本接口没有 fsync 或存储事务保证。正常错误会清理临时文件；trap、强制终止或掉电可能留下临时文件，恢复流程只能清理确认属于失败任务的临时数据。

## 部署验收

先验证包扫描、预打开目录及小文件编译，再验证实际输出策略：

1. 在 `no-replace` 下首次写入新的版本化输出应成功；重复写入应失败，旧文件内容保持不变。
2. 对临时文件写入、flush/close、rename 路径注入失败，分别检查普通输出和 spool 发布，确认旧内容及临时文件清理行为。
3. 核对实际 NuttX VFS 与文件系统源码及配置；若采用 `atomic-replace`，还需在该组合上验证覆盖失败语义，不能只验证成功路径。
4. 记录真实 WAMR 版本、运行模式、预开放目录、栈设置和内存峰值。

仓库的 [发布策略测试](../tests/test_output_policy.py) 使用 WASI 文件和模拟的破坏性 rename 检查两种发布 API，包含拒绝已有目标时 rename 调用为零的断言。这些历史测试验证适配器合同；当前 MPY 板端构建成功及内存采样见[实板总表](board-validation-results.md)。逐故障注入和并发/掉电语义仍按上列具体项目分别验证，成功构建不自动覆盖所有故障组合。
