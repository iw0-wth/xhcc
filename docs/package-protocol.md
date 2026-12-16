# xhcc configuration package protocol, version 3

The desktop host runs one shared `xhcc.wasm` containing the compiler frontend, built-in backends and the bounded engine-program interpreter. External packages contain target configuration, command dialect/options and headers; `engine=program-v1` additionally supplies a data program interpreted through the versioned engine contract. Packages do not provide executable backend Wasm modules. The host chooses an installed tool alias, passes its raw arguments to the shared compiler, and waits for that one process to exit.

Built-in backend code remains in the shared module. Selecting a configuration does not unload other compiled backends or prove that their code/tables consume no RAM. An engine program is a package resource loaded by the compiler, with its own checked descriptor and bounded runtime; it is not a launcher callback, staged worker, per-package Wasm module or external IR transport.

## Flat manifest

Each package is an immediate child directory of the package root and contains UTF-8 `package.ini`:

```ini
version=3
id=arm
tools=arm-none-eabi-gcc,armcc
target=arm
cpu=cortex-m3
abi=aapcs-soft
include=include
dialect=gcc
options=options.ini
```

The required fields are `version`, `id`, `tools`, `target`, `cpu`, `abi`, and `include`. Optional `dialect` is `gcc` or `armcc`; optional `options` names the package's option mapping file. Optional `engine` selects an engine understood by the shared compiler, `encoding` names its external encoding-rule file, `selection` names its external IR selection-rule file, and `templates` names a code-generation template file such as `arm.rules`, `x86.rules` or `c.rules`. For example, a RISC-V package can use `engine=rv32-rule-v1`, `encoding=encoding.rules` and `selection=selection.rules`. The compiler owns interpretation of engines, rules and option mappings. The Python host accepts the engine identifier without interpreting its contents and validates the rule files' package-relative paths; it does not parse encoding/selection rules, compiler option definitions or compiler argument positions.

## Engine program packages

A program package uses the same version 3 flat manifest and tool/options/header
mechanism, with these additional fields:

```ini
version=3
id=example-compiler
tools=example-gcc
target=example32
cpu=example32-base
abi=engine:1
include=include
engine=program-v1
program=data/compiler.xhep
requires=engine.program.v1,engine.ir.scalar32.v1
```

Both capabilities are mandatory for `program-v1`. `program` must name an existing
regular file relative to the package directory. Absolute paths, backslashes,
colons, empty path components and `.`/`..` components are rejected. This is the
same lexical resource-path boundary used by existing package resources; filesystem
permissions and symlink resolution remain the caller's responsibility. Discovery
checks existence and metadata, while the binary loader checks the full program
format, limits and contract versions before compilation.

`target` and `cpu` are opaque identifiers of 1–31 ASCII letters, digits, `_`, `-`
or `.`, excluding `.` and `..`. They do not select from the five built-in targets.
The manifest's CPU capacity is a bounded subset of the wire descriptor's capacity.
`abi` must be `engine:<decimal>` with a value in 0–4294967295. The loader/driver
must compare this numeric value with the loaded descriptor ABI ID, compare the
target identity and verify that the final CPU selection (including `-mcpu`)
belongs to the program's CPU list. A manifest string alone cannot certify an ABI.

A program package cannot combine `module`, `adapter`, `backend`, `entry`,
`encoding`, `selection`, `templates`, `object`, `relocations`, `cpus`,
`target_description` or `aggregate` resources with the program. Native target
policy comes from the checked program descriptor and runtime contract. Package
headers and option mappings remain allowed. The initial compiler route supports
C scalar32 object compilation with `-c`; other output modes require explicit
support from that route and must fail before publishing output when unsupported.

`xh_package_apply` clears previous program metadata on every call. On success,
`xh_package_program()` returns a package-owned `XhPackageProgram` containing the
joined path, target, default CPU, ABI text and parsed `uint32_t abi_id`; it returns
null for a built-in package or failed application. The program route sets the
options' target and CPU without initializing native target rule registries.
Callers must branch on this metadata before looking up a built-in backend.

## Capability requirements

