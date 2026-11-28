# Engine program wire V1 and bounded VM instruction contract

Status: **implemented bounded runtime and standalone generic-host integration**. Loader, VM, assembler and external dual-ISA packages are implemented and tested; the main compiler package/CLI now integrates a bounded C integer subset for object compilation; new-ISA production linking and full C/ABI coverage remain unsupported. The implementation uses development engine API 3, adding a pre-transaction resource preflight hook. The earlier proposed API 2 header value was explicitly revised to 3 before executable package acceptance; API 2 packages are rejected. This is a versioned subset contract, not a claim of arbitrary ISA/ABI or complete compiler-host capability.

Read with [the original exploration](../build/engine-bytecode-plan.md), [engine API](../include/xh_engine.h), [neutral IR API](../include/xh_engine_ir.h), and [Simple32 oracle](../examples/third-party/simple32-engine/simple32_engine.c). Where the exploration differs (CPU count, binding spelling, instruction numbers, section layout), this document defines the proposed V1 encoding.

## Scope and separation

One fixed native/Wasm host interprets immutable external engine programs. A package contains target rules, code generation, function prologues, scalar ABI lowering, CPU alternatives, names and output-format metadata. Host VM code supplies checked neutral-IR facts and generic memory/output operations. It must not switch on target ISA names, CPU names, target opcode names or target relocation semantics. No external Wasm/native module, native escape, function-pointer payload, filesystem, process, IPC, network, clock, syscall or import-by-address operation exists.

Two formats remain independent:

* The compiler's validated ISA-neutral function IR is **input source data**. The current API exposes immutable C arrays, version 2 scalar stack IR with optional function names; any serialized input transport must decode and validate that IR separately. This wire is not a serialization of those C structs, nor of `XHIRCOREv1`.
* Engine-program bytecode is **the compiler program executed by the VM**, with its own version, instruction set, procedure directory and budgets. Its instructions query neutral IR and construct target output. Target instructions produced by that program are a third representation and are never executed by this host VM.

Engine API version, neutral IR version, engine wire version, readonly query epoch and object format kind are separate fields. A valid wire program is not a claim of general C ABI, aggregate, pointer, floating-point or indirect-call support.

## Integer, span and name rules

Every scalar field specified below is `u32` little endian unless stated otherwise. A word is exactly 4 bytes. `NONE = 0xffffffff`. No wire record uses C `sizeof`, host padding, native endian, C pointers or host addresses. Decode bytewise into owned metadata. Signed32 means the mathematical value `bits < 0x80000000 ? bits : bits - 4294967296`; signed arithmetic must not invoke C overflow.

Validate a span `(off,len)` against `size` with `off <= size && len <= size-off`, after validating counts against ceilings; never validate with wrapping `off+len`. Multiplication uses division checks or widened arithmetic. These rules also cover register offsets, descriptors, string references, instruction indices, buffer sizes, memory accesses and allocation accounting. An empty span has offset zero. Positive top-level spans have 4-byte aligned offsets. Padding is zero and only the minimum needed to align the next span; trailing padding is absent. Exact package length must equal the header length. Header and nonempty spans do not overlap; their ordered union plus mandatory padding covers the entire package. Payload order is the order in the header below.

A string reference is `{offset,length}` into STRINGS, excluding terminator. Names are 1..64 bytes, shortest-form valid UTF-8 without NUL; ASCII names are valid UTF-8. No Unicode normalization, case folding or locale comparison occurs. CPU and engine identity use exact bytes and length, matching the host's bounded byte comparison after copying a final NUL. Reject malformed UTF-8, surrogate/non-scalar encodings and embedded NUL. The SDK itself permits opaque bounded bytes; the wire deliberately uses the stricter UTF-8 subset. STRINGS <=4096 bytes; every byte belongs to at least one validated referenced name, overlapping references are allowed. Event names use the same validation after reading their private/RO slice.

## Package header: exactly 256 bytes

Magic bytes are `XHEP` (`0x50454858`). Header consists of exactly 64 words. All unspecified/reserved values must be zero.

