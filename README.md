# XH Compiler Collection · 曦和编译器

[简体中文](README.zh-CN.md) · English

**Project direction**

> Modular, cross-OS Compiler Collection running on MCUs: multi-backend cross-builds to flashable firmware, drop-in gcc replacement for make/CC, RTOS-harness callable, backends added by copying a directory.

XH Compiler Collection (`xhcc`) runs as WASI Preview1 applications with external target packages, a bounded make/GCC-compatible interface and a shared ARM/RV32 standard-ELF linker. **MPY has completed board-side resource validation, C compilation and internal ELF/BIN linking.** The BK7258 (NuttX 13.1.1 / WAMR) multi-source demo workflow also succeeded. EC600U measurements use the 7 MiB version; older BK7258 8 MiB results are recorded separately in [board results and memory records](docs/board-validation-results.en.md). Copying a package directory extends a supported engine; an arbitrary new ISA can require engine development.

A detailed Chinese guide covers entry points, argument mapping, the frontend/IR/backend, external engine VM, packages and make dispatch: [architecture and runtime logic](docs/xhcc-architecture-and-runtime.zh-CN.md).

## Four applications

| Application | Contents and purpose |
| --- | --- |
| `xhcc.wasm` | Multi-target C compiler with bounded standard ARM/RV32 ELF linking and legacy compatibility interfaces |
| `xhccm.wasm` | Compiler/linker plus an in-process make subset; compiler recipes call the driver without a shell or subprocess |
| `xhlinker.wasm` | Independent standard ARM Thumb/RV32 ELF32 linker, without the C frontend, IR generation, code-generation backends or make |
| `xhccn.wasm` | Multi-target compiler with linking compiled out; rejects link requests |

The compiler applications share the frontend, IR and target-engine sources. All four are sibling commands deployed beside one `packages/` tree, with no per-backend child Wasm. The default general build declares **32 MiB initial/maximum Wasm linear memory** for ordinary host projects; compact preserves the original 4 MiB small configuration and large is an explicit 64 MiB option. See [application budget profiles](docs/general-project-budgets.md) for compiler buffers, make/link limits and C-project estimates. These ceilings are not actual use or total task RAM including the host runtime.

## 7 MiB on-board compilation profile (BK7258 / NuttX 13.1.1)

An explicit `xhccm` profile for on-board compilation uses **7 MiB of RAM as Wasm linear memory** (7,340,032 bytes, initial and maximum both 112 Wasm pages), retaining all integrated target architectures, the C frontend, internal make and linker. It is separate from the default 32 MiB general profile and must be selected explicitly:

```sh
python tools/build.py --runtime nuttx-13.1.1 --budget general --profile expanded --target all --arena-kib 3072 --asm-kib 768 --code-kib 128 --memory-mib 7 --linker-profile project --app xhccm
```

Output: `build/wasm/dev/nuttx-13.1.1/general/expanded/all/xhccm/xhccm.wasm`; the adjacent `build-config.json` records actual parameters. The compiler arena is 3 MiB, the ASM buffer 768 KiB, the code buffer 128 KiB and the Wasm C stack 128 KiB. Make has a 2 MiB requested-heap cap; the project linker permits up to 256 objects, 2048 sections, 32768 symbols and 4 MiB of requested heap. The arena, buffers, C stack and these heap allocations all reside in the same 7 MiB linear memory; their individual ceilings are not independent RAM reservations guaranteed to fit simultaneously.

Deploy this module with matching `packages/`, a writable temporary directory and project resources on SD. WAMR needs WASI and additional RAM for its interpreter stack, bytecode, WASI/filesystem state and NuttX tasks. **7 MiB is the compiler linear-memory budget, not total board RAM including the RTOS/WAMR.** The NuttX profile enforces no-replace: use an empty new output generation for anything requiring rebuilding, rather than `-B` over existing artifacts.