Optional `requires` declares compiler capabilities, for example `requires=encoding.fields.v1,selection.scalar32.v2`. It is a comma-separated list of unique nonempty ASCII names matching `[a-z][a-z0-9]*(?:[._-][a-z0-9]+)*`; whitespace within the list, empty entries, duplicates and malformed names are rejected. Omitting the field preserves legacy behavior; an explicitly empty field is invalid. The host checks syntax only and accepts unknown syntactically valid capabilities. The shared compiler decides whether the selected package's requirements are supported and diagnoses unsupported requirements. This avoids binding package acceptance to the Python host's release or a host-maintained capability allowlist.

Current compiler capability names include `engine.program.v1`, `engine.ir.scalar32.v1`, `package.options.v1`, `encoding.fields.v1`, `selection.scalar32.v1`, `selection.scalar32.v2`, `object.elf32`, `object.elf64`, `codegen.templates.v1`, `object.descriptor.v1`, `relocation.vm.v1`, `cpu.descriptor.v1`, `target.descriptor.v1`, `semantic.selector.v1`, `abi.decision.v1`, the opt-in metadata capability `abi.plan-record.v1` and the certified native scalar-plan capability `abi.plan-scalar.v1` and the versioned narrow structure-plan capabilities `abi.plan-small-int-struct.v1`, `abi.plan-small-int-struct.v2`, `abi.plan-small-sse-struct.v1`, `abi.plan-int-pair.v1`, `abi.plan-mixed-pair.v1` and `abi.plan-small-mixed.v1`. Selection versions declare the corresponding rule VM contract, not universal IR/ABI support. A newer package can require a newer capability explicitly; a package without `requires` receives no new compatibility guarantee from omission. Requirements are capability contracts independent of product version numbers.

`semantic.selector.v1` declares the bounded shared semantic selector contract:
`XHSEMANTIC 1` and legacy `CSELECT 1` / `CSELECT1` headers, normalized
family/operation/width/sign/form matching, template references, and validated
pop/push effects. It does not mean arbitrary IR lowering or every family is
implemented by every backend. A package needs its selected backend's operand
and effect contract as well as the shared parser. Unknown semantic record
versions fail even when the package requires the supported v1 capability.

`abi.decision.v1` declares the finite, source-ordered first-match ABI decision
relation and its validated argument/return inputs and result fields. It does
not authorize changing a frontend-coupled wire representation independently,
and does not claim complete SysV aggregate interoperability. The production
C/ARM/RISC-V/x86 packages declare the capabilities their active records consume;
adding a requirement alone does not make an inactive library a production API.
The optional `aggregate=aggregate.rules` path supplies planning rules shared by
two separate x86_64-only opt-ins. `-frecord-sysv-abi` and its
`abi.plan-record.v1` capability record typed IR plan metadata only; recording
does not switch the machine calling ABI. The separate `-fuse-sysv-abi-plan`
option records and consumes certified scalar caller/callee plans. A package
that requires this native-use feature should declare `abi.plan-scalar.v1`;
that requirement must be accepted by the compiler's capability allowlist before
use. Neither a capability declaration nor a rule file enables either flag by
default. The host validates resource paths and capability-name syntax only.

Scalar use requires canonical plan version 2 with `SCALAR_VERIFIED`, the correct
ABI identity and a matching rule-file fingerprint. It covers the implemented
integer, float/double and pointer placements, including register/stack spills
and scalar variadic calls. Missing certification and stale fingerprints are
rejected. General aggregates remain record-only; the separately certified
structure subset below is the only current native aggregate-use extension.
Default compilation retains its existing lowering. The
[IR plan contract](abi-plan-ir-v2.md) records the codec, IR references and
validation. Native test results are bounded by the specific signatures checked;
they do not establish all SysV ABI cases, SD deployment refresh or NuttX
hardware support.

