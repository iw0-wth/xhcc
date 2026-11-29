# External program compilation and linking

The example uses the existing scalar C frontend and two external program-v1
compiler packages. A separately supplied `XHLINKTARGET 1` descriptor supplies the
ELF machine, exact flags, alignment and relocation wire mappings. The dedicated
`xhlinker` uses the ordinary ELF layout, symbol resolution and executable writer;
external relocation rules supply the address calculation. The compiler program
VM is not needed to link objects.

The checked-in descriptors and rules are in
`examples/third-party/engine-programs/link_resources/`. Both ISAs emit ELF32LE
RELA objects, with wire relocation 1 mapped to `ABS32`, width 4. `simple32`
uses machine `0xff00`; `word32` uses `0xff01`. The ABS32 rule computes `S+A`,
checks that the result fits unsigned 32 bits, and writes four little-endian
bytes. Descriptor width and loaded rule span must agree before any patch.
These are experimental example architectures, not production CPU targets.

Build the four current all-target applications using the normal build process.
The integration test never rebuilds or replaces an application. Select that
build directory and run:

```powershell
$env:XH_PROGRAM_APP_DIR = 'build/wasm/dev/all'
python tests/test_program_link_cli.py
```

The test creates temporary package roots with package metadata, include
directories and program resources, using `pack_build.build_package`. For each
of `xhcc`, `xhccn`, and `xhccm`, it compiles ordinary C translation units:

```c
/* entry.c */
int increment(int);
int entry(void) { return increment(41); }
/* increment.c */
int increment(int x) { return x + 1; }
```

With the Wasmtime directory preopen set to the repository root, the dedicated
linker invocation is equivalent to:

```text
wasmtime run --dir=. xhlinker.wasm --link-target examples/third-party/engine-programs/link_resources/simple32.target --relocation-rules examples/third-party/engine-programs/link_resources/relocation.rules -e entry --text 0x10000 --data 0x20000 -o program.elf caller.o callee.o
```

Use `word32.target` for word32 objects. The descriptor can also name a safe
relative `relocation_rules` path; it resolves relative to the descriptor.
An explicit CLI rule path overrides it. Add `--oformat binary` to request the
Flash image instead of ELF, or `-T layout.ld` for the supported linker-script
subset. Entry is the ordinary C symbol `entry`; no Thumb tagging is applied.
`xhccn` retains its compile-only contract. These examples exercise linking with
`xhlinker`; they do not claim that compiler driver internal link routes accept
the external target options.

The independent test loader reads executable PT_LOAD bytes and absolute FUNC
symbols from the real ET_EXEC output. The consumer keeps PCs, CALL targets,
function bounds and branch calculations as virtual addresses. Its optional
`image_base` only translates memory accesses into the supplied image buffer;
it never edits the ROM or subtracts the base from encoded CALL operands.
The same program returns 42 at `0x10000` and `0x230000`, with different absolute
CALL bytes. A loop/conditional example also exercises branch PCs at those
addresses. The raw binary must equal the independently extracted Flash bytes.

Rejection checks cover machine/flags mismatch, REL instead of RELA, unmapped
wire types, unknown rules, descriptor/rule span mismatch, undefined strong
symbols, duplicate exports and a deliberately failing relocation range check.
Each failed link must preserve a pre-existing output sentinel and leave no new
temporary files. The schema defines width and mappings rather than an ISA
branch semantic: external rules must encode any extra nonzero, range or
alignment constraints required by their architecture. In particular, an
unresolved weak symbol's zero value alone cannot prove that a CALL is valid.

All four application SHA-256 hashes are recorded before and after the run and
must remain equal. This proves package installation and linking did not replace
the applications. Binary size, WASM imports, compile-command source filtering
and disabled-target profiles require the build owner's separate build audit;
hashes and imports alone do not prove source dependency boundaries.

The current all-target build passed all 8 integration test methods, including
all 12 compiler/ISA/CPU combinations, in 5.244 seconds. The linker artifact was
307,968 bytes. Its recorded link command contained only the relocation-rule
VM, ARM/RV relocation implementations, shared ELF reader/linker, script reader,
external target descriptor reader, linker CLI/main and host filesystem support;
no frontend, compiler IR adapter or compiler program VM objects were listed.
The no-Python GNU Make path was also built and its linker passed the same eight integration methods. Its SHA-256 differs from the Python-build artifact (link ordering differs); no byte-equivalence claim is made. Each binary remained unchanged within its own test run. The following hashes identify the Python-build run:

| Application | SHA-256 before and after |
| --- | --- |
| xhcc | `afa12a5e9fe8d51e76e11bd78bc94f87c2eec40eba5302ca4d35e3bf29d873f7` |
| xhccn | `1bb01a524bd5999e8da078222c2946de014b6d4788a22c685a73cf16b7909133` |
| xhccm | `fd9096f0582127d642f7ebce0fb133623e11c9d766bbc08d8ad0081f6e7b4ea8` |
| xhlinker | `9433daf6fe8d41d5a84ca20613e309e59acd54c969900049c4b2a076c3c43ee4` |