| Word / byte offset | Field | Required V1 value or meaning |
|---|---|---|
| 0 / 0 | magic | `0x50454858` |
| 1 / 4 | wire_version | 1 |
| 2 / 8 | header_bytes | 256 |
| 3 / 12 | package_bytes | exact supplied input length, <=262144 |
| 4 / 16 | engine_api | 3 |
| 5 / 20 | neutral_ir_version | 2 |
| 6 / 24 | query_epoch | 2 |
| 7 / 28 | flags | 0 |
| 8 / 32 | instruction_bytes | 16 |
| 9 / 36 | instruction_count | 1..4096; CODE length = count * 16 |
| 10 / 40 | procedure_count | 1..64 |
| 11 / 44 | cpu_count | 1..8 |
| 12 / 48 | relocation_count | 0..32 |
| 13 / 52 | abi_count | exactly 3 |
| 14 / 56 | open_entry | procedure-start instruction index |
| 15 / 60 | function_entry | procedure-start instruction index |
| 16 / 64 | finalize_entry | procedure-start instruction index |
| 17 / 68 | probe_entry | NONE; host performs static preflight |
| 18 / 72 | close_entry | NONE; fixed host cleanup |
| 19 / 76 | integrity_kind | 0, no embedded digest in V1 |
| 20..21 / 80 | MANIFEST offset,length | exactly 96 bytes |
| 22..23 / 88 | LIMITS offset,length | exactly 128 bytes |
| 24..25 / 96 | CPUS offset,length | cpu_count * 48 |
| 26..27 / 104 | RELOCS offset,length | relocation_count * 12 |
| 28..29 / 112 | STRINGS offset,length | 1..4096 bytes |
| 30..31 / 120 | PROCEDURES offset,length | procedure_count * 8 |
| 32..33 / 128 | ABI offset,length | exactly 24 bytes |
| 34..35 / 136 | CODE offset,length | instruction_count * 16 |
| 36..37 / 144 | RODATA offset,length | 0..65536 bytes |
| 38..63 / 152 | reserved | all zero |

There is no open-ended section directory, optional required chunk, appended executable image or JSON execution channel. Unknown version/flag/opcode/property/suboperation is rejected. A detached package checksum or SHA-256 may be used for reproducibility or corruption detection by the transport; it is not cryptographic trust, sandbox authorization or a replacement for validation. Loader input is untrusted even when a hash matches.

### MANIFEST: exactly 24 words / 96 bytes

| Words | Fields in order |
|---|---|
| 0..2 | engine_id (nonzero), engine_name_offset, engine_name_length |
| 3..8 | target_model: byte_bits=8, pointer_bytes=4, scalar_bits=32, word_bytes=4, little_endian=1, stack_alignment |
| 9..13 | neutral_opcode_mask, neutral_binary_mask, neutral_type_mask, capability_flags, output_profiles |
| 14..19 | format_kind, object_class=32, endian=1, machine, format_flags, abi_id |
| 20..21 | required_vm_ops_low, required_vm_ops_high |
| 22..23 | required_effects, reserved=0 |

Stack alignment is a nonzero power of two <=65536. `machine` is nonzero and <=65535; decoded into SDK uint16_t only after checking. `abi_id` is nonzero opaque package metadata, not a host ABI selector. Capability flags use SDK IMPORT=1, EXPORT=2, ENTRY=4, no other bits. Output profiles is exactly `1 << 1` (OBJECT). Type mask uses VOID=0/I32=1/U32=2 bit positions; bits above 2 reject. Opcode mask may contain bits 1..9; binary mask bits 1..5. Required VM mask uses bit `(op-1)` for op numbers below; high word is zero V1. Every used instruction must have its bit declared; unused declared known operations are legal. Effects bits: PRIVATE=1, BUFFER=2, LABEL_FIXUP=4, EVENT=8; unknown bits reject and every effectful instruction must be covered. STORE/MEM/FORMAT require PRIVATE; BUF requires PRIVATE|BUFFER; LABEL requires BUFFER|LABEL_FIXUP; FIXUP requires PRIVATE|BUFFER|LABEL_FIXUP; EVENT requires PRIVATE|BUFFER|EVENT. Readonly LOAD/IRGET/CONFIGGET/COUNTER need no effect bit. These are conservative static requirements: BUF still requires PRIVATE for an RO-only copy and EVENT still requires PRIVATE for an RO-only name.

Formats: RAW=0 or ELF32_RELA=1, matching API2. `format_flags` is opaque u32 output metadata, never executable behavior. RELOCS records are `{kind_id,object_type,width}`: nonzero unique kind_id, width in 1/2/4/8; ELF32_RELA object_type <=255. Mapping numbers is generic serialization, not applying target relocations. All events must use a declared kind with matching width. ELF machine/flags/reloc values are package data. The generic writer owns object-file structural validation and bounded serialization; the VM never links external symbols.

