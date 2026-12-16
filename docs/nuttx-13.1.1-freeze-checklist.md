# NuttX 13.1.1 冻结清单与 xhcc 文件 API 问题汇总

> 目标：把项目冻结到 `nuttx-13.1.1` 对应提交，并明确 xhcc 在这个基线上必须做什么、哪些问题不能忽略。
>
> 当前状态更新：2026-12-16 用户已确认 MPY 实板资源校验、C 编译与内部 ELF/BIN 链接成功，见[实板总表](board-validation-results.md)。本文原始问题分析、代码片段、历史预算与勾选保留作冻结审计快照，不能当作当前“尚无板测”的结论。冻结构建现定义 `XH_NUTTX_13_1_1`，默认 no-replace 并拒绝 atomic-replace；发布注释、文档和破坏性 rename 回归已修正。逐板配置归档、故障注入和特殊文件系统语义仍需按具体项目记录，不由 MPY 成功自动扩大。

## 0. 冻结基线

| 仓库 | 冻结 ref | Commit |
|---|---|---|
| NuttX | `nuttx-13.1.1` | `4268617f28ad0ed7e900a081ea1b33c9347458b3` |
| nuttx-apps | `nuttx-apps-13.1.1` | `3c772ea35b9245972e18999828f7b533e6fc57cc` |

说明：

- `nuttx-13.1.1` 是 annotated tag，tag 对象为 `570ce184a8844760fd617e51e76d037593630cf1`，指向 commit `4268617f...`。
- **冻结写 commit，不写 tag 名**；tag 可能被重新指向。
- 当前本地两个仓库都是 detached HEAD，工作区干净。
- `nuttx-apps-13.1.1` tag 指向 `3c772ea...`，与 `nuttx-apps-13.1` 当前 tip 相同。
- 对照参考：`releases/13.2` tip 为 `4a602e7dcc2c0044ddcba065a3c6dc12833a0b5d`（无 tag），`nuttx-apps` 13.2 tip 为 `d2942b9524f38d2da2c7893c0f2b6fd2238544ce`。只有需要新 rename/FS_IOCTL 语义时才考虑。

建议项目锁文件至少记录：

```text
nuttx_commit=4268617f28ad0ed7e900a081ea1b33c9347458b3
nuttx_apps_commit=3c772ea35b9245972e18999828f7b533e6fc57cc
wamr_commit=8f86b37616f4fe52367b6b0ab05bc869ec403058
```