Within this budget, host execution completed the real 140-object MPY build and two 148-input internal links. Recovery tests completed 32 objects first, compiled only the remaining 108 and linked; full reuse performed zero compilations and repeated both final links. Board-side MPY resource validation, compilation and linking have now succeeded. See [board results and memory records](docs/board-validation-results.en.md) for EC600U 7 MiB measurements and separate older BK7258 8 MiB data.

## Build and quick start

Run commands from the repository root unless stated otherwise. The host build needs the WASI SDK, Binaryen and WABT; desktop execution uses Wasmtime. Configure tool locations for your machine rather than relying on the scripts' local Windows fallback paths.

The Python host path remains supported:

```sh
# Set WASI_SDK_PATH to your SDK directory.
# Set WASM_OPT and WASM_VALIDATE if those tools are not on PATH.
python tools/build.py --app all-apps --target all
python tools/xhcc.py --list-tools
python tools/xhcc.py arm-none-eabi-gcc -c examples/add.c -o build/add.o
python tools/xhcc.py armcc --cpu Cortex-M4 -S examples/add.c -o build/add.s
python tools/xhcc.py riscv32-unknown-elf-gcc -c examples/add.c -o build/add-rv.o
python tools/xhcc.py x86_64-linux-gnu-gcc -c examples/add.c -o build/add-x64.o
```

The [build script](tools/build.py) defaults to `--app all-apps --target all`. Individual selections are `xhcc`, `xhccm`, `xhccn` and `xhlinker`; `--app both` retains the older xhcc+xhccm selection. Production outputs are `build/wasm/<app>.wasm`. Python development outputs/maps are under `build/wasm/dev/all/`, with non-xhcc applications in their own app subdirectories. Target-specific development builds do not replace the production multi-target modules.

The root [Makefile](Makefile) defaults to all four applications: `make all`, or select `make xhcc`, `make xhccm`, `make xhccn`, `make xhlinker`. Override `PYTHON` and `WASI_SDK_PATH` as needed. The script accepts `--sdk`, `--wasm-opt`, `--wasm-validate` and corresponding `WASI_SDK_PATH`, `WASM_OPT`, `WASM_VALIDATE` environment settings.

A tested build path invokes no Python executable:

```sh
make -f Makefile.nopy all
```

[Makefile.nopy](Makefile.nopy) uses GNU make, the WASI SDK, Binaryen, WABT and POSIX shell tools directly. On Windows use MSYS2 GNU make/Bash and configure its tool paths; `DLL_DIR` optionally supplies SDK runtime DLLs. Outputs/maps are under `build/nopy/<app>/`, and validated modules are copied to `build/wasm/`. See [builds with and without Python](docs/no-python-build.md). This is a host build path, not xhcc self-hosting.

The Python [desktop adapter](tools/xhcc.py) discovers packages and runs the compiler; Python is not required by the Wasm commands themselves. Set `WASMTIME` or pass `--wasmtime` when needed. Direct execution also works:

```sh
wasmtime run --dir=. build/wasm/xhcc.wasm arm-none-eabi-gcc -c examples/add.c -o build/add.o --memory-report
```

## Using host GNU make and Python generators

An existing project can keep host GNU make and its Python generators while invoking the Wasm compiler/linker directly. From the project's build directory, save this configuration as `xhcc-host.mk` (adjust the relative repository path):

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

Load that fragment alongside the original Makefile and override command variables explicitly, including GNU make's built-in `CC=cc` default:

```sh
make -f xhcc-host.mk -f Makefile CC='$(XHCC_CC)' LD='$(XHCC_LD)' PYTHON=python3
```

This quoting assumes a POSIX shell (including MSYS2 Bash). `--dir=.` exposes the current project directory; mount additional source trees explicitly if needed. Host Python runs the original project's generators; no Python bridge is required between GNU make and the Wasm commands. The [Python adapter](tools/xhcc.py) remains an optional alternative. Set `XHCC_MODULE` to another built module when appropriate, for example `$(XHCC_ROOT)/build/wasm/dev/expanded/all/xhccn/xhccn.wasm` for an expanded-profile compile-only build. A project whose link recipe invokes the compiler driver can instead use `LD='$(XHCC_CC)'` with a linking-enabled module.