### CPUS, PROCEDURES and ABI

Each CPU record is 12 words / 48 bytes: `{name_offset,name_length, byte_bits,pointer_bytes,scalar_bits,word_bytes,little_endian,stack_alignment, features,ro_offset,ro_length,reserved}`. Reserved=0. Model equals MANIFEST model in all six fields, as required by API2. Names are unique; features are opaque u32 package data. CPU RO span lies within RODATA (byte alignment allowed; zero span uses zero offset). Runtime model/CPU/profile selection completes before sink.begin. CPU features select ordinary program paths; host cannot assign semantics to a feature bit.

PROCEDURES rows `{start,count}` use instruction indices. Rows are sorted, positive counts, disjoint, cover CODE instructions exactly once without gaps, and start at 0. Code is a stream only; procedure records are outside CODE. ABI rows `{role,entry}` are sorted roles PROLOGUE=1, CALL_LOWERING=2, RETURN_LOWERING=3, exactly once each. Each entry is a declared procedure start. Package function code explicitly CALLs these procedures; host does not invoke ABI routines or lower target calls. Trace acceptance must establish they are exercised; merely declaring roles is insufficient.

### LIMITS: exactly 32 words / 128 bytes

Each word is an explicit maximum; zero is permitted only for labels/fixups/relocations when those facilities are unused. Usage is conservatively determined by instruction presence, including unreachable code: LABEL requires a positive label cap, FIXUP APPEND requires positive label/fixup caps, and EVENT RELOC requires a positive relocation cap. FIXUP RESOLVE remains valid with zero labels/fixups. There are no implicit default sentinels in wire. Actual invocation output limits are min(package, caller, hard ceiling) for the four output fields available in XhEngineConfig (sections, symbols, relocations, bytes). Values above a hard ceiling reject at load; caller reductions can fail invocation preflight. Other execution budgets, including fuel, currently come from the package and hard ceilings: this API does not expose per-invocation caller reductions for them. CPU/procedure counts remain in header. Entries are in this exact order:

| Word | Maximum / hard ceiling |
|---|---|
| 0 | private_bytes / 65536 |
| 1 | buffer_count / 32 |
| 2 | aggregate_buffer_capacity / 65536 |
| 3 | labels / 1024 |
| 4 | fixups / 1024 |
| 5 | sections / 32 |
| 6 | symbols / 128 |
| 7 | relocations / 256 |
| 8 | section_extent_sum / 65536 |
| 9 | BYTES_payload_sum / 65536 |
| 10 | event_attempts / 1024 |
| 11 | lifetime_fuel / 1048576 |
| 12 | call_depth / 16 (root included) |
| 13 | module_functions / 16 |
| 14 | params_per_function / 8 |
| 15 | locals_per_function / 32 |
| 16 | instructions_per_function / 256 |
| 17 | blocks_per_function / 32 |
| 18 | module_instruction_sum / 4096 |
| 19 | module_block_sum / 512 |
| 20 | module_local_sum / 512 |
| 21 | decoded_metadata_bytes / 131072 |
| 22 | interpreter_total_heap_bytes / 524288 |
| 23 | object_file_bytes / 131072 |
| 24..31 | reserved=0 |

All allocations, tables, alignment padding and immutable owned storage count in a single ledger. Metadata limit includes copied wire/RO/code if retained, decoded structures and copied terminated names; an implementation must choose compact representation or reject a package that exceeds this actual allocated-byte limit. Total heap includes metadata plus context, frames, private memory, buffers, labels and fixups; writer storage counts if owned by the interpreter pipeline. Caller sink staging and existing host stack are outside this ledger and must be reported separately in measurements. The object_file_bytes cap applies to serialized output and must be enforced by the integrating sink: use xh_engine_program_object_capacity(program) to limit the writer's output capacity. The VM validates event budgets but cannot measure arbitrary native sink serialization; descriptor-only callers must perform this integration themselves. No hidden secondary heap or unbounded realloc is allowed.

## VM machine and entry lifecycle

Instruction is exactly 16 bytes `{op,a,b,imm}`, four LE u32. There are exactly sixteen u32 GPRs r0..r15. No pointer, native stack address, floating point, hidden ISA register or register-sized host handle is exposed. Private program-addressable scratch/context memory is at most 64KiB, zeroed once, retained across open -> every defined function -> finalize, and freed on close. Immutable RODATA is at most 64KiB; code and metadata are never writable.