WAMR 的实际版本由 `CONFIG_INTERPRETERS_WAMR_VERSION` 决定；NuttX 构建会下载对应归档，**不能只记录 NuttX 而忽略 WAMR 版本**。冻结选择 `WAMR-2.1.0` 的上述 commit（[GitHub tag API](https://api.github.com/repos/bytecodealliance/wasm-micro-runtime/git/ref/tags/WAMR-2.1.0) 已核对身份）。apps Makefile 支持 `archive/<40位commit>.zip` 及对应解压目录。已下载锁定 commit 的归档，SHA-256 为 `ad056a6b7e97409c874e9bf25cdea30f248cdc708ab80845942df849a8781521`。源码核对确认 NuttX 平台编入 libc-WASI/SSP，14 项核心文件 imports 均有注册和实现；rename 仍直接走原生 renameat，不增加失败保留保证。入口支持 `--stack-size`、`--dir`、`--map-dir` 与 `--env`，后三类各上限 8 项。以上身份与源码核对是历史审计；后续用户已完成实板 MPY 构建验收，当前结果见[实板总表](board-validation-results.md)，不以早期审计状态覆盖新结果。


---

## 1. 结论摘要

1. **13.1.1 的文件 API 不缺符号**：`openat/fstatat/renameat/unlinkat/fdopendir/telldir/seekdir` 都存在，`F_GETPATH` 无条件编译。
2. **13.1.1 缺的是新语义**：覆盖 rename 会先删目标再 rename；`lib_getfullpath` 忽略 `F_GETPATH` 失败；没有 `FS_IOCTL_FILEPATH` 配置门。
3. **xhcc 的文档示例已经按 13.1.1 写**（`no-replace`），但 **默认行为/部分规范性描述仍按 13.2 的“原子覆盖 rename”假设**。
4. **冻结 13.1.1 时，必须强制 `XHCC_OUTPUT_POLICY=no-replace` 并使用版本化输出名**；否则默认 `atomic-replace` 在 FAT 上失败时可能丢旧文件。
5. 如果项目必须“覆盖已有输出且失败保留旧文件”，**13.1.1 做不到**，应改用 `releases/13.2` + littlefs（FAT 仍会回退）或修改 VFS。

---

## 2. 13.1.1 文件 API 逐项状态

xhcc 导入的 14 个文件相关 WASI API：

| WASI API | 13.1.1 状态 | 说明 |
|---|---|---|
| `fd_prestat_get` | 可用 | WAMR 内部 preopen；必须传 `--dir`/`--map-dir` |
| `fd_prestat_dir_name` | 可用 | 同上 |
| `path_open` | 可用 | 走 `openat` |
| `fd_read` | 可用 | 走 `readv`/`read` |
| `fd_write` | 可用 | 走 `writev`/`write` |
| `fd_seek` | 可用 | `lseek` |
| `fd_close` | 可用 | `close` |
| `fd_fdstat_get` | 可用 | `fstat` + `fcntl(F_GETFL)` |
| `fd_fdstat_set_flags` | **部分可用** | `F_SETFL` 只对 `O_NONBLOCK/O_APPEND` 有实际语义；`SYNC/DSYNC/RSYNC` 不落盘 |
| `fd_readdir` | 可用 | `fdopendir` + `readdir` + `telldir/seekdir`；FAT 的 `d_type` 可能是 `DT_UNKNOWN`，xhcc 不依赖 |
| `path_filestat_get` | 可用 | `fstatat` |
| `path_rename` | **API 可用，语义不满足原子替换** | 13.1.1 目标存在时先 `unlink` 再 rename |
| `path_unlink_file` | 可用 | `unlinkat(fd,path,0)` |
| `path_remove_directory` | 可用 | `unlinkat(..., AT_REMOVEDIR)` → `rmdir` |

对应的 13.1.1 实现：

```text
libs/libc/misc/lib_openat.c
libs/libc/misc/lib_fstatat.c
libs/libc/stdio/lib_renameat.c
libs/libc/unistd/lib_unlinkat.c
libs/libc/dirent/lib_fdopendir.c
libs/libc/dirent/lib_telldir.c
libs/libc/dirent/lib_seekdir.c
```

13.1.1 的 `F_GETPATH` 在 [fs_fcntl.c](../../nuttx/nuttx/fs/vfs/fs_fcntl.c) 中无条件编译，所以**不需要 `CONFIG_FS_IOCTL_FILEPATH`**，也找不到该符号。

---

## 3. 所有不符合 13.1.1 的问题

### 3.1 【阻断】默认 `atomic-replace` 在 13.1.1/FAT 上失败会丢旧文件

位置：[flash_fs_host.c:41](../../xhcc/src/platform/wasi/flash_fs_host.c#L41)

```c
const char *policy = getenv("XHCC_OUTPUT_POLICY");
if (policy && strcmp(policy, "atomic-replace")) {
    if (strcmp(policy, "no-replace")) { errno = EINVAL; return -1; }
    ...
}
...
return rename(temporary, path);
```

- `XHCC_OUTPUT_POLICY` 未设置时走 `atomic-replace`。
- 13.1.1 的 VFS 在目标存在时先删除目标：

  ```c
  oldinode->u.i_mops->unlink(oldinode, newrelpath);
  ...
  ret = oldinode->u.i_mops->rename(oldinode, oldrelpath, newrelpath);
  ```

  见 [fs_rename.c:489](../../nuttx/nuttx/fs/vfs/fs_rename.c#L489)、
  [fs_rename.c:502](../../nuttx/nuttx/fs/vfs/fs_rename.c#L502)。

- 如果 FAT `rename` 失败，旧文件已经被删，xhcc 再删除临时文件，**旧输出丢失**。

**影响**：默认配置下，覆盖已有输出不是 failure-safe。

**冻结要求**：13.1.1 上必须设置：

```sh
XHCC_OUTPUT_POLICY=no-replace
```

并使用新的输出文件名，不能复用已存在的 `.o`/镜像名。

### 3.2 【文档错误】`flash_fs.h` 无条件声称失败保留旧输出

位置：[flash_fs.h:32](../../xhcc/include/flash_fs.h#L32)

> Failure preserves an existing output

在 13.1.1 + FAT + 默认 `atomic-replace` 下不成立。只有 `no-replace` 或文件系统支持非破坏性原子覆盖时才成立。

### 3.3 【文档/注释误导】spool 的 “atomic rename”

位置：[flash_fs.h:47](../../xhcc/include/flash_fs.h#L47)

> Publication spools always share the output directory for atomic rename.

位置：[flash_fs_host.c:38](../../xhcc/src/platform/wasi/flash_fs_host.c#L38)

> Rename provides visibility atomicity on supporting filesystems; ... Never unlink the destination.

xhcc 自己不 unlink，但 13.1.1 的 VFS 会 unlink。注释容易被理解成“NuttX 也不会删目标”，与 13.1.1 实际行为不符。

### 3.4 【文档错误】streaming 文档无条件说 atomic publication

位置：[streaming-frontend-plan.md:16](streaming-frontend-plan.md#L16)

> ... atomic publication; cleanup.

位置：[streaming-frontend-plan.md:26](streaming-frontend-plan.md#L26)

> ... so successful publication can replace that output atomically.

在 13.1.1 + FAT 上不成立；只有文件系统本身支持覆盖式原子 rename 时成立。13.1.1 的 VFS 对已有目标会先删目标，因此即使是 littlefs，也不能按 13.1.1 的旧路径获得原子替换。

### 3.5 【测试缺口】没有模拟 13.1.1 的破坏性 rename

`tests/test_output_policy.py` 的用例：

```python
cases = [
    ('no-replace', True, True, 0, False),
    ('no-replace', False, False, 1, True),
    ('invalid', True, True, 0, False),
    ('', True, True, 0, False),
    ('atomic-replace', True, False, 1, True),
    (None, True, False, 1, True),
]
```

见 [test_output_policy.py:62](../../xhcc/tests/test_output_policy.py#L62)。

`atomic-replace` 和默认 `None` 只测了 `destructive=False`，没有测“目标存在 + rename 失败”。

`tests/test_atomic_output.py` 的注入：

```c
static int injected_rename(const char *a,const char *b) {
    if(mode==4){errno=EACCES;return -1;}
    return rename(a,b);
}
```

见 [test_atomic_output.py:33](../../xhcc/tests/test_atomic_output.py#L33)。

这里 `rename` 直接失败，**没有模拟 13.1.1 VFS 在失败前已经删掉目标**。所以测试会认为旧文件保留，但真实 13.1.1/FAT 上旧文件可能已经没了。

### 3.6 【文档标签】版本表写的是 `releases/13.1`

位置：[nuttx-wamr-files.md:7](nuttx-wamr-files.md#L7)

```text
| NuttX releases/13.1 | 4268617... |
```

commit 是对的，但冻结项目应写 `nuttx-13.1.1`，避免被误解成 13.1.0。

### 3.7 【版本专属说明】master-only 的 `FS_IOCTL_FILEPATH`

位置：[nuttx-wamr-files.md:25](nuttx-wamr-files.md#L25)

> 所审计的 NuttX master 还需要 `CONFIG_FS_IOCTL_FILEPATH=y` ... releases/13.1 没有同名配置门

这段本身是正确的，但它只适用于 **master/13.2**。如果把它当成 13.1.1 的配置要求，就是错的：

- 13.1.1 **没有** `CONFIG_FS_IOCTL_FILEPATH`；
- 13.1.1 的 `F_GETPATH` 无条件编译；
- 从 master/13.2 抄来的 defconfig 如果带 `CONFIG_FS_IOCTL_FILEPATH=y`，在 13.1.1 上应删除。

### 3.8 【限制】13.1.1 的 `lib_getfullpath` 忽略 `F_GETPATH` 失败

位置：[lib_getfullpath.c:88](../../nuttx/nuttx/libs/libc/misc/lib_getfullpath.c#L88)

```c
ret = fcntl(dirfd, F_GETPATH, fullpath);
if (ret >= 0)
    strlcat(fullpath, path, fulllen);
return 0;
```

13.1.1 不返回错误；如果文件系统不实现 `FIOC_FILEPATH`，后续 `openat/statat/renameat/unlinkat` 才会失败，诊断信息较隐晦。FAT 实现了 `FIOC_FILEPATH`，所以常规 FAT 路径可用；其他 FS 要单独确认。

### 3.9 【限制，不阻塞】`fd_fdstat_set_flags`

NuttX `F_SETFL` 只真正处理 `O_NONBLOCK`/`O_APPEND`；`SYNC/DSYNC/RSYNC` 只置标志，不保证落盘。xhcc 正常流程不依赖这些同步标志，因此不构成冻结阻塞。

### 3.10 【构建/运行时】WAMR 版本、栈和内存

**当前补充（以下原列表保留作历史预算）**：一般 general 构建默认 32 MiB 线性内存和 16 MiB arena；冻结推荐显式使用 `--runtime nuttx-13.1.1 --budget compact`，配置 4 MiB 线性内存、1 MiB arena。≥8 MiB 可用 RAM 只是 compact 的规划建议，该建议本身不保证所有板或应用都能运行；已完成的板端任务见[实板总表](board-validation-results.md)。宿主任务栈 65536 和 Wasm 栈分别计量。可选 global pool 默认关闭；真实符号为 `CONFIG_INTERPRETERS_WAMR_GLOBAL_HEAP_POOL_SIZE`，单位 KiB，启用后必须覆盖模块、线性内存和运行时开销并实测。

- `nuttx-apps` 的 `INTERPRETERS_WAMR_VERSION` 默认仍是 `WAMR-2.1.0`；Kconfig 说明 WASI 建议用 `main`。
- `INTERPRETERS_WAMR_STACKSIZE` 默认 `8192`，xhcc 建议至少 `65536`，并实测。
- xhcc 线性内存 4 MiB，加上模块/元数据/任务栈，整机建议至少 8 MiB 可用 RAM；此处为原审计时尚未实测的记录，后续用户实板采样见[实板总表](board-validation-results.md)。
- 如果启用 `CONFIG_INTERPRETERS_WAMR_GLOBAL_HEAP_POOL`，池大小需覆盖 4 MiB 线性内存 + 模块 + 元数据，建议 ≥8 MiB。

---

## 4. 13.1.1 与 13.2 的关键差异

| 项 | 13.1.1 | 13.2 tip / master |
|---|---|---|
| `FS_IOCTL_FILEPATH` | 不存在 | 存在，默认 `!DEFAULT_SMALL` |
| `F_GETPATH` | 无条件编译 | 由 `FS_IOCTL_FILEPATH` 控制 |
| `lib_getfullpath` 失败 | 忽略错误 | 返回 `-get_errno()` |
| `fs_rename` 目标存在 | 总是先 `unlink` 再 rename | 先尝试 rename，失败再 `unlink` |
| 覆盖失败时旧文件 | 默认可能丢失 | 取决于 FS；FAT 仍可能丢失 |
| littlefs 覆盖 | 13.1.1 VFS 仍先删 | 可能直接 rename 成功 |
| 冻结形式 | 有 tag | 无 tag，需 commit |

说明：13.2/master 的改进只解决“先尝试 rename”的问题；FAT 仍返回 `-EEXIST`，所以 FAT 上仍会回退到 unlink。真正要“覆盖 + 失败保留”，需要支持覆盖式原子 rename 的文件系统（littlefs 等）以及 13.2/master 的新 VFS。

---

## 5. 冻结 13.1.1 原清单（历史勾选快照）

本节记录原审计时的具体配置/归档条目；未勾选不表示当前 MPY 尚未实板成功。用户 2026-12-16 实板验收已通过，见[实板总表](board-validation-results.md)。为保留历史，不从成功构建反推每个配置值或故障注入项目均已归档。

### 5.1 必须做（MUST）

- [x] 提供 [配置片段](../runtime/nuttx-13.1.1/nuttx.config) 与 [运行模板](../runtime/nuttx-13.1.1/README.md)，逐项核对冻结 apps Kconfig 的符号名称。片段包含 CLASSIC=y、FAST/NONE=n、WASI、栈、FAT/LFN，且不包含不存在的 FILEPATH 配置。
- [x] WAMR 源码身份固定为 `8f86b37616f4fe52367b6b0ab05bc869ec403058`，不是浮动 main。
- [ ] 将片段合并至用户选定板的 `.config` 并核对最终值（原审计时没有 `.config`，此项保留当时归档状态）。
- [ ] 针对锁定 WAMR 源码验证所需 WASI 文件调用、实际编译及板端运行。

- [x] 固定 `nuttx` 到 `4268617f28ad0ed7e900a081ea1b33c9347458b3`。
- [x] 固定 `nuttx-apps` 到 `3c772ea35b9245972e18999828f7b533e6fc57cc`。
- [x] 不使用 `CONFIG_FS_IOCTL_FILEPATH`；冻结配置片段没有该符号。
      从 13.2/master 复制的 defconfig 要删掉这一行。
- [ ] 启用 WAMR WASI：

  ```text
  CONFIG_INTERPRETERS_WAMR=y
  CONFIG_INTERPRETERS_IWASM_TASK=y
  CONFIG_INTERPRETERS_WAMR_LIBC_WASI=y
  ```

- [ ] 在最终板级 `.config` 中启用已固定 WAMR 版本，不要用浮动 `main`：

  ```text
  CONFIG_INTERPRETERS_WAMR_VERSION="8f86b37616f4fe52367b6b0ab05bc869ec403058"
  ```

  至少记录实际下载/使用的 WAMR commit；如能预置 `wamr/` 源码，避免构建时漂移。

- [ ] 提高任务栈并实测：

  ```text
  CONFIG_INTERPRETERS_WAMR_STACKSIZE=65536
  ```

- [ ] 文件系统开启长文件名（FAT）：

  ```text
  CONFIG_FS_FAT=y
  CONFIG_FAT_LFN=y
  ```

  或使用 littlefs；但 13.1.1 上 littlefs 也不提供 VFS 层原子覆盖。

- [x] 冻结 runtime 构建强制 no-replace，运行模板也显式传入（原模板检查记录；当前板端构建成功见[实板总表](board-validation-results.md)）：

  ```sh
  --env=XHCC_OUTPUT_POLICY=no-replace
  ```

- [ ] 输出使用版本化名称，不复用已存在的输出路径：

  ```text
  add-build-001.o
  add-build-002.o
  ...
  ```

  或每次构建使用独立输出目录。

- [ ] 验证 `XHCC_TMPDIR` 可写、容量足够；确保 `--dir` 预打开覆盖源码/包/输出/临时目录。

- [x] 13.1.1 冻结构建以编译宏拒绝 `atomic-replace`，不依赖其失败保留语义；一般 host 构建的策略默认值不作为冻结入口。

### 5.2 应该做（SHOULD）

- [x] 修改 [flash_fs.h:32](../../xhcc/include/flash_fs.h#L32)、
      [flash_fs.h:47](../../xhcc/include/flash_fs.h#L47)、
      [flash_fs_host.c:38](../../xhcc/src/platform/wasi/flash_fs_host.c#L38) 的表述：
      明确“xhcc 不 unlink，但底层 NuttX VFS 可能 unlink；失败保留只在 `no-replace` 或已验证 FS 上成立”。
- [x] 修改 [streaming-frontend-plan.md:16](streaming-frontend-plan.md#L16)、
      [streaming-frontend-plan.md:26](streaming-frontend-plan.md#L26)：
      把“atomic publication”改成“仅在支持原子覆盖 rename 的文件系统上”。
- [x] 把 [nuttx-wamr-files.md:7](nuttx-wamr-files.md#L7) 的 `releases/13.1` 改为 `nuttx-13.1.1`。
- [x] 增加一个 13.1.1 破坏性测试（主代理记录 native + 实际 Wasmtime 共 48 个场景通过，不是板端证据）：
      `atomic-replace` + 目标存在 + 模拟“先删目标，再 rename 失败”，
      断言旧文件不会保留（或直接断言该组合被拒绝）。
- [x] 在部署脚本中默认注入 `XHCC_OUTPUT_POLICY=no-replace`，
      不要依赖用户手动设置。

### 5.3 可选（如果必须覆盖更新）

- [ ] 改用 `releases/13.2` tip：
      `4a602e7dcc2c0044ddcba065a3c6dc12833a0b5d`
      + `nuttx-apps` 13.2 `d2942b9524f38d2da2c7893c0f2b6fd2238544ce`。
- [ ] 设置 `CONFIG_FS_IOCTL_FILEPATH=y`。
- [ ] 优先使用 littlefs；FAT 仍可能回退到 unlink。
- [ ] 重新验证“覆盖失败保留旧文件”；不能只测成功路径。

---

## 6. 推荐启动命令

下例为 POSIX shell 续行写法；NSH 单行字面命令见 [模板 README](../runtime/nuttx-13.1.1/README.md)。不保证 NSH 能执行 POSIX env/launcher 脚本。每次改用新的独占目录 BUILD_ID。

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

要点：

- `--dir`/`--env` 在 wasm 文件之前；
- `XHCC_OUTPUT_POLICY=no-replace` 必须显式设置；
- 输出名不能已存在；
- `XHCC_TMPDIR` 必须可写；
- `XHCC_PACKAGE_ROOT` 必须是 guest 可见绝对路径。

---

## 7. 验收清单

**以下是逐部署场景的检查清单。用户已确认 MPY 实板校验、编译和内部链接成功；当前结果见[实板总表](board-validation-results.md)。原主机适配器故障测试与各板的故障注入范围分别记录。** no-replace 的存在性检查加 rename 不是并发原子操作，要求全程独占输出命名空间；xhcc 不主动 unlink 不能阻止底层 VFS 删除目标。原子性取决于 VFS 与文件系统共同支持，flush/close 以及 SYNC/DSYNC/RSYNC 标志不保证落盘。

1. `--list-tools` 成功，确认包扫描和预打开目录。
2. 编译小文件到新输出名成功。
3. 再次使用同一个输出名，在 `no-replace` 下应失败，旧文件保持不变。
4. 对临时文件写入、flush/close、rename 注入失败，确认：
   - 临时文件被清理；
   - 旧文件是否保留符合所选策略；
   - 13.1.1 + FAT 的 `atomic-replace` 不应被误判为“失败保留”。
5. 记录实际 WAMR 版本、NuttX commit、nuttx-apps commit、文件系统类型、栈和内存峰值。
6. 在目标板/模拟器上实际运行，不能只用 desktop Wasmtime 结果代替。

---

## 8. 最终建议

- **可以冻结 13.1.1**，前提是：
  - 接受“覆盖 rename 非原子”；
  - 强制 `XHCC_OUTPUT_POLICY=no-replace`；
  - 使用版本化输出名；
  - 不设置 `FS_IOCTL_FILEPATH`；
  - 补上 13.1.1 破坏性 rename 测试和文档修正。

- **如果必须覆盖更新且失败保留旧文件**：
  - 13.1.1 不够；
  - 需要 `releases/13.2`（或 master）+ littlefs 等支持覆盖式 rename 的 FS；
  - FAT 仍不能保证，必须实测并接受回退路径。

当前冻结实现已采用 `no-replace` + 版本化输出，相关文档与破坏性 rename 回归已修正。13.1.1 的 API 齐全，但覆盖 rename 的限制仍成立；成功的实板 MPY 构建不改变这项文件系统语义边界。
