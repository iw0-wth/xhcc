# simple32 source SDK prototype

This first-stage example implements a genuinely private stack instruction set using only `xh_engine.h`, `xh_engine_ir.h` and C standard headers. It is not an ARM or RISC-V alias. The engine, event consumer, raw linker and interpreter are independently compiled C sources. The Python test copies only the two public headers into a temporary SDK directory, then compiles the example with the real host and neutral IR validator.

This is a **source SDK prototype**. It has not integrated the package CLI, external engine loading into a fixed Wasm compiler, the C frontend, or general ELF output. Building this harness as a WASI program proves the source SDK is portable to WASI; it does not complete fixed-Wasm third-party engine packaging.

Run from the repository root:

```
python tests/test_third_party_engine.py
```

The test locates native GCC, wasi-sdk and Wasmtime; `CC`, `WASI_CC`, `WASI_SDK_PATH` and `WASMTIME` override their locations. It sets the subprocess PATH to include the invoking Python's `Library/bin` and common native tool directories. It builds only four standalone C sources, not the compiler's main Wasm package. Both compilations use C99 and `-Wall -Wextra -Werror`; the WASI harness reserves a 4 MiB stack for bounded test arrays.

## Encoding and execution ABI

This example targets API version 2 and recompiles all source consumers; API 1 binaries are not compatible. Both CPUs are explicitly listed in the descriptor with the same SDK model `{8,4,32,4,little-endian,stack-alignment=8}` as `desc.model` and share scalar semantics. The host rejects unknown CPU IDs with UNSUPPORTED before opening a sink transaction or allocating the engine context. The V2 `open(desc, config, out)` receives the original descriptor; its borrowed `implementation` is NULL for this native engine. The CPU distinction is an encoding feature: base CONST uses eight bytes (`0x10`, literal-width 4, two reserved zero bytes, little-endian u32); fast CONST uses five (`0x11`, little-endian u32). The decoders reject the other CPU's CONST. All branch offsets are recalculated for each encoding. The same three-function example produces 93 base bytes and 78 fast bytes.

Each function starts with `0xa3`, u8 parameter count, u8 local count, u8 return type, followed by local type bytes in declaration order. Zero-filled frames initialize every nonparameter local. Arguments transfer in declaration order, a VOID return pushes no value, and a scalar return pushes one value to the caller. The interpreter never consults source IR to obtain call signatures or local state.

The remaining opcodes are documented by the public example enum: GET/SET have one local-index byte; arithmetic, comparison, DROP and RETURN occupy one byte; BRANCH/BRANCH_IF have a function-relative little-endian u32 target; CALL has an absolute linked little-endian u32 address. EQ/LT produce 0 or 1. ADD/SUB/MUL use unsigned modulo-2^32 arithmetic; signed LT compares sign-bit-biased unsigned values, avoiding signed overflow or implementation-defined casts. BRANCH_IF consumes its U32 predicate and falls through on zero.

Execution checks function extents and decoded instruction boundaries, stack and local indices, prologues and direct-call targets. Limits are 64 explicit frames, 256 operand slots per frame, 32 locals, 8 parameters, 2048 encoded bytes per function and 100000 instruction steps per run. These are demonstration runtime limits, not additions to the frozen SDK contract. Recursive calls and infinite loops are accepted by IR validation and rejected cleanly when the demonstration limits are reached.

## Events and linking boundaries

The engine obtains one private context through services alloc/free, including a text buffer capped at 65536 bytes per module. Its format descriptor selects RAW (kind 0), class 32, little endian, experimental machine `0xff00`, and flags zero. The stable relocation event kind 1 maps to object relocation type 1 with width 4. RAW is the event contract carrier for this demo, not a claim to generate ELF files. It caches code during compile_function and emits one immutable-size PROGBITS `.text` section with ALLOC|EXEC flags, BYTES, function SYMBOL events and CALL RELOC events at finalize. Relocation kind 1 means a four-byte absolute little-endian address with explicit addend zero; placeholders are zero. Function symbol sizes include the prologue and entire body.

IR symbol IDs may be zero or UINT32_MAX. Event symbol IDs are module array index plus one, satisfying the public nonzero event-ID rule without overflow. Names are generated as `f_ID` because the IR has no names. Import symbols are undefined (section zero, offset/size zero); definitions point into `.text`. IR IMPORT/EXPORT symbols use GLOBAL binding; other definitions use LOCAL binding. All emitted symbols have DEFAULT visibility and FUNC type. The consumer preserves binding, visibility, type and originating object.

Separate compilation sinks own separate ID spaces. The raw linker first looks up each relocation ID in its originating object's symbol table. A LOCAL reference resolves only to its own object's definition, allowing local name collisions across objects. GLOBAL/WEAK references match nonlocal definitions by name, with a strong GLOBAL preferred over WEAK; duplicate strong definitions and unresolved nonweak imports fail. Hidden globals, if supplied, still participate in this static link; this demo implements no dynamic symbol lookup. Synthetic weak bindings test precedence in both input orders. The import-caller/export-callee case intentionally reuses the same IR ID across two modules and executes to 42 after linking. Removing EXPORT leaves that import unresolved. The linker stages a private bounded image and publishes only after all relocations succeed, so unresolved and duplicate-definition failures preserve the previous output image. This remains a small RAW demonstration, not a general production linker.

The example sink stages object state until commit. Abort discards staged events. The harness verifies allocator budget failure, unknown CPU rejection, freeing the context after failed event emission and successful close, CPU mismatch rejection, both conditional paths, all scalar operations including signed/unsigned LT edges, VOID calls, extreme symbol IDs, recursion/fuel bounds, and cross-object unresolved-reference rejection. Generic malformed/unsupported IR and host transaction failure matrices live in the core host/validator tests.