Compile C with `-c` into `.o` files before linking. The original project's flags and link recipe must fit the supported GCC/ELF subset; standalone `xhlinker` does not accept compiler-only flags. Archive/`-l` handling and full GNU linker scripts are not implemented. Replacing `CC`/`LD` does not guarantee that an arbitrary make project builds. The recorded MCU-only MicroPython configuration has completed host and board builds; other upstream configurations remain subject to language, ABI, runtime-library and memory limits.

## ARM/RV32 ELF linking and image output

Compile first, then link explicit objects. This minimal example sets `add` as the ELF entry to demonstrate linking; it is not a board startup program:

```sh
python tools/xhcc.py arm-none-eabi-gcc -c examples/add.c -o build/add.o
python tools/xhcc.py arm-none-eabi-gcc build/add.o --entry add --text-address 0x08004000 --data-address 0x20002000 -o build/add.elf
wasmtime run --dir=. build/wasm/xhlinker.wasm --entry add --text-address 0x08004000 --data-address 0x20002000 --oformat=binary build/add.o -o build/add.bin
```

`xhcc`, `xhccm` and `xhlinker` share one bounded linker core for little-endian ARM Thumb and RV32 ELF32 relocatable objects, producing executable ELF or flat binary. For RV32, select `riscv32-unknown-elf-gcc` in the compiler driver or `--target=riscv32` in `xhlinker`; the supported profile is RV32IM/ILP32 soft-float with ELF flags zero, without RVC. Its RELA handling includes PC-relative anchor pairs and validated RELAX markers without performing relaxation. `-T script.ld` accepts a checked MEMORY/SECTIONS subset with Flash/RAM layout, data VMA/LMA, BSS/COMMON and selected startup-symbol assignments. Flat output follows load addresses rather than filling the Flash-to-SRAM address gap. GNU ld comparisons cover two layouts and actual execution, local/weak/strong/COMMON symbols, relocations and image bytes.

Automatic `.c` compile-and-link, mixing `.c` and `.o`, archives/`-l`, x86/x86-64 or other unsupported-target standard linking and full GNU linker-script compatibility remain unsupported. Startup code, vector tables, data copy/BSS clearing and runtime libraries must be supplied by the project. Producing a binary does not establish that it boots on an arbitrary board. Legacy private ARKOBJ linking, IR/LTO and partial image-output paths remain separate interfaces under `--ark-compat`; they are not standard ELF or GCC LTO compatibility claims. RV32 objects preserve RX text, writable data, NOBITS BSS and section-specific RELA; mixed xhcc/Clang objects execute in two tested layouts. See the [linker contract](docs/elf-linker-first-stage.md), [RV32 relocations](docs/rv-elf-relocations.md), [RV32 object sections](docs/rv-elf-sections.md) and [progress and roadmap](docs/progress-and-roadmap.md).

File output uses temporary storage and the selected publication policy. General host builds support replacement after successful writes; the frozen NuttX 13.1.1 profile enforces no-replace and requires unused output generations. This does not promise fsync/crash durability; stdout is not atomic.

## SD deployment and make

Build all four applications, then deploy:

```sh
python tools/deploy_sd.py
python tests/test_sd.py
```

The [deployment script](tools/deploy_sd.py) defaults to `../sd/xhcc/`; `--sd <directory>` overrides it. It installs four sibling applications, shared packages, generated make examples including `memory.ld` and `Makefile.link`, and an `installation.json` manifest. Run these commands **from the deployed directory**, mapped to guest `/`:

