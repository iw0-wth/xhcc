# Independent engine SDK v1 contract

This phase implements a C source SDK for independently compiled engines. It is a prerequisite for the intended fixed-host Wasm engine-package runtime. It does not yet let an unchanged host load an external bytecode package and add an ISA.

The public boundary is [xh_engine.h](../include/xh_engine.h), built on [xh_engine_ir.h](../include/xh_engine_ir.h). The implementation is [engine_host.c](../src/engine/engine_host.c) and [neutral_ir.c](../src/engine/neutral_ir.c). None depends on the legacy backend, registry, compiler state or package headers. The host and IR validator allocate no heap storage internally.

## Descriptor and registry

V1 requires exact `struct_size`, API version 1 and IR version 1. A descriptor supplies a nonzero engine ID, a name of 1–64 characters, a model, capability masks, output profiles and all four lifecycle callbacks. Exact structure size is intentional for this version; accepting future layouts requires an explicit compatibility contract.

The registry borrows immutable descriptor pointers and names. Caller-owned storage has capacity at most 16. The caller must keep descriptors, names and the storage alive for every registry use. Registration rejects duplicate IDs and names; lookup preserves the original pointer. Registration does not copy a descriptor or allocate memory.

The model is deliberately limited to 8-bit bytes, 4-byte pointers, 32-bit scalars, 4-byte words, little endian, and nonzero power-of-two stack alignment. The target model must match the descriptor. The host has no builtin ISA-name switch. This model does not define arbitrary C ABIs, floating point, aggregates, pointer operations or widths for C types outside the neutral IR.

Opcode, binary-operation and type masks use `1u << enum_value`. Descriptor masks may contain extension bits unknown to this host. A validated module's actual requirements must be supported before any transaction or engine callback. Imports and exports require their capabilities, and an entry requires its capability. Only defined functions receive `compile_function`; the callback also receives the full module so imports and signatures remain available.

`cpu_id` is an opaque bounded string. There is no descriptor CPU list or CPU preflight callback in v1. An engine may reject a CPU in `open`; its nonzero callback result currently maps to the generic engine failure status, rather than a distinct unsupported-CPU status.

## Compilation and lifetime

The host validates descriptor/configuration, the complete module, and required capabilities before calling any sink or engine callback. A failed preflight cannot call `begin`, `open` or emit output.

Success follows:

```
begin -> open -> compile_function for each definition -> finalize -> commit -> close(ctx, 1)
```

After any failure beginning with the attempt to call `begin`, the host calls `close(ctx, 0)` if `ctx` is non-NULL, then calls `abort` exactly once. This includes an unsuccessful `open` that supplied a context. An unsuccessful `open` with NULL context receives no `close`. A successful `open` must supply a non-NULL context. A commit failure also closes with failure and aborts.

The guarded configuration, services copy and sink context live only through the synchronous invocation, including `close`. Engines must not retain them. Descriptor/module/configuration objects and their arrays remain caller-owned and immutable during use. Services forward caller-provided allocation, free and diagnostic callbacks with the caller's user context. The host does not allocate on behalf of the engine automatically.

The engine receives only the guarded sink's `emit` callback; its `begin`, `commit` and `abort` pointers are NULL. Engine callbacks must not cast away the contract or call host-owned transaction operations. This is an in-process source contract, not a memory-isolation boundary.

## Transactional object events

A caller-provided sink implements `begin`, `emit`, `commit` and `abort`. Status callbacks return 0 on success and -1 on failure; the host treats every nonzero result as failure. Begin and emit must stage privately, commit must publish atomically only on success, and failed commit must leave publication unchanged. Abort is infallible and discards staged state, including after an unsuccessful begin. The host cannot make a nontransactional external sink atomic by itself.

The engine emits four event kinds:

- `SECTION` declares a unique nonzero opaque ID, bounded name, power-of-two alignment and immutable extent. Empty sections are valid.
- `BYTES` borrows data only for the call and writes inside an already declared section. A zero-length write may use NULL data.
- `SYMBOL` declares a unique nonzero opaque ID and bounded name. Its range must fit a previously declared section. Section 0 means undefined and requires offset and size 0.
- `RELOC` supplies a previously declared section, offset, nonzero opaque relocation kind, explicit signed 32-bit addend, width 1/2/4/8 and a nonzero symbol ID. Its full width must fit the section. Forward symbol references are allowed but must resolve to a declared symbol before commit.

Section/symbol IDs are SDK event IDs, not prescribed object-file indices. Neutral IR symbol IDs may be 0 or `UINT32_MAX`; engines must map them to legal nonzero output IDs when necessary. Relocation kinds have no builtin ISA table in the host. The host validates ranges and references, without reading the engine's byte payload.

The guard records section extents, symbol IDs and relocation references in bounded automatic storage. Defaults are 32 sections, 128 symbols, 256 relocations and 65,536 bytes. Zero per-field limits select these defaults. Larger limits return `XH_ENGINE_LIMIT`. The byte limit independently bounds total declared section extents and total byte-event lengths, so repeated writes also consume the byte-event budget.

The first malformed event or underlying emit failure is sticky. Later emits return failure without reaching the caller's sink. The host prevents commit even if the engine ignores an emit result and reports success. Emits from `close` are blocked, including after commit. Events, names and byte pointers are borrowed only for the current emit call; sinks must copy anything retained in staged state.

## Deliberate limits and next phase

This is a bounded raw object-event contract, not a complete portable ELF writer. V1 does not yet describe section flags/type, symbol binding/visibility, object format, ISA relocation interpretation or a full C ABI. The existing compiler and old backend registry are unchanged. Static linkage of a third-party source sample establishes the SDK boundary; it does not establish fixed-host package loading.

The later external-bytecode runtime must consume an explicit versioned package representation, implement safe runtime imports for this contract and demonstrate that a fixed host can acquire a new ISA without rebuilding the host. That acceptance step remains separate from the current native/WASI SDK tests.

## Validation evidence

[test_engine_host.py](../tests/test_engine_host.py) independently compiles a separate child engine against the public SDK, then runs the same lifecycle and fault-injection harness natively and under WASI/Wasmtime. Only the new host and neutral IR sources are linked. Compilation uses C99 with `-Wall -Wextra -Werror`.

The harness covers successful publication; every lifecycle failure stage; open failures with and without context; exact close-before-abort order; ignored sink errors; nonzero callback failure results; byte and relocation bounds; duplicate and unresolved IDs; section alignment; aggregate write budget; symbol capacity; empty sections; descriptor/name/registry checks; and unsupported or malformed module preflight with no engine or sink activity.

From the repository root:

```text
python tests/test_engine_host.py
```

Both native and WASI runs print `engine-host lifecycle/registry/preflight/sticky/transaction OK`. The test configures child-process DLL search paths from its interpreter and selected native compiler. [test_engine_ir.py](../tests/test_engine_ir.py) separately validates the canonical scalar/control/direct-call IR profile.
