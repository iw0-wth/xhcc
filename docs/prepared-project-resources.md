# Prepared project resources: proposed workflow

Status: design for the next xhccm phase, not an implemented importer or completed firmware build. Fine RAM optimization remains paused; application budgets follow [general project budgets](general-project-budgets.md).

## Separation of responsibilities

The immediate usable target is **host preparation using the original Python producers → input/profile-bound resource bundle → xhccm validation and actual compilation/linking**. This must not be described as xhccm running Python or natively reproducing every upstream generation recipe. Replacing Python with native generators is a separate future implementation and would require producer-output comparisons.

The current MCU-only SD profile disables frozen modules and compression explicitly; the upstream/default profile remains distinct. A bundle for this profile cannot be used to claim frozen-bytecode or general MicroPython configuration support.

## Actual generated inventory

The inspected minimal build has 49 generated resources: 12 principal outputs, 3 MD5 sidecars and 34 per-source fragments. Four headers directly gate ordinary C compilation: `mpversion.h`, `qstrdefs.generated.h`, `moduledefs.h` and `root_pointers.h`. The 49 retained SHA-256 values were rechecked with no mismatch, but the old inventory does not bind a complete source/profile/tool closure and is therefore not a new prepared-resource contract.

| Resource family | Original producer | Required binding |
|---|---|---|
| Version header | `makeversionhdr.py` | Script, configuration, pinned git/tag/hash and source epoch |
| Preprocessed QSTR source and split fragments | `makeqstrdefs.py pp/split` and the C preprocessor | Ordered source set, scripts, effective flags, tool/predefines and full include closure |
| Collected QSTR/module/root-pointer data and sidecars | `makeqstrdefs.py cat` | Exact directory membership and bytes, producer script |
| Preprocessed QSTR definitions | cat/sed/CPP/sed recipe | Core/port/collected definitions, ordered flags and transitive includes |
| Encoded QSTR header | `makeqstrdata.py` | Preprocessed definitions, configuration and script |
| Module/root-pointer headers | `makemoduledefs.py`, `make_root_pointers.py` | Collected registrations and producer scripts |

Cat/sed/pipeline support alone cannot replace this Python generation logic: source provenance, extraction, ordering and encoded QSTR data remain necessary.

## Proposed validation gate

A generic resource manifest should be checked on every invocation before targets are treated as satisfied. It must bind ordered argv (including repeated defines/undefines and include order), configuration/environment, tool/package identity, scripts, source/header closure and membership, and output bytes. File count, path length and manifest size need explicit bounds; file hashing should stream rather than load entire input trees into RAM.

Checks must reject missing, modified and added relevant inputs, stale flags or scripts, missing outputs and changed fragment membership. A source edit requiring regeneration must fail with a preparation instruction rather than silently compiling against stale QSTRs. Existing outputs with equal bytes should retain mtime; import should stage and publish with the existing output-policy guarantees. Path mappings must associate bundle resources with the selected logical BUILD directory.

Only individually declared, fully verified resource targets may be treated as already satisfied. FORCE, generated dependencies and parent update state need explicit semantics; there must be no blanket skip of all generators or shell recipes. The design must also account for the current parser's rejection of duplicate explicit recipes, rather than assuming GNU recipe replacement works.

The compiler's existing FNV request fingerprint is not SHA-256. A bounded incremental SHA-256 implementation and its license/test vectors must be reviewed before claiming on-device SHA-256 verification. Host SHA-256 checks alone do not establish that the MCU importer verified SHA-256. No importer or hash implementation is delivered by this document.

## Compilation recipe adaptation

The original `compile_c` uses a shell failure branch and cp/sed/rm dependency postprocessing. An explicit SD build profile can override that macro after original includes, call xhcc directly and request `-MD -MP -MF file.P`. Automatic-variable suffix references now support `$(@:.o=.P)`, and production tests check real ELF and dependency outputs. This does not claim the driver's dependency text is byte-identical to upstream sed output; removed-header, escaping and incremental behavior require their own tests. Unadapted shell operators must continue to fail during actual execution.

## Completion gates

1. Run the real host producers and construct the source/profile-bound bundle.
2. Implement import/verification and stale-resource negative tests.
3. Have xhccm actually compile all 140 reference sources, logging current-module object identities.
4. Have the application link the 148 declared inputs, identifying the eight external runtime members and preserving their license/provenance limitations.
5. Validate ELF/BIN, natural Reset/REPL, unchanged incremental builds, source updates and stale-resource rejection.

A successful dry-run proves planned traversal and command printing only. It does not prove any of these execution gates.