```sh
wasmtime run --dir=.::/ --env XHCC_PACKAGE_ROOT=/packages xhccm.wasm make -C examples/make-demo all
wasmtime run --dir=.::/ --env XHCC_PACKAGE_ROOT=/packages xhccm.wasm make -C examples/make-demo -f Makefile.link all
wasmtime run --dir=.::/ --env XHCC_PACKAGE_ROOT=/packages xhlinker.wasm -T examples/make-demo/memory.ld --oformat=binary examples/make-demo/first.o examples/make-demo/second.o examples/make-demo/entry.o -o examples/make-demo/firmware.bin
```

Keep `XHCC_PACKAGE_ROOT` absolute in the guest when using make's `-C`. `xhccm make [TOOL] ...` supplies a default `CC`; command-line `CC=...` overrides ordinary assignments, while explicit `override` assignments take precedence. A compiler explicitly named in a recipe selects that tool. `LD=xhlinker` also dispatches in-process through the same shared linker CLI; ARM and RV32 two-source compile-to-object/link recipes have dedicated execution tests. Pass `--target=riscv32` for RV32 and keep the linker package root absolute after `-C`.

The make subset supports 24 text/control/diagnostic functions, variables and substitution references, `override`/`undefine`, includes, bounded conditionals, explicit/pattern/suffix rules, order-only dependencies, dependency files and incremental/forced builds. Automatic variables include `$?`, `$|` and `$+`; `$+` retains repeated normal prerequisites in GNU declaration order, with the recipe declaration first. Target and pattern variables inherit into prerequisites and restore on scope exit; patterns apply from less to more specific, then explicit-target values. Multiple explicit targets may share a recipe but build independently with their own mtime, `$@` and variables.

`-j1` is serial; other job counts fail. Grouped `&:`, multi-target variable declarations, multiple-pattern recipes, environment import/export, recursive make and shell scripts are unsupported. Supported compiler/linker recipes run in-process; literal file commands are bounded. `.DELETE_ON_ERROR:` explicitly enables removal of new/mtime-changed regular targets after non-ignored failures; unchanged files, directories and `.PRECIOUS` matches are preserved. This uses mtime snapshots, not content hashes. See the [exact make subset](docs/make-subset.md). Repository SD automation simulates desktop deployment; separate board evidence is described below.

## Targets and language scope

Machine-target `-c` emits standard ELF `ET_REL`; C output emits source for another compiler.

| Target | Current scope | Main boundary |
| --- | --- | --- |
| ARM (32-bit) | Cortex-M3/M4/M7/M33 Thumb-2; initial M0/M0+/M1 Thumb-1 local-scalar subset | No hard-float parameter ABI; Thumb-1 limits below; M23 unsupported |
| RISC-V (32-bit) | RV32IM, ILP32, software FP helpers | No RV64 or hardware FP ABI |
| x86 (32-bit) | ILP32, scalar SysV subset and xhcc aggregate wire | No complete GNU aggregate ABI guarantee |
| x86-64 (64-bit) | LP64, scalar SysV/SSE, tested varargs and opt-in limited aggregates | Not complete native SysV aggregate interoperability |
| C source output | IR translated to C text | Not a wasm32 output backend |

The initial Thumb-1 path uses low registers, byte-built constants, local scalar operations, short control flow and direct calls. Production `-S` has GNU Cortex-M0 assembler/CPU execution checks; `-c` emits Thumb-1 objects with ARMv6-M attributes. Signed/unsigned integer division and remainder lower to AEABI helper calls, tested with GNU Cortex-M0 assembly, an external ARMv6-M libgcc and CPU execution. Provide the helper runtime explicitly; built-in archive extraction is not supported. Raw SDIV/UDIV instructions remain invalid on M0; globals, strings, floating point and long branches outside this subset fail explicitly. This is not complete Thumb-1 support or a claim that every ARM architecture has an integrated firmware workflow. Thumb-2 retains base AAPCS and checked soft/softfp support.

The frontend derives from arkcc's C99 implementation with ARMCC extensions and a limited C11 keyword subset: `_Alignas`, `_Alignof`, `_Static_assert`, `_Generic`, `_Thread_local`, `_Atomic`. Native TLS is rejected and atomics have target/runtime limits. Basic/ARMCC asm depends on the target. GNU extended asm supports one 32-bit `=r` output, up to two `r/i` inputs and `memory/cc` clobbers. See [targets](docs/targets.md), [feature limits](docs/feature-parity.md) and [object documentation](object/README.md).

