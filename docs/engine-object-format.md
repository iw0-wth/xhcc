# Generic engine object writer

The development API2 generic object writer consumes the source-neutral events in
`include/xh_engine.h`. Its public interface is `include/xh_engine_object.h`, and
its implementation is `src/engine/elf_object.c`. It produces a bounded ELF32
little-endian relocatable object from one module's transaction. It does not use
legacy compiler headers, builtin target IDs, ISA names, or the old object writer.

This is an object serialization interface. The generic writer is not yet wired
into the CLI or an external engine VM. An arbitrary experimental ELF machine
number does not imply support in the existing ARM or RISC-V link readers, or
provide instruction encoding, relocation application, execution, or a generic
linker.

## Creating a sink

```c
XhEngineObject *object = NULL;
XhEngineStatus status = xh_engine_object_open(
    &format, &services, output, capacity, &object);
if (status == XH_ENGINE_OK) {
    XhEngineSink sink = xh_engine_object_sink(object);
    /* Pass sink to the engine host, or use its transaction callbacks directly. */
    /* After successful commit: xh_engine_object_size(object) bytes are valid. */
    xh_engine_object_close(object);
}
```

The caller supplies the output byte buffer and its capacity. The buffer remains
caller-owned and must remain valid until close. `services.alloc` and
`services.free` are mandatory; `services.diag` is optional. The writer copies the
format descriptor and relocation table at open. It copies the services callbacks
and user pointer; the caller must keep their underlying state valid. All pointers
passed as event data must be readable for their declared lengths. Names must be
NUL-terminated within the public name bound. As with the rest of the C API, the
writer cannot safely probe arbitrary invalid host pointers.

Open supports only `XH_ENGINE_FORMAT_ELF32_RELA`, class 32, little endian, and a
nonzero machine number. RAW and other formats return `XH_ENGINE_UNSUPPORTED`.
Invalid descriptors return a non-success status. Failed open leaves the output
object pointer NULL. Close accepts NULL and releases only private allocations;
it does not release the caller's output.

## Transactions and publication

`begin` resets private staging and the sticky error state. Each `emit` copies its
name or bytes immediately. Nothing is published during either operation. Byte
ranges may overlap; the last emission wins, and unwritten PROGBITS bytes are
zero. The writer independently checks event IDs, enum values, section ranges,
relocation widths, counts, and aggregate byte limits, including when callers
invoke the sink without the engine host's guard.

An invalid emission makes the transaction sticky-failed. Subsequent emission or
commit fails until abort or a new begin. Emit and commit outside an active
transaction also fail. Abort discards staged work and is infallible. A successful
commit ends the active transaction.

Commit validates all symbol references, calculates the complete bounded layout,
checks caller capacity, and allocates a private output image. It fills this image
before copying it to the caller buffer and updating the published length. Failed
commit, allocation failure, abort, and a subsequent begin preserve both the
previous successful output bytes and its length. The size getter returns zero
before the first successful commit and the last successful length thereafter.
Callbacks are synchronous; the caller must serialize access to an object.

## ELF32 schema

The file is ELFCLASS32, ELFDATA2LSB, EV_CURRENT, ET_REL, with a 52-byte ELF header
and 40-byte section headers. There are no program headers. `e_machine` and
`e_flags` come directly from the format descriptor. A nonzero experimental
machine, such as the test fixture's `0xff00`, is valid for this serializer without
an ISA-name branch.

Section slots are allocated in this order:

| Slot | Content |
| --- | --- |
| 0 | Null section |
| 1 | `.shstrtab` |
| 2 | `.strtab` |
| 3 | `.symtab` |
| 4 onward | Declared sections in event order |
| Remaining slots | One `.rela` plus target section name for each section with relocations |

Engine section IDs are opaque nonzero integers. The writer maps each ID to its
assigned ELF section index; it never treats an event ID as an output index.
Section type PROGBITS maps to SHT_PROGBITS (1), and NOBITS maps to SHT_NOBITS (8).
Public section flags ALLOC=1, WRITE=2, EXEC=4 map explicitly to ELF flags
SHF_ALLOC=2, SHF_WRITE=1, SHF_EXECINSTR=4. Any supported combination is allowed.
Section alignment must be a nonzero power of two at most 65536. Ordinary section
`sh_entsize` is zero.