`abi.plan-small-int-struct.v1` retains the original naturally aligned 4/8-byte
integer/pointer structure contract. `abi.plan-small-int-struct.v2` extends that
contract to naturally aligned structures of every size from 1 through 8 bytes,
containing only supported integer/pointer fields. Packages that depend on the
1/2/3/5/6/7-byte extension require v2; v1 remains accepted for the original
subset and is not redefined to promise the new sizes. Canonical plan version 2
flag `SMALL_INTEGER_AGGREGATE_VERIFIED=2` comes from builder verification of the
original type graph; a single INTEGER placement fragment is not proof of
eligibility. Use still requires explicit `-fuse-sysv-abi-plan`. Packed,
floating-field, bitfield, union, array and variadic aggregate shapes remain
excluded. This does not add general <=16-byte or mixed INTEGER/SSE aggregate
support and does not change default lowering.

`IR_AUX_AGGREGATE_EXACT` marks an exact aggregate transfer length of 1..8 bytes.
Its serialized value and consumption are guarded: only the x86_64 plan-use path
may consume it; malformed lengths and cross-engine use are rejected. Consumers
must preserve exact byte counts instead of rounding an irregular structure to
an eight-byte read or write. Plan certification, the exact-transfer marker and
the capability version are separate checks, not substitutes for one another.

The actual root artifact of 906421 bytes passed all seven
[ABI plan codegen tests](../tests/test_abi_plan_codegen.py) with Clang enabled.
The suite includes the original 4/8-byte parameter/return, GPR-spill and pointer
fixtures plus irregular 1/2/3/5/6/7-byte structures, page-guard and canary checks
and GPR spills. Native mixed-toolchain routes include xhcc-built caller/callee,
Clang caller with xhcc callee, and xhcc caller with Clang callee. Packed,
bitfield, floating-field, union, array, oversized and variadic aggregate cases
remain negative coverage. These results validate this <=8-byte subset rather
than complete native SysV aggregate interoperability; they are separate from
deployment or hardware evidence.

The integrated native-use capability `abi.plan-small-sse-struct.v1` specifies only
three naturally aligned structures: F4 (one float, 4 bytes), FPair8 (two floats,
8 bytes) and D8 (one double, 8 bytes). Builder certification must check the
original source type and a single-SSE classification; neither byte width nor a
single placement fragment alone is sufficient. Flag value 4 certifies this
signature class. Legal canonical certification values are mutually exclusive
0, 1, 2, 4, 8, 16 and 32; combined or unknown values such as 3 are rejected. A signature
containing both an already certified integer structure and an eligible SSE
structure uses the highest class, flag 4, rather than bitwise flag combination.
This does not permit mixed integer/floating fields inside one structure.
Packed, bitfield, union, array, variadic aggregate and other SSE-word combinations
remain excluded. The option remains disabled by default, and packages depending
on this subset declare the capability explicitly.

The actual 906911-byte root artifact passed all eight ABI plan codegen tests
with Clang enabled and no skips. The new fixtures exercise F4/FPair8/D8
parameters and returns through all three xhcc/Clang routes, stack spills after
eight SSE registers, mixed GP/SSE signatures and canary checks. Expected results
include the spill result 51, GP-mix result 15 and returned floating values 2.5,
4.5/6.5 and 8.5. Existing scalars and certified integer structures remain usable
within such signatures. This establishes these specific pure-SSE shapes, not
all SSE aggregate combinations or mixed fields within a single structure; it
is not evidence of complete SysV aggregate, deployment or hardware support.

`abi.plan-int-pair.v1` adds only a naturally aligned 16-byte structure with
exactly two 64-bit `TYPE_LONG` fields at offsets 0 and 8. Builder certification
of the original source type and two INTEGER classifications produces flag 8.
This is the highest eligible signature class when combined with previously
supported components; flags remain exclusive values, not bit combinations.
Other 16-byte forms, including long-long-field variants and mixed INTEGER/SSE
fields, are not authorized by this capability. Use remains explicitly enabled
through `-fuse-sysv-abi-plan` on x86_64 only.

Arguments carry validated `BYVALUE_ADDRESS=0x80000` IR metadata with low-16-bit
size 16 and no FP-slot flag. It denotes an internal address to by-value source
bytes, not an ABI pointer argument. A pair uses two GP registers when available;
otherwise its entire 16 bytes go to the stack with register-allocation rollback,
allowing a later scalar to reuse the remaining GP register. Results use RAX/RDX.
Caller bit 36 requests only an internal result buffer: the native plan retains
`sret=0` and does not introduce a hidden RDI argument. Serialization and engine/
mode guards must reject malformed metadata or unsupported consumers rather than
reinterpret these internal representations as native ABI arguments.