API3 binder installs a host-created descriptor with `implementation` referring to a validated immutable program and a common `open(desc,config,out)` adapter. The wire cannot supply this pointer. Treat the SDK's `void *implementation` as const program data; no global active-program slot, CPU-name lookup side channel or per-package native trampoline. Loader ownership and registry lifetime prevent unload while a descriptor is registered or a context is live. Each open allocates independent instance state using config.services.alloc and keeps its own guarded config/services copy and private bytes. Two programs and two instances must not share writable state.

Open/finalize start with all registers zero. Function entry starts with r0=current function array index, all other registers zero. That index comes from the validated module/function pair supplied to compile_function, never symbol_id or a CPU string. Root result is `RET rX`: zero succeeds, any nonzero fails. No bytecode probe or close is executed. Fixed close releases every allocation even when fuel=0 or open partially fails. Existing host begin/commit/abort and sticky guarded emit remain authoritative; VM cannot invoke transaction callbacks. Cleanup order is close(ctx,0), then abort once on failure when ctx exists; successful commit uses close(ctx,1).

IRGET is available only during a function callback while its validated immutable module is supplied. Open and finalize do not have a module parameter in API3; IRGET there traps. Function code must copy facts needed by finalize into bounded private memory. Imports are visible through function callback module queries but have no function callback themselves. An all-import module can produce an empty object; this V1 profile does not promise unreferenced import SYMBOL emission. No retained borrowed module pointer or query after the callback is needed. Configuration selectors remain available in all entries; current function is NONE outside function entry.

CALL saves all 16 caller registers and the next index in explicit VM frames, then starts the callee with a copy of caller registers. RET restores the caller and places returned value in r0; other callee register modifications are discarded. Private memory/buffers are shared within the instance. Root plus at most 15 children; recursion consumes depth and the same lifetime fuel. No native recursion. Fallthrough beyond a procedure traps. There is no dynamic jump/call, jump into data, entry into instruction interiors or fallthrough into a neighboring procedure.

## Fixed opcode table

Every unused word or bit is zero, statically checked even in unreachable code. `a` register is <16. `pair` in b means low16=left register, high16=right register, both <16. `window` means a<=8, b=0, eight registers r[a..a+7], named w0..w7 below. Runtime reserved input slots must be zero. Inputs are snapshotted before any output writes; results overwrite only explicitly described slots. Invalid runtime input or operation failure is sticky fatal (no recoverable status branch); status output is zero on success. All numeric values not assigned here are reserved and reject at load.

| op | Name | Operand encoding and action |
|---|---|---|
| 1 | LI | a=dst,b=0; r[a]=imm |
| 2 | MOV | a=dst,b=source register,imm=0 |
| 3 | ADD | a=dst,b=pair,imm=0; wrap u32 |
| 4 | SUB | same; wrap u32 |
| 5 | MUL | same; low32 product |
| 6 | AND | same; bitwise |
| 7 | OR | same; bitwise |
| 8 | XOR | same; bitwise |
| 9 | SHL | a=dst,b=pair,imm=0; right value >=32 traps |
| 10 | SHR | a=dst,b=pair; imm=0 unsigned,1 arithmetic signed-by-bits; count >=32 traps |
| 11 | CMP | a=dst,b=pair; imm=0 EQ,1 NE,2 LT_U,3 LE_U,4 LT_S,5 LE_S; result exactly 0/1 |
| 12 | JMP | a=b=0,imm=target index in same procedure |
| 13 | JCC | a=condition register,b=0 if zero/1 if nonzero,imm=target in same procedure |
| 14 | CALL | a=b=0,imm=declared procedure start |
| 15 | RET | a=result register,b=imm=0 |
| 16 | TRAP | a=b=0,imm=1..65535 diagnostic code; fatal |
| 17 | LOAD | a=dst,b low16=base register/high16=selector,imm=unsigned displacement; selectors 0/1/2 private LE8/16/32,3/4/5 RO LE8/16/32 |
| 18 | STORE | a=value register,b low16=base/high16=width selector 0/1/2 for LE8/16/32,imm=displacement; private only |
| 19 | IRGET | window,imm=property ID below |
| 20 | CONFIGGET | a=dst,b=0,imm=selector below |
| 21 | COUNTER | window,imm=counter selector below; read only |
| 22 | BUF | window,imm=suboperation below |
| 23 | LABEL | window,imm=suboperation below |
| 24 | FIXUP | window,imm=0 APPEND/1 RESOLVE |
| 25 | EVENT | window,imm=1 SECTION/2 BYTES/3 SYMBOL/4 RELOC |
| 26 | MEM | window,imm=0 ZERO/1 COPY |
| 27 | FORMAT | window,imm=0 U32_DEC |

