# Explicit descriptor linking for external engines

`xhlinker` can link standard ELF32 little-endian objects for a machine that is
not registered in the compiler. The caller supplies a data-only link descriptor
and a relocation rules file. The linker reuses its existing bounded ELF reader,
section layout, MEMORY/SECTIONS script evaluator, local/global/weak/COMMON symbol
resolution, relocation VM and ET_EXEC or flat-binary output implementation.
It does not load a C frontend, compiler IR, engine program or code-generation VM.

```sh
xhlinker --link-target resources/link.target \
  --relocation-rules resources/relocation.rules \
  -e entry --text 0x10000 --data 0x20000 \
  caller.o callee.o -o image.elf
```

`--link-target` and an explicitly supplied `--target` are mutually exclusive.
Without `--link-target`, the default remains ARM and the existing `--target arm`
and `--target riscv32` policies remain unchanged. A new descriptor is not a new
compiler target alias or a package-registry entry. This interface is currently
provided by the dedicated `xhlinker` CLI; it does not imply that a compiler
application's native link dispatch consumes descriptor options.

A descriptor has one directive per line:

```text
XHLINKTARGET 1
name example32
machine 65330
flags 0x12340000
format ELF32LE
relocation_format RELA
func_align 4
entry_align 4
entry_bias 0
relocation_rules relocation.rules
relocation_count 1
relocation 201 example_abs 4
```

All directives except `relocation_rules` are required exactly once. Unknown and
duplicate directives are rejected. Names and rule names contain at most 31
bytes. The descriptor declares up to 32 distinct wire relocation types, each
with a rule name and an exact byte width of 1, 2, 4 or 8. Type zero has no
implicit meaning: it must be declared if it occurs. `relocation_count 0` is
valid and requires no rules file when no relocations occur.

The optional `relocation_rules` value is a safe relative path, resolved by the
CLI relative to the descriptor directory. It cannot contain parent traversal,
absolute paths, backslashes or a colon. An explicit `--relocation-rules PATH`
overrides this metadata and is used as the caller supplies it. Resolved paths
must fit the existing 511-byte relocation path limit. No architecture name is
inferred from a descriptor path, machine number or ABI flags.

Objects must match the declared `e_machine` and `e_flags` exactly and use ELF32,
little endian, ET_REL and RELA. Existing structural checks continue to reject
unsupported TLS, groups/COMDAT and dynamic-linking structures. Generic mode
does not apply ARM Thumb bits, ARM exception-index handling, RV32 relocation
pairing or relaxation semantics. Every defined FUNC address, including an ABS
function, must obey `func_align`. The selected entry must resolve to a defined
FUNC and additionally obey `entry_align`; `entry_bias` must be zero. Both
alignments are powers of two up to 65536. The output ET_EXEC header copies the
descriptor machine/flags and uses the resolved entry without an architecture
state bit.

Each declared rule must exist and its VM span must exactly match the declared
width, including declarations unused by an input. Each encountered wire type
must have a declaration, including relocations in ignored nonalloc sections.
Before applying a relocation the linker checks the full declared site span;
patching NOBITS is unsupported. The existing VM receives:

| Context | Value |
| --- | --- |
| `S` | Resolved symbol VMA; zero for an undefined weak symbol |
| `A` | Signed ELF32 RELA addend extended to a 64-bit two's-complement value |
| `P` | Destination section VMA plus relocation offset |
| `B` | Lowest mapped allocated input-section VMA |

The VM computes and validates the target-specific patch. The core neither
assumes ABS32 for unknown relocations nor interprets rule names as architecture
opcodes. For example, a target can define an absolute 32-bit relocation as:

```text
XHRELOC 1
rule example_abs 4
set r0 S
set r1 A
add r0 r0 r1
range r0 32 unsigned
write r0 0 4
end
```

An undefined strong reference fails. An undefined weak reference supplies zero;
a call rule that cannot accept a zero destination must express that assertion
in the external rule. The core cannot infer which unknown wire encodings are
calls. VM failures and undeclared relocations fail the link before output is
written. Existing files therefore remain intact on these failures. Output
publication continues through the existing filesystem write abstraction.

The existing default Flash and RAM bases remain `0x08000000` and `0x20000000`.
Pass `--text` and `--data` or a supported `-T` script for another layout. A
consumer must execute the actual linked addresses: load ELF PT_LOAD segments
using their declared VMAs and start at `e_entry`, rather than treating an
absolute relocated call address as a code-buffer offset. `--oformat binary`
uses the existing Flash LMA ordering; callers must retain its load-address
contract separately.

Aggregate core limits remain unchanged: at most 32 objects, 512 sections, 8192
symbols, 128 KiB of names and 512 KiB of requested core heap/output. The
`--memory-report` peak covers requested linker-core allocations, including
input buffers, metadata, script and output. It excludes allocator overhead,
stack, filesystem caches and the relocation VM's separately allocated parsed
rule table. The existing VM allows at most eight explicitly registered target
paths within a process; descriptor mode does not enlarge that table.

For C callers, initialize `XhElfLinkOptions`, set its `generic_target` to a
caller-owned `const XhLinkTarget`, and call `xh_elf_link_model_report`. Resolve
its `rule_path` before calling when mappings exist. The legacy
`xh_elf_link_report`, `xh_elf_link`, and ARM wrappers retain their native
behavior and ignore this appended option. The reader's independent
`xh_elf_open_model` validates the wire model; descriptor FUNC/entry alignment
is enforced in the shared linker after layout.

`tests/test_generic_elf_link.py` builds a standalone WASI harness from linker,
reader, descriptor, script and relocation sources. Its synthetic machine uses
non-native flags and a custom relocation number. It checks exact headers,
unaltered entry state, signed addends, symbol and alignment rules, script and
binary layouts, bounded failures, and preservation of existing output on
negative cases. It does not rebuild a compiler application.