The actual 910138-byte root artifact passed all nine ABI plan codegen tests
with Clang enabled. The Pair16 fixture passed all three toolchain routes,
including parameter/return handling, multiple simultaneously live result
buffers, nested calls, whole-argument stack rollback and canary checks. This
certifies the exact two-long subset, not all 16-byte structures, arbitrary
long-long/mixed-field forms or complete SysV aggregate interoperability.

`abi.plan-mixed-pair.v1` separately certifies exactly three naturally aligned
16-byte, offset-0/8 source structures: `{TYPE_LONG, TYPE_DOUBLE}` (LD),
`{TYPE_DOUBLE, TYPE_LONG}` (DL), and `{TYPE_DOUBLE, TYPE_DOUBLE}` (DD). Each
field is 64 bits. Builder type/classification proof produces signature class 16,
the certification class for this subset; it does not redefine the older two-long
flag-8 contract or authorize arbitrary mixed fields. Native result locations
use independent bank ordinals: INTEGER fragments select RAX then RDX, SSE
fragments select XMM0 then XMM1. Thus DL's INTEGER result uses RAX, not RDX
merely because it is the second object fragment. Parameter allocation must roll
back both banks when a complete argument cannot fit. The validated 16-byte
`BYVALUE_ADDRESS` protocol, internal result buffer and `sret=0` meaning remain
unchanged. Use is still explicit and disabled by default.

The 911959-byte production root passed all ten ABI plan codegen tests with
Clang enabled and no skips (6.966 seconds). The mixed-pair fixture validates
LD/DL/DD caller/callee routes, independent return-bank placement, both-bank
rollback, canaries and multiple live buffers. This is evidence for those three
source classes, not all 16-byte structures or full SysV aggregate support.

`abi.plan-small-mixed.v1` certifies only naturally aligned 8-byte structures
with two fields at offsets 0 and 4: `{INT32, FLOAT32}` (IF) or
`{FLOAT32, INT32}` (FI). The original source type must satisfy this exact layout
and classification must merge it into one INTEGER fragment. Flag 32 is the
highest verified signature level, not an OR of earlier flag values; matching
width or placement shape alone cannot authorize another layout. The structure
moves as raw bits through its GPR or stack location, not by numeric conversion
of the float field. Use remains explicit and disabled by default, and existing
out-of-scope packed/array/union/bitfield/variadic aggregate forms remain rejected.

The actual 911911-byte root artifact passed all eleven ABI plan codegen tests
with Clang enabled and no skips. IF/FI identity fixtures preserve the original
float bits for negative zero (`0x80000000`) and qNaN (`0x7fc12345`), and exercise
GPR fits/spills, canaries and multiple copies across all three toolchain routes;
the fixtures returned zero. These are exact two-field layout and bit-preservation
results, not proof of arbitrary small mixed structures or complete SysV ABI.

Plan consumption also validates the complete placement layout: duplicate
register allocation, overlapping stack extents, use of an sret-reserved register
and inconsistent final stack state are rejected. SSEUP register sharing is
permitted only with explicit class proof for the same argument; current
canonical plan records do not carry those classes, so repeated registers are
rejected rather than guessed to be legal SSEUP. Placement consistency checks
and the rule-file FNV fingerprint are not cryptographic signature security or
proof of arbitrary source-type correctness.

The actual 913259-byte production root passed all twelve ABI plan codegen tests
with Clang enabled (6.498 seconds). A positive persistence path reloads real LTO
IR, emits code assembled by Clang, links through LLVM and executes under Unicorn
with entry result 1. The stale-fingerprint negative case now requires the
specific stale-plan diagnostic and excludes missing-template or missing-file
errors as alternate causes. Reload establishes default rule registration while
preserving selected custom aliases, and restores pointer/long layout through
the shared target descriptor before IPO/code generation. A decode-only fixture
or an unrelated early failure cannot substitute for this positive execution.
This validation adds no capability and expands none of the ABI subsets above.