LOAD/STORE access `[r[base]+imm,width]` using checked widened addition and span rules; unaligned accesses are allowed and defined bytewise. LOAD zero extends; STORE uses low width bits. Arithmetic signed SHR fills high bits explicitly; signed comparisons compare sign-flipped u32 bits. There is no division, signed overflow, implicit flags, unchecked pointer addition, arbitrary host query or ISA operation.

Static verifier scans **all** instructions, all procedures and roots, checks encoding, register/window bounds, declared operation/effect masks and all branch targets. JMP/JCC stay within their procedure; CALL/root/ABI entries must be declared starts. Last instruction of each procedure must be JMP/RET/TRAP (a final JCC would have an invalid false fallthrough); other fallthroughs remain in the procedure. Static validation cannot prove data-dependent bounds or termination; runtime checks and fuel remain mandatory.

### IRGET query epoch 2

Argument pack input: `{0,function_index,item_index,subindex,0,0,0,0}`; output w0=result. Unused indices must be zero, not silently ignored. Module-level selectors use all indices zero. Function-level selectors use w1 only; instruction/block/local selectors use w1,w2. `subindex` w3 is zero for all V1 selectors and reserved for future protocol versions. This generalized argument pack permits arbitrary validated function/instruction selection without a special current-IR-op instruction.

| IDs | Properties, in numeric order |
|---|---|
| 1..5 | MODULE_VERSION, MODULE_REQUIRED_FEATURES, MODULE_FLAGS, MODULE_ENTRY_SYMBOL, MODULE_FUNCTION_COUNT |
| 16..23 | FUNCTION_SYMBOL_ID, FUNCTION_FLAGS, FUNCTION_RETURN_TYPE, FUNCTION_PARAM_COUNT, FUNCTION_LOCAL_COUNT, FUNCTION_CODE_COUNT, FUNCTION_BLOCK_COUNT, FUNCTION_BY_SYMBOL |
| 32 | LOCAL_TYPE |
| 40..42 | BLOCK_ID, BLOCK_FIRST_INSTRUCTION, BLOCK_INSTRUCTION_COUNT |
| 48..50 | INSTRUCTION_OPCODE, INSTRUCTION_TYPE, INSTRUCTION_OPERAND |
| 56..57 | TYPE_BITS, TYPE_SIGNED |
| 58..59 | FUNCTION_NAME_LENGTH, FUNCTION_NAME_BYTE |

FUNCTION_NAME_LENGTH (58) uses w1=function index and w2=0, returning 0 for an anonymous NULL name, otherwise its 1..64 byte length. FUNCTION_NAME_BYTE (59) uses w1=function index and w2=byte index, returning the unsigned UTF-8 byte as u32; byte index >= length traps, including every index for an anonymous name. All other slots are zero, including w0 on input. Queries are available only in function phase; programs copy each needed byte into private memory before finalize. No caller pointer is exposed or retained. Name selection is package policy: packages can use the supplied name when present and generate `f_<symbol_id>` for anonymous functions with FORMAT U32_DEC.

Neutral IR v2 appends nullable `const char *name` to XhEngineIrFunction. A non-NULL name is a NUL-terminated 1..64 byte shortest-form valid UTF-8 string; duplicate non-NULL names anywhere within one module are MALFORMED, including imports and local definitions. Anonymous functions remain valid and module-local symbol IDs still resolve calls. Names and every backing array are borrowed immutable caller-owned storage during validation/compile callbacks; language adapters must retain their own copied names for that lifetime. This deliberately revises development neutral IR v1 and query epoch 1 to 2 while keeping engine API 3, wire version 1 and instruction encoding unchanged. The loader rejects either older header value; builders must regenerate packages using NEUTRAL_IR_VERSION=2 and QUERY_EPOCH=2. This does not alter the independent XHIRCOREv1 input format.

FUNCTION_BY_SYMBOL uses w1=symbol_id, w2=w3=0, returns function array index or NONE (normal no-match). TYPE_BITS/TYPE_SIGNED use w1=type enum, other indices zero; VOID gives 0/0, I32 32/1, U32 32/0. All other invalid indices/types trap. No pointer or borrowed string is returned. Instruction operands remain their neutral IR bits, not fabricated expanded operations. Neutral IR is fully validated, including unreachable blocks, before sink.begin. Aggregate limits in LIMITS are checked then too. C backing storage remains caller-owned immutable storage under the SDK contract, not arbitrarily dereferenceable untrusted addresses.

