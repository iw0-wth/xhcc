# Independent engine SDK v3 contract

The public boundary is [xh_engine.h](../include/xh_engine.h), built on [xh_engine_ir.h](../include/xh_engine_ir.h). [engine_host.c](../src/engine/engine_host.c) and [neutral_ir.c](../src/engine/neutral_ir.c) depend on no legacy backend, registry, compiler state or package headers. The synchronous host and IR validator allocate no heap storage internally. This contract supplies the prerequisites for external program bindings; fixed-host package execution is a separate implementation and acceptance test.

## Descriptor, binding and registry

This development SDK requires exact `struct_size`, API version **3** and IR version 1. Versions 1 and 2 are rejected with `XH_ENGINE_UNSUPPORTED`; there is deliberately no binary compatibility or stable development ABI claim. Recompile source consumers against the new layout and callback signature. A descriptor supplies a nonzero engine ID, a name of 1–64 characters, a model, capability masks, output profiles, CPU table, format and all four lifecycle callbacks. Its final optional `preflight` callback may be NULL; positional native initializers must append that NULL explicitly under strict missing-field warnings.

The registry borrows immutable descriptor pointers and names. Caller-owned storage has capacity at most 16. Keep descriptors, CPU/relocation tables, their strings, the implementation context and registry storage alive for every use. Registration rejects duplicate engine IDs and names and preserves the original descriptor pointer. It copies nothing and allocates nothing.

`void *implementation` borrows an immutable program or binder context. `open(const XhEngineDesc *desc, const XhEngineConfig *config, void **ctx)` receives the exact selected descriptor, so common callbacks can bind multiple independent programs without a mutable global program selector. Native descriptors may use NULL; a program binder validates its own implementation context. Per-compilation mutable state belongs in `ctx`, rather than in the borrowed program. Services provide caller-controlled allocation when a binding needs private state.

The model admits 8-bit bytes, 4-byte pointers, 32-bit scalars, 4-byte words, little endian, and nonzero power-of-two stack alignment. `cpus` is a caller-owned array of 1–8 `XhEngineCpu {cpu_id, model}` entries with unique bounded names. Version 3 requires every CPU model to equal `desc.model`; the configuration target model must match as well. Capability masks remain descriptor-wide. A well-formed but unlisted configuration `cpu_id` returns `XH_ENGINE_UNSUPPORTED` before `begin` or `open`. The host uses no builtin ISA-name switch. This model does not define arbitrary C ABIs, floating point, aggregates, pointer operations or additional C type widths.

Opcode, binary-operation and type masks use `1u << enum_value`. Descriptor masks may contain extension bits unknown to this host. Every validated module requirement must be supported before any transaction or engine callback. Imports and exports require their capabilities; entry requires its capability. Only defined functions receive `compile_function`; that callback also receives the full module, including imports and signatures.

## Module format

`desc.format` is fixed for the entire output module. `XhEngineFormat` supplies `kind`, `object_class`, `endian`, nonzero 16-bit `machine`, 32-bit `flags`, a borrowed relocation table and its count. Supported kinds are `XH_ENGINE_FORMAT_RAW = 0` and `XH_ENGINE_FORMAT_ELF32_RELA = 1`; unknown kinds return `XH_ENGINE_UNSUPPORTED` during descriptor validation/registration. Both currently require class 32 and little endian 1. Machine IDs are opaque: experimental IDs such as `0xff00` and established architecture IDs are allowed, so third parties can implement existing architectures. Only zero is invalid. Format flags are opaque object-header flags and are preserved without ISA interpretation.

The relocation table has at most 32 `XhEngineRelocKind {kind_id, object_type, width}` declarations. Event `kind_id` is nonzero and unique; `object_type` is the output format's relocation number (0–255 for ELF32 RELA, including the standard no-op number 0). Width is 1, 2, 4 or 8 bytes. Distinct event kinds may map to the same object relocation number. Every emitted relocation must match a declared event kind and its exact width. The host checks neither instruction bits nor ISA relocation arithmetic; the engine and downstream linker own those semantics. Addends are always explicit signed `int32_t`; object writers must preserve their values without unsigned reinterpretation.

`XH_ENGINE_OUTPUT_OBJECT = 1` selects the generic event stream below. The historical source spelling `XH_ENGINE_OUTPUT_RAW_OBJECT` aliases that same profile; it is not a second event representation. The selected format determines how an object sink serializes events.

## Compilation and lifetime

Descriptor/configuration validation, CPU selection, complete module validation and capability preflight must all succeed before the optional `XhEngineStatus (*preflight)(const XhEngineDesc *, const XhEngineConfig *, const XhEngineIrModule *)` engine callback. The host invokes it exactly once with the original descriptor (including its borrowed implementation context), configuration and module, before `sink.begin`. Every defined non-OK `XhEngineStatus` is returned unchanged; any undefined enum value becomes `XH_ENGINE_FAILED`. Rejection invokes no lifecycle or sink callbacks, including `abort`.

The hook must only validate borrowed read-only data: no allocation, free, diagnostics or output, and no sink callbacks. It may call the host recursively for a separate independent compilation whose own callbacks obey their contracts. At this point the original config still exposes caller callbacks and no event guard has been installed. Native C callbacks must obey the contract; this API does not isolate malicious native code. The later guarded event path remains as described below. Fixed-host program runtime enforcement and its acceptance evidence are separate work; this API hook alone does not establish that runtime behavior.

