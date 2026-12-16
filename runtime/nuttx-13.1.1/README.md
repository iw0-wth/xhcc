# NuttX 13.1.1 运行时冻结模板

本目录固定 NuttX `4268617f28ad0ed7e900a081ea1b33c9347458b3`、nuttx-apps `3c772ea35b9245972e18999828f7b533e6fc57cc` 和 WAMR `8f86b37616f4fe52367b6b0ab05bc869ec403058`（`WAMR-2.1.0` 对应 commit）。BK7258 的 NuttX 13.1.1 演示工程 已成功运行；用户于 2026-12-16 直接确认 MicroPython 已在实板校验编译、链接成功。实板结果、测试场景与内存口径统一见 [实板验证结果](../../docs/board-validation-results.md)。锁文件记录源码身份与冻结时的机器验证状态，不把本目录模板的所有配置或故障场景标为已验收。

## 配置和构建

[nuttx.config](nuttx.config) 是配置片段，不是板级 defconfig。原冻结树 `nuttx/nuttx` 没有 `.config`；另一个有用户改动的 `nuttx_bk7258/nuttx` 板树包含 13.1.1 基线，并提供 T5AI-Core 的 AP WAMR 配置。冻结核查当时的活动配置为 CP_NET、非 AP，WAMR 关闭；这条历史快照不代表后来成功 demo 的配置。AP 配置的 16 MiB PSRAM 分配为 CP 4 MiB、AP 12 MiB。配置容量与具体实测内存口径应分别核对，不能在用户的活动 CP 树直接运行会 clean/替换配置的板构建脚本。应在独立构建环境核对配置与依赖，再编译。不能把本片段当成完整可启动配置。13.1.1 没有 `CONFIG_FS_IOCTL_FILEPATH`，不要从新版本复制该项。

WAMR 模板选择 传统解释器，启用 WASI 和 iwasm 任务；65536 字节宿主任务栈是配置起点，不是所有工作负载的实测充分值。已有实板成功结果见 [实板验证结果](../../docs/board-validation-results.md)；更换 WAMR 适配、配置或工作负载时，仍需核对所需的文件调用与栈空间。apps Kconfig 中建议 `main` 的历史说明不能作为使用浮动版本的理由。