### CONFIGGET and COUNTER

CONFIGGET selectors: 1 CPU_INDEX, 2 CPU_FEATURES, 3 CPU_RO_OFFSET, 4 CPU_RO_LENGTH, 5 CURRENT_FUNCTION_INDEX, 6 OUTPUT_PROFILE, 7 ENGINE_ID, 8 ABI_ID, 9 PRIVATE_BYTES, 10 OUTPUT_BYTE_LIMIT (min extent/payload caps), 11 ENTRY_PHASE (1 open/2 function/3 finalize), 16..21 target model fields in MANIFEST order, 24 FORMAT_KIND, 25 FORMAT_MACHINE, 26 FORMAT_FLAGS. No callback address or module fact is exposed. CPU static metadata and RO spans suffice for program-defined dispatch tables. CPU_INDEX is a row index, not a host ISA enum.

COUNTER input all zero; output w0 snapshot after this instruction's full charge. Selectors: 0 FUEL_REMAINING,1 BUFFER_COUNT,2 BUFFER_CAPACITY_USED,3 LABEL_COUNT,4 FIXUP_COUNT,5 EVENT_ATTEMPTS,6 SECTION_COUNT,7 SYMBOL_COUNT,8 RELOC_COUNT,9 SECTION_EXTENTS,10 BYTES_PAYLOAD. No selector resets a counter, quota or fuel.

### BUF, memory and names

Buffers use nonzero monotonic IDs 1..32; no delete/reuse operation. CREATE fixes capacity for lifetime, initial logical size=0, entire capacity zeroed. RESIZE changes only logical size <=capacity; growing rezeros the newly exposed logical bytes, shrinking does not reclaim capacity. Buffers persist across function entries. Reads/patches use logical size; PUT/COPY do not implicitly grow.

BUF input/output packs (unlisted w slots zero):

| imm | Action | Input | Output |
|---|---|---|---|
| 0 | CREATE | w1=capacity (>0) | w0=id |
| 1 | RESIZE | w1=id,w2=size | w0=0 |
| 2 | SIZE | w1=id | w0=size |
| 3 | PUT8 | w1=id,w2=offset,w3=value | w0=0 |
| 4 | PUT16_LE | same | w0=0 |
| 5 | PUT32_LE | same | w0=0 |
| 6 | COPY | w1=id,w2=dst,w3=source_kind,w4=source_offset,w5=length | w0=0 |

COPY source_kind 0 private / 1 RO; source offset is in that space. MEM ZERO uses `{0,dst,0,len,0,0,0,0}`; MEM COPY uses `{0,dst,src,len,source_kind,0,0,0}` with same source_kind. Destination is private; private COPY overlap rejects (zero length never overlaps). FORMAT U32_DEC input `{0,private_dst,capacity,value,0,0,0,0}` outputs w0=number of digits, writes decimal ASCII without NUL, needs 1..10 bytes and capacity >=digits; private span of full capacity is validated. Program combines RO prefixes and decimal digits using MEM. Buffer data is never addressable as private or RO memory.

### LABEL and FIXUP

LABEL 0 NEW input `{0,buffer_id,0,0,0,0,0,0}`, output w0=new nonzero ID; 1 BIND input `{0,label_id,offset,0,0,0,0,0}`, output w0=0; 2 GET input same with offset=0, output w0=bound offset. Binding once, offset<=buffer logical size; GET before binding traps. IDs remain typed to their buffer.

FIXUP 0 APPEND input `{0,private_descriptor_offset,40,0,0,0,0,0}`, output w0=0. Descriptor exactly 10 words / 40 bytes:

`{buffer_id,patch_offset,width,endian,label_id,base_label_or_NONE,addend_bits,right_shift,range_kind,reserved}`.

Width=1/2/4; endian=1 LE/2 BE; shift=0..31; range_kind=0 unsigned/1 signed; reserved=0. Label and optional base must belong to buffer; they may be unbound at append. Patch fits logical buffer and is disjoint from every existing patch in that buffer. Evaluate `value=label_offset-base_offset+signed32(addend)` in mathematical signed64, using zero for absent base. Require divisibility by `2^shift`, then signed/unsigned width fit, then encode low bits bytewise. No truncation, bit-scattered ISA relocation, foreign buffer base or external symbol resolution.