Tool aliases and GCC/armcc-style options provide bounded compatibility, not complete GNU GCC or commercial ARM compiler implementations. The modern driver supports preprocessing, assembly/object output, diagnostics, dependencies, bounded response files and sequential multi-source compilation. Unknown/unimplemented options fail; full GCC options and DWARF ELF output are not provided.

### Experimental x86-64 ABI plans

`-frecord-sysv-abi` records argument/result metadata; `-fuse-sysv-abi-plan` records and consumes verified plans. Both remain off by default. Supported named parameters/results include scalars, natural 1–8-byte integer/pointer structures, selected pure-FP structures (`float`, two floats, double), exact LP64 16-byte LL/LD/DL/DD pairs, and natural 8-byte `{int,float}` / `{float,int}`. Packed, bitfield, union, array, variadic aggregate and other uncertified shapes are rejected by use mode; other supported recorded plans remain inspection-only.

Tests cover Clang interoperability in both directions, register-bank exhaustion with whole-object stack rollback, exact-size boundary/canary checks, result buffers and private-IR save/reload through legacy LTO. Versioned source-type eligibility, ABI identity, rule fingerprints and retained function signatures are checked; equivalent plans may have different indices. Call-site actual types are not fully retained, so this is not a security guarantee for arbitrary IR. IR v2 persists plans; v1 reads with no plans. See the [ABI contract and execution evidence](docs/abi-plan-ir-v2.md).

## External backends, memory and self-hosting

[Packages](docs/package-protocol.md) register tool aliases, CPUs, ABI contracts, headers, options and rules. Existing engines consume external rules. A separate versioned external-program path lets third parties implement a new ISA's bounded integer subset without adding that ISA to the native registry: package programs own lowering, scalar ABI procedures, encoding and relocation events. The [program C frontend](docs/program-c-frontend.md) connects `-c` and syntax checks in the three compiler applications; [runtime examples](examples/third-party/engine-programs/README.md) exercise two independent ISAs and two CPUs each with unchanged host binaries. The dedicated linker also accepts a data-only [link-target descriptor and relocation rules](docs/generic-engine-link.md), with real C-to-ELF/binary execution covered by [the integration example](docs/external-link-example.md). This does not provide arbitrary C/ABI coverage; legacy native engines still contain C policies. See the [acceptance plan](docs/third-party-engine-v1-plan.md), [externalization status](docs/backend-externalization.md) and [backend-porting guide](docs/skills/port-backend/SKILL.md).

Non-shared wasm32 linear memory includes static data, the C stack, arena and libc heap. Default general builds use 32 MiB, compact 4 MiB and large 64 MiB. An explicit NuttX candidate uses 7 MiB linear memory and a 3 MiB arena; host tests completed the real 140-object MPY build, two 148-input internal links and receipt-based resumed builds within that limit. Runtime structures, bytecode, host stacks, WASI and filesystem buffers add to total task RAM, so 7 MiB linear memory is not a board total-memory measurement. See [resource measurement](docs/resource-budget.md).

There is currently **no wasm32 output backend and no completed Wasm self-hosting**. Host Clang builds these Wasm applications; frontend/sysroot/runtime and memory work remain. See the [Wasm backend and bootstrap plan](docs/wasm-bootstrap-plan.md).

The default XHCC file path now streams source/includes through a bounded preprocessor sink to a host/SD filesystem spool and a window-backed lexer. The four-application compatibility regression has passed with this path enabled; targeted tests also compile >1MiB main files/includes with executable ARM/RV32 tails and verify >1MiB preprocessing output. Writable temporary storage is required; token, macro and asm-span limits remain, and AST/IR memory still grows with program complexity. Large-TU support and internal make now support the recorded MCU-only MicroPython profile through full host builds, internal linking, receipt-based resumed builds and limited Reset/REPL simulation. Board evidence and host preparation boundaries are described below. Board-side MPY validation, compilation and linking have also succeeded. Work continues on RAM, resource access and recovery performance; these results do not cover arbitrary upstream configurations. See the [streaming frontend and original-Makefile acceptance plan](docs/streaming-frontend-plan.md).