NOBITS retains its declared memory extent in `sh_size` but has no file payload.
Its file offset is aligned; layout padding may still consume file space. BYTES
and relocation events targeting NOBITS are rejected.

Explicit section names must be unique. They must not equal `.shstrtab`, `.strtab`
or `.symtab`, or collide with a generated relocation section name. These are
writer-specific restrictions beyond the general host event contract. Symbol
names may repeat; their IDs must be unique.

## Symbols and relocations

The symbol table begins with the null symbol. Local symbols follow in their
original relative event order, then all global and weak symbols in their
original relative event order. `sh_info` points to the first nonlocal symbol.
The writer maintains an event symbol ID to ELF symbol index map and uses it in
relocation `r_info` entries.

Symbol binding supports LOCAL, GLOBAL, and WEAK. Symbol type supports NOTYPE,
OBJECT, and FUNC. DEFAULT and HIDDEN visibility are explicit event fields; HIDDEN
maps to ELF STV_HIDDEN (2). Defined symbols use their mapped section index,
offset, and size. Section ID zero produces SHN_UNDEF and requires offset and size
zero and a nonlocal binding. Undefined weak symbols are supported.

Each relocation kind is an opaque nonzero event ID declared by the format. Its
mapping supplies an ELF object relocation type and a width. Kind IDs must be
unique; widths must be 1, 2, 4, or 8 bytes, and ELF32 relocation types must fit
8 bits. An event width must exactly match its declared kind width, and the whole
relocation field must fit in its PROGBITS section. Width 8 is accepted when the
section range permits it; this does not change the ELF32 class or the API's
32-bit model. A relocation can refer forward to a symbol, but that symbol must
exist before commit.

Relocations are grouped by target section, retaining their relative event order
within each group. Every relocation section has SHT_RELA, alignment 4,
`sh_entsize=12`, `sh_link` pointing to `.symtab`, and `sh_info` pointing to its
target section. Each entry stores `r_offset`, `(symbol_index << 8) | object_type`,
and the explicit signed 32-bit addend as little-endian bits. The writer preserves
the engine's emitted placeholder bytes; it performs no target patching or
relocation application.

## Bounds and allocation

The public limits are 32 sections, 128 symbols, 256 relocations, and 64KiB of
aggregate declared section extents, including NOBITS. Aggregate BYTES event
lengths have a separate 64KiB bound, including repeated or overlapping writes.
The serialized file, including metadata and alignment padding, is capped at
`XH_ENGINE_OBJECT_MAX_OUTPUT`, currently 128KiB, and must also fit the caller's
capacity. Consequently a valid sequence with large section alignments can fail
commit because its serialized layout exceeds the output bound. A full 64KiB
PROGBITS section plus ordinary ELF metadata can succeed.

The context and its bounded metadata workspaces are one services allocation.
Commit allocates an image of the actual calculated output length and frees it
after publication. Close frees the context. Free receives the same size and
alignment as the matching allocation.

The native fixture measured a 102880-byte context and 205760-byte peak services
live storage; WASI measured 102840 and 205680 bytes respectively. The peak in
this fixture occurs while two contexts are open concurrently. These values
exclude caller-owned output buffers and are not a total MCU application memory
budget. A large transaction adds its actual image allocation while committing;
its theoretical output bound is 128KiB per image.

## Verification

Run the dedicated fixture from the repository root:

```sh
python tests/test_engine_object.py
```

The test compiles the independent writer with both native and WASI compilers,
runs both fixtures, requires identical object bytes, and inspects the results
with pyelftools and GNU readelf. It exercises an experimental machine number,
custom kind 1 mapped to ELF type 7, two function symbols and text bytes, data,
NOBITS, local/global/weak symbols, visibility, per-section RELA, and signed
addends. It checks sticky malformed-event rejection, allocation failures,
allocation/free size and alignment pairing, capacity failure, preservation of
previous output, count and byte limits, alignment overflow of the output budget,
and copied format/table lifetime semantics.

Both native and WASI executions and both independent ELF readers have passed.
This fixture verifies serialization and transaction behavior; linker integration
and execution require their own format-compatible reader and relocation tests.