FIXUP 1 RESOLVE has all input slots zero; output w0=0. Legal once in finalize, before any EVENT; all labels must be bound and all patches validated and charged before any patch is changed. After RESOLVE, BUF/LABEL/FIXUP mutations trap, even if no fixups exist. EVENT requires successful RESOLVE, making finalized bytes immutable before adapter effects. Program may implement scattered instruction bitfields with ALU/PUT before RESOLVE.

### EVENT descriptors: private bytes, never C structs

EVENT only in finalize, after RESOLVE. Pack `{0,private_descriptor_offset,exact_size,0,0,0,0,0}`; output w0=0. Copy/decode/validate the entire descriptor and borrowed slices before calling guarded emit. All fields LE u32, including signed addend bits. Names use `{name_source,name_offset,name_length}`, source=0 private/1 RO. Names are copied into bounded host temporary storage with final NUL; host pointers exist only during emit. Package string table references are not pointer values and are not event name sources.

| Event | Bytes | Descriptor fields in order |
|---|---|---|
| SECTION=1 | 36 | id,size,alignment,type,flags,name_source,name_offset,name_length,reserved=0 |
| BYTES=2 | 20 | section_id,section_offset,buffer_id,buffer_offset,length |
| SYMBOL=3 | 44 | id,section_id,offset,size,binding,visibility,type,name_source,name_offset,name_length,reserved=0 |
| RELOC=4 | 24 | section_id,offset,symbol_id,kind_id,width,addend_bits |

SECTION id nonzero unique; alignment nonzero power of two <=65536; type PROGBITS=1/NOBITS=2; flags subset ALLOC=1/WRITE=2/EXEC=4. BYTES must fit declared PROGBITS extent and buffer logical size; overlapping BYTES spans in one section reject in this VM profile. NOBITS has no BYTES and still consumes extent budget. SYMBOL id nonzero unique; section zero means undefined and requires offset=size=0; otherwise fits declared section. Binding LOCAL=0/GLOBAL=1/WEAK=2; visibility DEFAULT=0/HIDDEN=1; type NOTYPE=0/OBJECT=1/FUNC=2. Undefined LOCAL symbols reject. RELOC fits PROGBITS section, declared kind/width match, explicit signed32 addend; forward SYMBOL reference allowed but must resolve before commit. Symbol IDs are independent of IR symbol IDs, including 0/NONE. VM adapter and existing host guard both validate relevant constraints; ignored sink failure is sticky and cancels commit. Events cannot modify section extent after declaration.

## Fuel, failure and loader boundary

One lifetime fuel counter covers open + every function entry + finalize. Package limit <=1048576; per-invocation caller fuel reduction is not exposed by the current API; no entry/loop/call/backedge/CPU selection/counter query resets it. Every instruction costs 1, before execution. Extra costs below are also reserved before any mutation, sink call, partial copy or root return; subtraction checks cannot wrap:

| Operation | Additional fuel |
|---|---|
| LOAD/STORE | accessed width |
| IRGET / CONFIGGET / COUNTER | 1; FUNCTION_BY_SYMBOL additionally function_count |
| BUF CREATE | capacity zeroed |
| BUF RESIZE | max(new_size-old_size,0) |
| BUF PUT | width |
| BUF COPY / MEM ZERO / MEM COPY | length |
| FORMAT | actual digit count |
| LABEL | 1 |
| FIXUP APPEND | 40 + current fixup_count (bounded overlap scan) |
| FIXUP RESOLVE | label_count + fixup_count + sum(patch widths) |
| EVENT | descriptor size + name_length+1 if present + BYTES length if present + 1 + current sections + current symbols + current relocations + current event_attempts |

The EVENT surcharge pays bounded adapter/guard lookup/overlap/reference scans, including repeated zero-length events; the hard event-attempt cap applies independently. All host query work is closed, bounded and charged; no hidden iteration over an arbitrary native callback graph is promised. The sink's own native callback execution is the caller's responsibility. Validation/allocation zeroing before VM execution is separately bounded by wire, module, CPU, table and heap limits; it does not borrow executable fuel. Fixed teardown is bounded and independent of fuel. Initial context allocation zeroing is charged to lifetime fuel by private_bytes before open; failure frees context without running program code.

