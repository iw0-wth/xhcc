# External engine programs on one fixed host

This is a standalone SDK integration fixture. The main `xhcc` command does not
load these packages yet. The host accepts package path, CPU name, neutral input
fixture selection (`full`, `caller`, `callee`, `named-caller`, `named-callee`) and output ELF path from argv.
It reads wire bytes, calls the checked loader, obtains its descriptor and invokes
`xh_engine_compile`. The ordinary generic ELF writer produces real ELF32 RELA.

Run the complete native and WASI matrix from the repository root:

```text
python tests/test_engine_program_packages.py
```

The test builds each generic host exactly once. Its complete source list is:

- `examplehost.c`
- `src/engine/engine_host.c`
- `src/engine/neutral_ir.c`
- `src/engine/elf_object.c`
- `src/engine/program_load.c`
- `src/engine/program_vm.c`

`pack_build.py` constructs compiler procedures with the shared
`tools/engine_program_asm.py` label/procedure API. It does not implement another
wire assembler. CPU names, target instructions, width tables, prologues, calls,
returns, function-relative branch calculations and relocation choices belong to
these external programs. Function code queries all module symbols during the
callback and copies numeric facts and function-name bytes into private memory once.
IR v2 query epoch 2 queries 58/59 provide name lengths and checked bytes; the
program saves explicit lengths and copies up to 64 bytes per function to
`[8192,9216)`, separate from pass offsets and event scratch. Finalize has no IR
access: it emits saved name ranges or uses FORMAT for anonymous
`f_<symbol_id>` names, producing pointer-free descriptors. Wire encoding remains V1
and the host API is version 3. Each ABI
role is an actual called procedure with necessary emitted bytes; private counters
also require prologue/return coverage and call coverage for modules with calls.

The two policies are independent:

| Package | CPUs | Encoding | Full fixture text |
| --- | --- | --- | --- |
| simple32 | base, fast | byte instructions; CONST8/CONST5; byte local types; 4-byte function header | 93 / 78 bytes |
| word32 | a, b | 8-byte instructions with CPU-specific 32-bit opcode fields; 32-bit local types; 16-byte function header | 232 / 232 bytes |

Both implement the complete nine-op scalar neutral IR subset through two passes.
The first pass derives instruction and block offsets from CPU width rules. The
second emits instructions, records calls using module-index event symbol IDs,
and invokes ABI procedures. Target consumers remain external Python code.

For every CPU the independent consumer reads ELF sections, symbols and RELA,
links the caller and callee objects, and executes to 42. The full three-function
fixture also executes to 42. Named pairs use caller import ID 3 and callee
definition ID 77, emit the actual ELF name `increment`, and execute from `entry`
in both object orders. Their names come entirely from program IR queries. Swapping CPU decoders rejects the output.

`oracle.c` is compiled in a separate offline oracle command with the old native
Simple32 source. Its anonymous and named caller/callee ELF files must match the external-program
ELFs byte for byte on both CPUs; the original six anonymous ELF comparisons remain unchanged. Neither its source nor its native target encoder
is part of the generic host build.

The valid Simple32 variant changes base CONST from 8 to 12 bytes and uses a new
opcode. Five constants enlarge output by 20 bytes; the first conditional target
grows by 8 bytes through program-computed offsets. Execution still returns 42.
The fixed host hash is checked after every run. The host also limits generic
writer capacity with `xh_engine_program_object_capacity`, bounded by its output
array. A valid package with a 64-byte serialized-object budget fails at commit:
a new output remains absent and an existing sentinel file stays unchanged.
Invalid wire and every reached allocation failure return with zero live service bytes. The test prints commands,
host hashes before/after, package and variant hashes, and persists the evidence
under `build/package-evidence.json`.

The fixture validates compiler-program execution and independent object
consumption. It does not claim a general C frontend adapter, main CLI package
integration, arbitrary native ABI compatibility, or filesystem-level atomic
publication of the example host's final output file.