Success follows:

```
host validation -> optional preflight(desc, config, module) -> begin -> open(desc, guarded_config, &ctx) -> compile_function for each definition -> finalize -> commit -> close(ctx, 1)
```

After any failure beginning with the attempt to call `begin`, the host calls `close(ctx, 0)` if `ctx` is non-NULL, then calls `abort` exactly once. This includes unsuccessful `open` that supplied a context. Failed `open` with NULL context receives no `close`; successful `open` must supply non-NULL context. Failed commit also closes with failure and aborts.

The guarded configuration, services copy and sink context live only through the synchronous invocation, including `close`. Engines must not retain them. Descriptor/module/configuration objects and arrays remain caller-owned and immutable during use. Services forward caller-provided allocation, free and diagnostic callbacks with the caller's user context. The host does not allocate automatically on behalf of the engine.

From `open` through `close`, the engine receives only the guarded sink's `emit` callback; `begin`, `commit` and `abort` are NULL. Engine callbacks must not cast away this contract or call host-owned transaction operations. This C source contract is not a memory-isolation boundary.

## Transactional object events

The caller supplies sink `begin`, `emit`, `commit` and `abort`. Status callbacks return 0 on success and -1 on failure; every nonzero return is failure. Begin and emit stage privately; commit publishes atomically only on success. Failed commit leaves publication unchanged. Infallible abort discards staging, including after unsuccessful begin. The host cannot make an arbitrary nontransactional sink atomic.

- `SECTION` declares a unique nonzero opaque ID, bounded name, immutable extent, type and flags. Type is `PROGBITS` or `NOBITS`; flags are any combination of `ALLOC`, `WRITE`, `EXEC`, with unknown bits rejected. WAX combinations are legal. Alignment must be a power of two at most 65,536. Empty sections are valid.
- `BYTES` borrows data for the call and writes within a previously declared PROGBITS section. A zero-length write may use NULL data. NOBITS rejects byte events, including empty writes.
- `SYMBOL` declares a unique nonzero opaque ID, bounded name, binding (`LOCAL`, `GLOBAL`, `WEAK`), visibility (`DEFAULT`, `HIDDEN`) and type (`NOTYPE`, `OBJECT`, `FUNC`). A defined symbol range must fit a previously declared section. Section 0 means undefined, requires offset and size 0, and rejects LOCAL binding. Names may repeat, including local names; the host enforces ID uniqueness. A later generic link phase owns duplicate-export conflict policy.
- `RELOC` supplies a previously declared PROGBITS section, offset, declared relocation kind, exact declared width, explicit signed 32-bit addend and nonzero symbol ID. Its full width must fit. NOBITS cannot receive relocations. Forward symbol references are allowed but must resolve to a SYMBOL event before commit.

Section/symbol IDs are event IDs, not prescribed object-file indices. Neutral IR symbol IDs may be 0 or `UINT32_MAX`; engines map them to legal nonzero event IDs when necessary. The host validates ranges, properties, declarations and references without reading the engine byte payload.

The guard uses bounded automatic storage for section extents/types, symbol IDs and relocation references. Defaults are 32 sections, 128 symbols, 256 relocations and 65,536 bytes. Zero individual limits select defaults; larger limits return `XH_ENGINE_LIMIT`. The byte limit independently bounds total section extents (including NOBITS) and total byte-event lengths, so repeated writes consume the write budget.

The first malformed event or underlying emit failure is sticky: later emits fail without reaching the sink and commit is prevented even if the engine ignores emit failure. Emits from `close` are blocked, including after successful commit. Events, names and data are borrowed for the current emit call; sinks copy anything retained in staging.

## Validation evidence

[test_engine_host.py](../tests/test_engine_host.py) compiles a separate child against this SDK and runs the same lifecycle and fault harness natively and under WASI/Wasmtime. It links only the host and neutral IR implementation, using C99 with `-Wall -Wextra -Werror`.

The original success/failure paths remain covered: every lifecycle stage; open failure with and without context; close-before-abort; ignored/nonzero sink failures; bounds, duplicate/unresolved IDs, alignment, budgets, capacity, empty sections and callback-free IR preflight. Coverage also includes CPU selection/model tables, unknown CPU preflight, format/class/endian/machine/flags validation, relocation declarations and width matching, section flags/types/NOBITS restrictions, symbol binding/visibility/type validation, WAX acceptance, RAW profile and interleaved immutable implementation bindings sharing callbacks. V3 adds API 1/2 rejection before begin/open, each defined hook failure status, unknown positive/negative status normalization to FAILED, no allocation/output on denied hooks, exact once hook invocation before begin with descriptor implementation available, and a nested independent host call from the hook.

From the repository root:

```text
python tests/test_engine_host.py
```

Both native and WASI runs print `engine-host v3 lifecycle/registry/preflight/sticky/transaction/CPU/format/binding OK`. The test configures child DLL search paths from its interpreter and selected native compiler. [test_engine_ir.py](../tests/test_engine_ir.py) separately validates the neutral scalar/control/direct-call IR profile.