Fuel exhaustion, depth overflow, runtime bounds/type/phase failure, nonzero root return, TRAP, event failure or allocator failure makes the context failed. No later entry/effect may run; close always releases state. Bytecode cannot catch a trap. Trap diagnostics are bounded numeric codes and fixed host text; no untrusted printf format. Unknown operation rejects during loading even if unreachable. Malformed static input rejects before sink.begin or program execution.

Loader validates header/spans/reserved words/counts/names, manifests/model/masks/format, quotas, procedures/roots/ABI, every opcode/operand/static target and immutable ownership before binding. Runtime verifies all dynamic memory/IR/buffer/event inputs. No claim of proving data-dependent addresses statically. Either copy input bytes into owned immutable storage or retain immutable validated decode; never validate mutable caller bytes then execute a mutable alias. Services allocations roll back in reverse order on every failure; descriptor names/tables/program survive until registry removal and last context close. The implemented loader and VM follow this ownership boundary; native services and sink callbacks remain caller contracts, not bytecode-granted host access.

## Runtime evidence and acceptance gates

The implementation separates VM/runtime+adapter, loader/assembler, and two-ISA packages/oracle fixtures. The generic ELF writer remains an independent sink. See [package example](../examples/third-party/engine-programs/README.md), [loader tests](../tests/test_engine_program_load.py), [VM tests](../tests/test_engine_program_vm.py), and [fixed-host integration](../tests/test_engine_program_packages.py).

The native [Simple32 source](../examples/third-party/simple32-engine/simple32_engine.c) and [demo](../examples/third-party/simple32-engine/demo.c) are offline oracles only. They currently show prologue `4+local_count`, 8/5-byte CONST alternatives, 5-byte control/call instructions, function-relative branches and target-owned relocation kind 1. Those target constants must never enter VM/runtime source. The native oracle is migrated to the development API3. Its 93/78-byte outputs and execution result 42 now also have external-program comparison evidence, reported below; target constants remain outside the generic runtime.

Acceptance gates (the test results below cover bounded cases, not every possible program):

1. Loader rejects truncation, overflow, overlaps/padding, malformed names/models/formats/masks/reserved bytes, unknown ops, register/window16 overflow, instruction byte-offset misuse, branch outside procedure, calls/roots not at starts, cap+1, mutable alias reuse. All rejected before begin; allocation ledger returns to zero.
2. VM tests loops and calls consume fuel, depth17 fails, dynamic private/RO/IR/buffer OOB traps, write-to-RO impossible, labels/fixups checked (range/divisibility/overlap), counters cannot reset, query/event spam charged, shared private state persists across functions while distinct descriptors/instances remain isolated.
3. Fault matrix fails every allocation, begin, event, finalize and commit; sticky ignored error never commits; close cleanup runs at zero fuel; existing SDK lifecycle and neutral-IR tests still pass. All-import behavior matches the explicitly limited profile above.
4. Offline Simple32 oracle compares complete normalized v2 events and bytes for base/fast, scalar/control/VOID/import/ID-edge cases. Separate target consumer links caller/callee objects and executes to 42 for both CPUs; wrong decoder rejects. Compare pointer-free records, never C pointer addresses.
5. Build one generic host.wasm once. Load package A with Simple32 base+fast, then package B with a second ISA and two CPU rows, independently different widths/control encoding or ABI. No target native source or extra Wasm module in host. Both packages exercise ABI procedure CALLs and cross-object resolution. Record exact commands, package hashes and unchanged host SHA-256.
6. Change valid external encoding/immediate/width rules, recompute branches through program logic and observe predicted output/result change with unchanged host hash. Separately malformed mutation rejects. Generic writer structural ELF validation is additional to raw event equivalence; object serialization does not prove arbitrary relocation semantics.

Standalone runtime evidence: native/WASI loader tests cover 986 fixtures per platform; VM tests cover the 27 operations, bounded fuel/depth, queries, events, fixups and allocation failures. One generic host, built without native target encoders, loads simple32 and word32 packages (two CPUs each), produces real ELF, links and executes to 42. Simple32's six full/caller/callee ELF outputs match the separate native source oracle byte-for-byte. A valid external CONST-width mutation changes text by 20 bytes and its branch target by 8 with the host unchanged. Serialized output cap 64 rejects without creating or replacing output, enforced by the integrating writer capacity. This is not exhaustive verification. The separate production CLI suite now also verifies real C cross-TU symbols and objects on three compiler applications with unchanged binaries; it does not provide new-ISA linking in xhlinker or full language coverage.