## Board results and MPY preparation

NuttX 13.1.1 / WAMR on BK7258 has completed a multi-C-file demo through **resource validation → actual compilation → internal ELF/BIN linking → artifact verification**. Board-produced objects and firmware were exported and checked, covering cross-file calls, headers and const/data/BSS. ELF entry and load-image correspondence with the BIN were verified. This is actual MCU execution evidence beyond desktop SD simulation.

**MicroPython (MPY) has successfully completed resource validation, compilation and linking on a board, personally tested and confirmed by the maintainer.** EC600U completed the build through resumed runs over approximately 2–3 days in total; this is not a precisely timed uninterrupted run. Earlier SPI SD-read, filesystem and OS access failures remain historical events rather than the current project status.

Standard WAMR operation is broadly around 8–9 MiB, with exact version and accounting scope in the [board memory tables](docs/board-validation-results.en.md). The older BK7258 8 MiB classic snapshot used 9,740,240 B of PSRAM (about 9.29 MiB) and about 9.51 MiB of combined heap. A nonstandard adapted fast WAMR with SHA optimizations used approximately 11 MB, **also with the older 8 MiB version**. With the **7 MiB version**, the EC600U demo completion stage used 8.54 MiB; a separate `--help` USER-heap high-water mark was 8.77 MiB. These are different scenarios.

MPY requires host Python to generate necessary build files. The current workflow runs the original Python generators on the host and deploys the required prepared resources to SD. **XHCC performs the actual C compilation and linking** rather than substituting host reference objects; linker-only stage packages explicitly identify their objects as host-generated by XHCC. Embedding a MicroPython core for internal make to invoke on relatively simple Python build scripts is a future direction. No Python interpreter is currently embedded, and full CPython-script compatibility is not promised.

Recovery features include completed-object receipts and explicit resource-validation checkpoints. The resource gate still performs full SHA checks by default. Checkpoint reuse requires explicit frozen-package acknowledgement and relies on file metadata: same-size/same-mtime content changes can go undetected. Corrupt, mismatched or unfinished state falls back to revalidation, and directories are always checked again. See the [resource/checkpoint contract](docs/prepared-project-resources.md) and [make/receipt recovery](docs/make-subset.md).

## Verification and license

```sh
python tools/test.py
python tests/test_four_apps.py
python tests/test_sd.py
python tools/resource_report.py --self-test --json build/reports/resources.json --markdown build/reports/resources.md
```

Build before execution tests and deploy before SD tests. GNU ARM tools, Unicorn, pyelftools and suitable Clang/LLVM tools are needed for relevant checks. Unavailable reference checks can skip; skips do not prove interoperability. Reports describe measured artifact snapshots, not fixed size specifications.

Original contributions added by xhcc are licensed under the [MIT license](LICENSE), `Copyright (c) 2026 Taohan Wang <tianqi2021_001@163.com>`. The initial frontend, IR and ARM emitter derive from MIT-licensed arkcc; its original copyright and complete permission notice are preserved in [LICENSES/arkcc/LICENSE](LICENSES/arkcc/LICENSE) and must accompany distributions of that software or substantial portions of it. See [attribution and license scope](NOTICE.md) and the [license directory](LICENSES/README.md). Independent third-party backend packages may use their own licenses. Merely reading a package's data or rules does not by itself change the core's MIT license; obligations for a particular combination depend on code copying, actual linking and distribution relationships and the applicable licenses. Target extensions are independently implemented from public ISA/ABI/object specifications; external compilers serve as validation tools, without copying GPL compiler implementations into the project.