apps 的 Makefile 使用 `archive/<CONFIG_INTERPRETERS_WAMR_VERSION>.zip` 并将 `wasm-micro-runtime-<版本>` 改名为 `wamr`，所以配置可直接写上述完整 commit。构建前核对既有 `wamr/`（尤其包含 `.git` 时）和缓存归档的来源，防止旧源码绕过下载。源码身份依据 [WAMR tag API](https://api.github.com/repos/bytecodealliance/wasm-micro-runtime/git/ref/tags/WAMR-2.1.0)；下载地址为 [固定 commit archive](https://github.com/bytecodealliance/wasm-micro-runtime/archive/8f86b37616f4fe52367b6b0ab05bc869ec403058.zip)。

宿主构建 xhcc 时显式使用冻结 runtime 和 compact 预算：

```sh
python tools/build.py --runtime nuttx-13.1.1 --budget compact
```

冻结构建定义 `XH_NUTTX_13_1_1=1`，在编译后的输出适配器中默认 no-replace，并拒绝 `atomic-replace`，同时运行命令仍显式传入策略。compact 配置的线性内存为 4 MiB、arena 为 1 MiB；一般构建默认 general 为 32 MiB 线性内存和 16 MiB arena。它们是配置预算，不是实际峰值。compact 的整机可用 RAM ≥8 MiB 只是规划建议，仍需计算模块、栈、libc 和 WAMR 开销并测量；不得把旧的“4 MiB”描述套到所有构建。可选 global heap pool 默认关闭，使用系统分配器；如启用，`CONFIG_INTERPRETERS_WAMR_GLOBAL_HEAP_POOL_SIZE` 单位为 KiB，必须覆盖运行时总需求，不能只按线性内存设池大小。

## NSH 中的字面命令

先实际挂载 `/mnt/sd` 并部署模块、packages 和源码，检查剩余容量。下面各行分别输入 NSH，不依赖 shell 函数、export、变量替换或反斜杠续行。冻结 apps 的 `nsh_fscmds.c:2101`/`nsh_command.c:387` 已确认 `mkdir [-p] <path>` 语法；需要板上启用目录操作且未设置 `CONFIG_NSH_DISABLE_MKDIR`。若裁剪掉该命令，应事先创建目录。

```text
mkdir -p /mnt/sd/tmp
mkdir -p /mnt/sd/out/build-001
iwasm --stack-size=131072 --dir=/mnt/sd --env=XHCC_PACKAGE_ROOT=/mnt/sd/packages --env=XHCC_TMPDIR=/mnt/sd/tmp --env=XHCC_OUTPUT_POLICY=no-replace /mnt/sd/xhcc.wasm arm-none-eabi-gcc -c /mnt/sd/src/add.c -o /mnt/sd/out/build-001/add.o
```

每次构建都把 `build-001` 改为新的、由本任务独占的目录（如 `build-002`），不要复用任何已有 `.o` 路径。重复运行同一输出命令应失败并保留旧对象。`--dir` 必须覆盖源码、包、临时文件与输出，且 `XHCC_TMPDIR` 必须可写、有足够容纳完整预处理文本的空间。目录存在不证明可写或空间足够。`--stack-size` 是 WAMR Wasm 执行帧/操作数栈参数，与 线性内存中的 C 栈及 NuttX 的宿主任务栈不同。上述 131072 是小例子的配置起点。历史上，WAMR 传统解释器 执行旧 8 MiB 线性内存 xhccm 模块时，MicroPython `parse.c` 在 128 KiB 执行栈真实溢出，256 KiB 单文件控制成功。这条历史记录与现已确认的完整 MPY 实板编译、链接成功同时保留，不能据小例子宣称所有配置的栈空间足够。具体成功场景和测量边界见 [实板验证结果](../../docs/board-validation-results.md)；EC600U 已有 7 MiB 版本的实板阶段采样与独立高水位记录；BK7258 的旧 8 MiB 数据不可当作 7 MiB 版本的数据。增大该栈必须计入运行时总预算，Windows 跟踪请求限额也不能代替 AP 实体 PSRAM 测量。

[env.sh](env.sh) 使用 POSIX `export`，只能在提供 POSIX shell 的环境用 `. ./env.sh` 加载。[compile-versioned.sh](compile-versioned.sh) 也是 POSIX shell 模板，运行方式为 `sh compile-versioned.sh build-001`；它要求一个新的 BUILD_ID，并用不带 `-p` 的 mkdir 拒绝复用任务目录。NuttX NSH 不保证具备 `/bin/sh` 或这些 POSIX 语法，不要把 shebang 当成兼容性证明。NSH 使用上面的字面命令；NSH 环境命令的可用语法与选项应以所选板启用的功能及 [NSH 手册](https://nuttx.apache.org/docs/13.1.0/applications/nsh/index.html) 核对。iwasm 的显式 `--env` 避免依赖宿主环境是否自动传入 WASI guest。

## 发布边界与剩余验收

13.1.1 VFS 覆盖 rename 会先删除目标，底层随后失败可能丢失旧文件，littlefs 也不能绕过这一 VFS 路径。no-replace 在发现目标存在时拒绝发布，但“检查后 rename”不是并发原子 rename-noreplace：整个检查到发布期间必须独占命名空间。xhcc 不主动删除旧目标，不等于底层 VFS 不会删除。原子可见性要同时由 VFS 和文件系统支持；flush/close 和 SYNC/DSYNC/RSYNC 标志也不构成掉电持久性保证。

MPY 实板编译、链接已成功；该结果的场景与数据见 [实板验证结果](../../docs/board-validation-results.md)。对本冻结模板的具体部署，仍应逐项记录最终 `.config`、`--list-tools`、新目录首次编译、重复输出拒绝且旧内容保持、临时写入/关闭/rename 失败处理、实际预打开映射、可写容量、RAM/栈测量口径和强制终止遗留临时文件恢复。编译、链接成功不自动覆盖这些故障注入场景；native/桌面 Wasmtime 的破坏性 rename 回归也只证明该适配器行为。完整冻结历史与勾选状态见 [冻结清单](../../docs/nuttx-13.1.1-freeze-checklist.md)，历史机器验证字段保留原值。