Before native function emission, the shared plan-equality check rebuilds the
expected named-signature plan from the function's persisted source types and
compares its parameter and result plan references separately. It compares plan
content rather than requiring identical table indices: equivalent plans stored
at different indices are accepted. A structurally valid plan belonging to a
different function signature is rejected even when its layout passes the
standalone validator. This is a function-boundary check; CALL actual-argument
types are not persisted for an equivalent reconstruction, so call-site plan
checking establishes layout consistency, not full source-type authentication.

The actual 914446-byte root passed all thirteen native codegen tests and both
IR tests. Original and equivalent-different-index LTO plans both re-emit and
execute with entry result 1. Replacing only the parameter reference or only the
result reference with a double-signature function's valid plan is rejected with
the exact source-signature-mismatch diagnostic. These checks add no schema or
capability and extend none of the supported ABI type subsets.

Standalone type-classification experiments remain separate;
`typeclass.v1` is currently unsupported in `requires`.

Capability major versions are independent of the v3 manifest format and the
compiler product version. New incompatible semantic/effect or ABI record
meanings require a new capability/schema version; unknown requirements fail
before preprocessing or output. Omitting `requires` only preserves legacy
acceptance and does not negotiate newer behavior. The Python host continues to
validate capability-name syntax only; the compiler owns support decisions.

The format is one `key=value` per line, with no sections, interpolation or nested data. Blank lines and whole-line `#`/`;` comments are ignored. Duplicate and unknown fields fail validation. `id` must match the containing directory. `tools` contains comma-separated unique aliases; empty aliases, whitespace, path separators, `:`, aliases starting with `-`, and duplicates across packages are rejected.

`include`, `options`, `encoding`, `selection`, `templates`, `object`, `relocations`, `cpus`, `target_description` and `aggregate` are POSIX paths relative to the package, confined to its directory after symlink resolution. Absolute/drive paths, backslashes, empty path segments and `.`/`..` segments are rejected. The host reads manifests and validates paths; the shared compiler reads configuration contents and headers as needed.

Optional `cpus=cpus.rules` names an external CPU table (`cpu.descriptor.v1`), allowing package-defined CPU configurations and custom aliases within an already supported ISA. Optional `target_description=target.rules` names a target layout descriptor (`target.descriptor.v1`). The compiler strictly validates the target layout and its compatibility with the selected engine. These descriptors cannot introduce arbitrary ISAs or incompatible data models merely by changing a name. The host validates only the package-relative paths; descriptor syntax, CPU features, layout and engine compatibility belong to the compiler.

Optional `object=object.rules` names an external target-object descriptor for the shared object writer (`object.descriptor.v1`). It describes ELF machine/class, target flags and attributes, and the mapping from compiler-internal relocation kinds to ELF relocations. The Python host only validates its package-relative path; the compiler validates and interprets the descriptor. This externalizes those target-object properties, not instruction encoding or a complete object-format implementation. Descriptor support does not establish that every backend encoding or algorithm is external.

Optional `relocations=relocation.rules` names package metadata for the shared `XHRELOC1` relocation-rule VM (`relocation.vm.v1`). The host validates only its relative path and the syntax of declared capability names; the compiler validates rule contents and VM support. The VM contract provides bounded, atomic patch operations for the implemented relocation rules. This metadata declaration does not establish that all target relocation formulas are implemented or externalized. Standard external ELF relocations remain for the GNU/LLVM toolchain to resolve; the host does not link them or interpret relocation expressions.

Code generation templates are shared across target families through the common template VM (`codegen.templates.v1`), rather than being restricted to the RISC-V rule engine. ARM, x86 and C-output packages can provide their corresponding template files. The shared compiler interprets the selected package's templates; the Python host does not parse template instructions or choose instruction patterns. External templates represent the extracted emission operations and do not establish that every target algorithm is external: remaining instruction-selection decisions, register allocation, ABI handling and other compiled algorithms still require support in the shared compiler.

