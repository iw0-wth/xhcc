# C frontend for external engine programs

The modern compiler driver can compile a bounded C integer subset using an external engine program selected by package metadata. A previously unknown package target follows the program route without entering the built-in backend registry. An unknown raw `-target` without a program package remains an error.

The source-level C adapter consumes the production frontend AST after semantic checking. AST nodes are not a serialized or stable binary ABI: rebuild embedded frontend consumers against the matching headers. Function and variable semantic flags must be assigned canonical Boolean values `0` or `1`; compact storage no longer preserves arbitrary noncanonical integer assignments such as `2` or `16`. Numeric attributes (including service numbers, alignment, register numbers and negative sentinels) remain full-width. This layout change does not alter the neutral IR or external engine wire formats.

## Applications and modes

| Application | External program C compilation | External program linking |
| --- | --- | --- |
| `xhcc` | `-c`, `-fsyntax-only` | Unsupported |
| `xhccn` | `-c`, `-fsyntax-only` | Unsupported; linker is compiled out |
| `xhccm` | The same compiler modes, including compiler calls from supported make rules | Unsupported |
| `xhlinker` | No C compiler entry | Explicit data-only `--link-target` plus relocation rules; see [generic descriptor linking](generic-engine-link.md). Existing ARM/RV32 policies remain separate |

For example, a package root exposing an external tool named `toy32-gcc` can be invoked as follows. The package author supplies that tool and its program resource; the name is not a built-in compiler target.

```text
xhcc toy32-gcc --package-root PATH -c increment.c -o increment.o
xhcc toy32-gcc --package-root PATH -mcpu=CPU_ID -c entry.c -o entry.o
```

The first stage rejects `-E`, `-S`, private objects, serialized legacy IR, assembly inputs, whole-program compilation, and program linking. The program route rejects `-m32`, `-m64`, `-march`, `-mthumb` / `--thumb`, the accepted native `-mfloat-abi` forms, and explicit FPU options. An explicit `-mabi` must match the package ABI string; this does not add another ABI implementation. Explicit `-mcpu` overrides the package default and must match a CPU declared by the loaded program. `-fsyntax-only` runs preprocessing, parsing, semantic analysis, AST passes and C adapter validation; it does not run engine capability preflight or compile callbacks and does not produce an object.

## Compilation and identity

The path is:

```text
C source -> shared streaming preprocessor -> parser -> semantic analysis
         -> AST passes -> typed C adapter -> neutral IR version 2
         -> program descriptor / generic engine host
         -> generic ELF32 RELA writer -> filesystem atomic publication
```

The program route shares the production preprocessor, parser, semantic analyzer, diagnostics and spool cleanup. It does not duplicate a parser or send source through the legacy stack IR adapter. The typed adapter owns its neutral arrays and copied symbol names independently of the frontend arena, and releases them after the engine callbacks finish.

Neutral IR version 2 carries the real C function names. Each module can assign its own numeric symbol IDs: a caller's imported `increment` and another module's exported `increment` need not share an ID. Program name queries expose these names to the engine, allowing independent objects to retain C external-linkage names rather than generated `f_ID` labels. The integration fixtures check distinct IDs across translation units with independent object readers and execution oracles; the dedicated xhlinker descriptor path now separately verifies production ELF/binary linking for these fixtures, without changing this compiler application's native link dispatch.

A package target is an opaque tool identity. The descriptor name identifies the engine implementation and can differ from that target. The selected program resource is checked against the frontend's supported data model, the package's numeric ABI ID and the selected CPU list. This binding does not infer an ISA from an ARM alias or from a descriptor name.

Program preprocessing defines `__XH_ENGINE__`, the string-valued `__XH_ENGINE_CPU__`, `__XHCC_TARGET_ID__` and `__ARKCC_TARGET_NAME`, plus the supported little-endian size/order macros. It does not claim an ARM target or inject ARM CPU predefines. Ordered user macro actions still run after compiler predefines. These macros describe the frontend model and selected package identity; they do not expand the adapter's supported language subset.

## Data model and supported subset

The frontend uses 8-bit bytes, little endian, 4-byte pointers, 4-byte `int`, 4-byte `long`, and 8-byte `long long`. Neutral values are signed or unsigned 32-bit integers. Pointer and wider type layout is available to semantic analysis and supported constant `sizeof` expressions; pointer values, `long` values and 64-bit values are not general adapter operands.

| Construct | Initial adapter scope |
| --- | --- |
| Functions | External definitions and declarations, typed parameters, direct calls, `int` / `unsigned int` / `void` returns |
| Locals | Scalar32 parameters and automatic locals, nested scopes, initializers and simple assignments |
| Expressions | Scalar32 literals, local reads, `+`, `-`, `*`, direct calls, and supported constant forms |
| Conditions | `if` / `else` and `while`; equality and less-than comparisons are supported in conditions |
| Returns | Matching typed scalar32 values, or no value for `void`; C `int main` fallthrough supplies zero |
| Casts | Supported scalar literal casts and same-type runtime casts; runtime signedness changes are rejected |
| `sizeof` | Sema-resolved non-VLA constants; supported constant `+`, `-`, `*` trees containing `sizeof` can undergo initializer/return assignment conversion |

Ordinary runtime signedness conversions are restricted. For example, an unsigned-returning function should use a correctly typed value such as `1u`; a runtime cast between signed and unsigned values is not provided by the neutral instruction set. This is a bounded adapter subset, not a claim that the full frontend C language is implemented by every external program.

Unsupported forms include target assembly and target builtins, variadics, indirect calls, pointer operations, aggregates, global data definitions, static locals, floating point, unsupported storage/attributes, and operations outside the adapter instruction subset. Accepted neutral operations must also be supported by the selected program; engine host validation can reject a module that passes the C adapter.

The adapter consumes semantic AST information. Some source spelling distinctions are not retained by the existing parser, including certain prototype/storage/qualifier spellings. Therefore the contract is expressed in terms of the available typed semantic forms, not an assertion that every unsupported spelling can be distinguished and diagnosed. AST lint passes retain their existing behavior; enabling a warning policy can still affect the compilation result.

## Output, cleanup and resources

Object output requires ELF32, little endian and explicit RELA relocations. RAW output is rejected for this C `-c` route. The program's serialized-object budget is capped by the generic writer's 128 KiB maximum. Final output uses the existing filesystem abstraction, which stages a same-directory temporary before replacement; failures before successful publication preserve an existing output, subject to the documented filesystem rename contract.

The driver allocation service bounds a single allocation to 262144 requested bytes and all live program-route allocations to 1 MiB. This covers loader storage, adapter storage, engine runtime, writer staging and caller output; it is separate from the existing frontend arena. Requested-heap telemetry excludes allocator metadata, runtime, stack and filesystem caches. Actual program runtime and object limits can be lower. WebAssembly memory and the frontend arena remain bounded by the selected profile: general defaults to 32 MiB, compact to 4 MiB, and the MCU project profile uses 7 MiB. The engine-program integration tests here concern small supported fixtures, not arbitrary programs. The project's completed board-side MPY resource validation, compilation and linking use the native target route and are recorded separately in the [board results](board-validation-results.en.md).

Success and failure both release the adapter, program, writer and service allocations and close the source reader, diagnostic source provider and preprocessing spool. The original arena statistics remain available. Native backend compilation retains its existing pipeline.