A copied package can register new aliases without any Wasm file: change its directory/id and assign distinct `tools`. Configurations may select or customize supported compiler targets, CPUs, ABIs, dialects and options. Registering a new name alone does not implement a wholly new instruction set. The `rv32-rule-v1` engine uses external instruction encoding rules and a selection-rule VM for the supported scalar 32-bit RV32 `IR_BINARY` operations ADD, SUB, AND, OR, XOR and MUL, including their register selection. This covers that class of IR selection; it does not establish a complete externally defined ISA selector or general register allocator. Other IR operations, ABI handling, relocations and object support remain compiler capabilities. An ISA absent from those capabilities requires backend implementation changes and rebuilding the shared module as applicable. Configuration packages cannot inject arbitrary new executable compiler code.

## Host command and argument ownership

Host options appear only before the tool:

```text
python tools/xhcc.py --package-root packages --compiler build/wasm/xhcc.wasm --trace-load armcc -c source.c -o source.o
```

`--compiler` defaults to `build/wasm/xhcc.wasm`. `--wasmtime` selects the Wasmtime CLI. `--list-tools` (also `--list`) lists aliases, `--dry-run` prints an execution plan without starting a process, `--json` emits machine-readable plans, and `--trace-load` emits one JSON execution event to stderr for the selected shared module. A dry-run trace uses `event=plan` and `worker_count=0`; actual dispatch uses `event=execute` and `worker_count=1`. Trace records dispatch intent, not measured resident memory or guaranteed runtime instantiation success.

Everything after the tool is opaque package argv, including flags spelled like host options and a literal `--`. The runtime receives the shared module followed by `[TOOL, *original_arguments]`. The host does not recognize `-c`, `-o`, source file positions or command dialect semantics. It never injects a package-specific command-line option. The shared compiler independently discovers/reads package configuration and interprets the command.

The runtime preopens the current working directory and maps the host package root to `/xh-packages`. It receives WASI standard streams and these environment variables:

| Variable | Guest value |
| --- | --- |
| `XHCC_PACKAGE_ROOT` | `/xh-packages` |
| `XHCC_PACKAGE_DIR` | `/xh-packages/<selected id>` |

The host starts exactly one Wasmtime CLI process and propagates its exit status, stdout and stderr. It does not read, compile or launch per-package Wasm files. Missing shared compiler files fail clearly; listing installed aliases does not require a built compiler.

## Legacy manifests and compatibility limits

Version 1 manifests with the original fields remain accepted, including their optional historical `module` field. That field is inert metadata: the host never resolves, checks, opens or executes it. The selected tool always executes the installation's shared compiler. A legacy package still needs target configuration understood by that compiler.

Version 2 packages from the abandoned staged-module design are rejected with an explicit instruction to upgrade to version 3. The host does not silently run their adapters, backends or launcher. Version 3 contains no `module`, command protocol, stage or transport fields. Unknown future manifest versions are rejected. Compatibility is based on supported configuration schema and compiler target capabilities, not an xhcc product version string. Future incompatible schemas require an explicit version and implementation update.

## Embedded runtime contract

The Python program is a desktop reference host. A NuttX integration must supply WASI argv, environment, stdio and filesystem access required by the shared compiler, instantiate its selected shared module once, invoke the command entry, propagate failure and release the instance, linear memory, tables and runtime allocations after completion. Unsupported imports must fail with the module and import namespace/name rather than silent stubs. The desktop implementation delegates import diagnostics to Wasmtime and preserves its stderr and return status.

The requirements above define the integration contract. Physical-board MPY resource validation, C compilation and internal ELF/BIN linking were confirmed by the user on 2026-12-16; current acceptance and scenario-specific RAM records are in the [board results](board-validation-results.en.md). The common compiler contains the selected supported backend implementations, and budgeting must account for its exact artifact and external runtime.

## Verification

Run `python -m unittest discover -s tests -p test_host.py -v` from the xhcc directory. Tests verify one shared process, raw argv ownership, preopen/environment paths, copied configuration packages with no Wasm files, inert legacy module metadata, obsolete v2 rejection, aliases/schema/path checks, listing without a compiler and missing-compiler errors. When the version 3 shared compiler and Wasmtime CLI are available, a copied package is exercised through actual compilation to an ELF object.
