# Prepared project resources

Status: generic host fingerprinting and xhccm verification of prepositioned resources are implemented. The declared MicroPython profile has completed host preparation, actual 140-object xhccm compilation, internal ELF/BIN linking, unchanged incremental verification and emulated runtime probes. On 2026-12-16 the user confirmed successful MPY resource validation, C compilation and internal ELF/BIN linking on physical hardware. The EC600U project took roughly 2–3 days cumulatively across multiple resumed builds, rather than one precisely timed benchmark. See the authoritative [board validation results](board-validation-results.en.md) for current acceptance and scenario-specific memory measurements. Required Python producers still run during host preparation; xhccm validates, compiles and links on the board. A repeatable shadow preparation entry and whole prepared-directory publication have been tested with real producers, compilation and producer failure. Exhaustive producer input/profile closure remains a separate boundary; application budgets follow [general project budgets](general-project-budgets.md).

## Separation of responsibilities

The validated workflow is **host preparation using the original Python producers → input/profile-bound resource bundle → xhccm validation and actual compilation/linking**. This must not be described as xhccm running Python or natively reproducing every upstream generation recipe. Replacing Python with native generators is a separate future implementation and would require producer-output comparisons.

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

## Implemented generic validation gate

```text
python tools/prepare_resources.py --cwd PROJECT --manifest build/resources.txt --input profile.json --input-list sources.list --output build/generated.h --directory src
xhccm make --resource-manifest build/resources.txt -C PROJECT
```

The host command hashes existing files; it does not execute producers, copy outputs or discover dependencies. A list file is not implicitly an input itself: add `--input sources.list` if its bytes must also be bound. The caller declares the closure and writes producer/profile/ordered-argv metadata explicitly. Live make/driver flags are not automatically compared with that metadata in this first version.

`--resource-manifest` accepts a separate value or `=FILE`, at most once. The path and all record paths resolve against the final directory after every `-C`, not against the manifest's directory. Validation occurs before reading the Makefile, including its `$(info)`/`$(error)` expressions. By default every invocation, including dry-run, rehashes all records. A `completed=N` progress line alone never authorizes skipping entries. Object receipts and resource checkpoints are separate mechanisms.

Persistent validation checkpoints are opt-in. Set `XHCC_RESOURCE_CHECKPOINT=state/new-prefix` and `XHCC_RESOURCE_CONTRACT=<64 lowercase hex>` to record successfully validated entries in immutable `prefix.000001` chunks of up to 64 entries. The trusted caller must bind the exact module/configuration, cwd/preopen mapping and frozen-bundle identity in the contract. To resume, set `XHCC_RESOURCE_RESUME_FROM=state/old-prefix`; **content is skipped only when `XHCC_RESOURCE_FROZEN_ACK=1` is also explicitly set**. Without that acknowledgement, contents are still fully read and hashed. An optional different new output prefix carries completed progress forward; old chunks are never overwritten or appended to.

Frozen acknowledgement accepts a weaker integrity policy: equal regular-file size and precise nonzero mtime do **not** prove unchanged content on FAT. Same-size/same-mtime content changes can go undetected. Use it only with an author-frozen, exclusively owned package. Directories are always enumerated and hashed; metadata changes, unavailable metadata and missing records fall back to SHA, while actual stat errors fail the gate. Syntax, duplicates and all resource limits remain checked. Reports distinguish `hashed` from `reused`.

Chunks bind schema, raw manifest SHA, contract, previous chunk SHA, ordinals/count/length and a complete digest/trailer. A batch is read, authenticated and closed before consumption. The first gap, corrupt/truncated or mismatched chunk stops reuse of that chain; later chunks cannot revive it. Failed current items are never committed. A normal failure may save the successful partial batch; an abrupt trap may lose up to 63 recent items. State read failures discard reuse; state write failures fail the gate. This is neither authenticity nor a power-loss durability guarantee.

Use a pre-existing dedicated state directory disjoint from all protected directory subtrees, resource files and the manifest. Canonical path resolution must work or explicit checkpoint configuration is rejected. Prefixes use canonical POSIX spelling without `./` or `../` components; Windows uses relative POSIX spelling. The output prefix must be unused and differ from the input prefix. Do not place state files in resource inputs or monitored source directories. Checkpoint context, batch and spool metadata share the original 1 MiB requested-heap limit; no large permanent cache is added. Extra stdio/spool-registry costs remain outside that core accounting. Checkpoint preflight rereads the manifest and resolves resource paths, so resuming is not zero I/O.

Explicit stage-isolation packages may instead be checked on a host and then run without `--resource-manifest` on the MCU at the user's request. This is **host-validated input**, not MCU validation or validation checkpoint recovery: inputs must stay frozen between the host check and board execution. Likewise a host-compiled object package tests only the board's final linker. Keep these packages, outputs and evidence separate from full MCU verification/compilation.

The UTF-8 text format is `XHRESOURCES 1` followed by `kind<TAB>lowercase SHA256<TAB>relative POSIX path` records. `input` and `output` hash regular-file bytes. `directory` binds all direct children, including hidden names: sort unsigned UTF-8 basename bytes and hash `F<TAB>name<LF>` or `D<TAB>name<LF>`. Directories are not recursively traversed; declare each relevant source directory. Final symlink/reparse points and special children are rejected; parent paths are trusted author paths, not a filesystem sandbox.

Limits are 8192 records, 512 outputs, 512 directories, 8192 direct children per directory, 511-byte paths, 1 MiB manifest and 1 MiB live verifier requested heap (excluding libc overhead). Fixed stack usage is separate from this requested-heap cap. The checkpoint build's measured optimized core call chain is about 10.6 KiB before libc/runtime frames; checkpoint canonicalization adds scratch, so do not apply the earlier unconditional <8 KiB estimate to this mode. Independent caps need not be simultaneously attainable. LF/CRLF records are accepted; unknown records, malformed hashes, duplicate same-kind paths and unsupported paths fail. Absolute paths, backslashes and colons are not supported.

Only verified `output` names become satisfied graph leaves, with changed=false and no generator/FORCE traversal, even under `-B`. Names match exactly; `./generated.h` is distinct from `generated.h`. Unlisted targets retain normal behavior. Phony/output conflicts diagnose on traversal before that target's recipe; a later conflict does not roll back earlier independent recipes. Validation itself never modifies files. Callers must keep the workspace exclusive after checking; the manifest is trusted author input, not an authenticated signature.

## Generic directory publication

`python tools/publish_resources.py --staging STAGED --destination LIVE [--report REPORT]` publishes one already prepared directory. The caller must first place resources and their manifest in that one state directory with correct final logical paths. This command neither runs producers nor validates or rewrites manifest contents, and the existing separate BUILD manifest/genhdr layout has not been migrated to it.

The tool validates bounded regular-file trees, copies a sibling candidate, checks streamed SHA-256 values, and preserves old file mtime when bytes are equal. Changed files retain staging mtime. Only after candidate validation does it rename live to a backup and install the candidate. An installation error attempts rollback. If rollback also fails, the error explicitly reports where the old state remains and live may be absent; successful install with failed backup cleanup returns a warning and retained backup path. Candidate cleanup errors preserve the original failure and report retained temporary state.

This is a serialized rollback transaction, not crash-atomic or safe for concurrent readers: there is a brief interval without a live directory. The caller must exclude readers/writers. Limits are 8192 files, 256 MiB and 511 UTF-8 bytes per relative path; symlink/reparse/special entries, case-colliding siblings and overlapping source/destination paths are rejected. It does not establish producer-failure safety until a project actually runs its producers outside live state and uses this publication boundary.

Fifteen host tests cover success/new destinations, unchanged mtimes, copy/hash/rename failures, rollback failure, retained backups and cleanup warnings, boundaries and CLI reporting. Two real filesystem cases are skipped where the Windows host lacks symlink privilege or cannot create case collisions; corresponding applicable rejection checks remain covered.

## Repeatable minimal-profile preparation entry

```text
python tools/prepare_micropython.py --config CONFIG.json --report EXTERNAL-REPORT.json
```

The strict schema-1 `minimal-mcu` config declares project_root, a safe relative BUILD name, source_paths (or source_input_list), source_directories, producer_inputs, package/module/toolchain files, make/python/gcc paths with expected version substrings, declared environment overrides and ordered cflags. Only declared environment overrides are recorded; other inherited environment is not claimed reproducible. The tool fixes CROSS=1, MCU-only, no frozen modules/compression/plugin, `HEADER_BUILD=BUILD/prepared/genhdr`, and requires the corresponding `-IBUILD/prepared` include path.

It copies bounded declared source inputs into a disposable shadow with the same logical relative paths, expands declared source directories to immediate files and member directories, and runs the real four-header GNU/Python producer graph. It never copies an existing live generated tree into the producer. Tools and live declared inputs are SHA-pinned before and after; readonly installed tool executables may be hardlinked, while shadow copies remain independent. Source and identity snapshot mutation prevents publication.

The complete `BUILD/prepared` directory contains genhdr, identity copies/profile and a manifest authored in the shadow using final logical path spelling. It is published through the rollback directory tool only after producer success and input/membership checks. Reports and producer stdout/stderr live outside the project. The tool does not execute the consumer compiler or discover exhaustive dependencies. The caller must serialize readers/writers.

Real validation used an independent 8272-file / 43975808-byte tested-profile project and private packages. An initial installed-Python hardlink rejection and a plugin/g++ producer failure were retained, then fixed in the entry/config; final Miniconda preparation succeeded. The published manifest has 4087 records and 49 generated outputs; xhccm then compiled 140 targets and an unchanged invocation compiled zero. A deliberate clone-only makeqstrdata failure after output returned exit 7; preparation returned failure without publication. All 310 prepared files and 280 object/depfiles retained bytes and mtimes. During the script edit the old C gate correctly rejected stale input; after exact script restoration it verified successfully and another unchanged compile issued zero commands.

These results use host pre/post pins and published snapshots for external packages/tools. The C gate checks snapshot bytes, not their live originals. The trusted consumer runner additionally compares actual private package hashes and ordered invocation/profile values before launch. Arbitrary direct CLI flags/live package or toolchain equality, exhaustive negative-lookup closure, crash-atomic publication and full upstream generator execution inside xhccm are not claimed.

## Checked consumption entry

```text
python tools/run_prepared_micropython.py --config CONFIG.json --wasmtime WASMTIME --report EXTERNAL.json --targets-file targets.list
```

The consumer uses the same strict config as preparation and requires equality with the published profile (object field order is ignored, ordered arrays such as cflags are not). Before writing its BUILD-local wrapper or starting a process, it hashes every declared live host pin and checks published snapshot mappings/bytes, including source inputs, packages, toolchain files, tools and module. Commands are constructed from these values, not arbitrary extra compiler flags. Targets are explicit normalized relative names; option/assignment/shell injection is rejected. Targets files are bounded UTF-8 LF lists. Reports and sibling logs must be outside the project and must not overwrite declared inputs.

`--check-only` performs host checks only, without a wrapper write or module launch. `--dry-run` actually starts fixed xhccm make `-n`, including C resource validation and graph parsing, and only prints recipes. Normal mode invokes the module and then rechecks live pins and the caller-selected runtime. The runtime SHA is recorded but is not pinned by the producer profile. Wrapper content is written only when different to preserve incremental behavior. Live changes detected after execution report failure; they cannot roll back already-written build artifacts. Readers/writers must still be serialized.

This host entry binds its own effective flags, module and live package files to the trusted preparation profile. It does not add automatic profile enforcement to arbitrary direct C/WASI invocations, authenticate the author, discover an exhaustive dependency closure or make inherited undeclared environment reproducible.

Real consumer-entry validation used a fresh tested-profile clone and 235 private package files: 49 resources were prepared, then 140 targets compiled through this entry with all objects byte-equal to the prior reference. A second invocation issued zero compiler commands. Eleven normal-entry negative cases rejected before process launch (flags/order, module/package declaration, targets and live module/package/source/producer bytes). An added source-directory member instead reached actual `--dry-run` C validation and failed its directory digest. All private changes were restored; 591 new BUILD files and 24971 declared old protected files retained bytes and mtimes. This is the declared tested-profile scope, not exhaustive whole-repository discovery.

## Unified host firmware entry

```text
python tools/build_micropython_firmware.py --prepare --config PREP.json --firmware-config LINK.json --wasmtime WASMTIME --report EXTERNAL.json
```

`--prepare` explicitly runs the existing host producer entry; without it, published resources must already exist. The checked consumer then compiles the ordered objects, and a separate idempotent link-only Makefile invokes the internal linker in the same fixed module for ELF and BIN. This composes separate Wasmtime stage invocations; it does not claim one process runs Python or every original upstream recipe.

Firmware schema 1 declares ordered BUILD-relative object targets, pinned runtime object records, a pinned linker script, BUILD-relative ELF/BIN names and optional literal entry symbol. Runtime producer/license/provenance metadata is retained without claiming verified corresponding source. Total object/runtime inputs are capped at 256. Runtime/script live hashes are checked before compilation and before/after linking; config/runtime identities are checked between stages. Normalized output and wrapper paths cannot overwrite declared inputs. Compile failure or missing objects prevents linking, and outputs require nonempty files with ELF magic for the ELF target.

`--check-only` performs host preflight without wrapper/module execution. `--dry-run` runs the module's make -n stages, but needs existing objects for the link graph: compile dry-run does not create them. Neither accepts `--prepare`. The host checks the live module against prepared profile pins; the C gate checks the manifest and its published snapshots. Frozen NuttX no-replace/versioned-output workflows remain separate from this host incremental replacement workflow.

Real unified-entry validation used a new source-only clone, 235 private package files, a fixed 66d33b module and eight explicitly pinned GCC runtime members. One `--prepare` invocation genuinely generated 49 resources, compiled 140 objects and invoked the internal linker twice for ELF/BIN. All objects and firmware bytes match the prior reference. A second invocation without preparation issued zero compile/link recipes and retained all new BUILD bytes and mtimes. Wrong runtime/script digests and an actual private runtime mutation were rejected before compilation, with build state preserved and the runtime restored.

The fresh ELF path passed independent natural Reset→main and six REPL phases under the explicit simulator model. Parent report/config identity remained fixed throughout. This validates the unified host entry for the declared profile, not original Python/shell/DFU recipes inside xhccm or physical-board operation.

## Configuration examples and repeat regression

[Configuration templates](../examples/micropython-prepared/README.md) document the strict fields, path conventions and inventory responsibilities. They deliberately contain failing placeholders, partial input/object/runtime examples and zero digests; they are not a complete portable source closure or a working default runtime distribution. Replace them with audited identities and complete lists for the selected profile.

```text
python tools/test_micropython_firmware.py --config PREP.json --firmware-config LINK.json --wasmtime WASMTIME --report EXTERNAL.json
```

The regression driver calls the existing workflow twice and preserves child reports/logs. Preparation is explicit and applies only to the first call. It checks all BUILD files (bounded 30000 files/512 MiB) and requires the second call to execute zero compile/link commands with identical file set, SHA-256, bytes and mtime. Each stage independently flattens bounded ARM ELF32 PT_LOAD segments by physical address and compares the BIN. It does not run emulator probes.

`--expect-fresh` requires initial compile commands equal to the declared object count and exactly two link commands; `--expect-objects N` additionally checks the declared count and enables the same fresh assertion. Neither deletes outputs. Use a new BUILD and matching configs when requesting freshness. Existing-build regression was actually run without these flags: both calls had zero compile/link commands, 594 files were unchanged, and the 527728-byte three-segment image at 0x08000000 matched BIN. Its report explicitly records fresh_requested=false and fresh_build_verified=false.

## Remaining project-level binding and preparation

A generic resource manifest should be checked on every invocation before targets are treated as satisfied. It must bind ordered argv (including repeated defines/undefines and include order), configuration/environment, tool/package identity, scripts, source/header closure and membership, and output bytes. File count, path length and manifest size need explicit bounds; file hashing should stream rather than load entire input trees into RAM.

Checks must reject missing, modified and added relevant inputs, stale flags or scripts, missing outputs and changed fragment membership. A source edit requiring regeneration must fail with a preparation instruction rather than silently compiling against stale QSTRs. Existing outputs with equal bytes should retain mtime; import should stage and publish with the existing output-policy guarantees. Path mappings must associate bundle resources with the selected logical BUILD directory.

Only individually declared, fully verified resource targets may be treated as already satisfied. FORCE, generated dependencies and parent update state need explicit semantics; there must be no blanket skip of all generators or shell recipes. The design must also account for the current parser's rejection of duplicate explicit recipes, rather than assuming GNU recipe replacement works.

The compiler's existing FNV request fingerprint is not SHA-256. This implementation adds an independent C99 incremental SHA-256 module under the project MIT license. Native and WASI tests each cover 203 vectors/segmentations, including standard vectors, padding boundaries and one million `a` bytes against Python hashlib. The C verifier streams files through this implementation; host hashing alone is not used as evidence of application-side verification. This remains a staleness mechanism, not manifest authenticity. These historical native/WASI SHA tests are distinct from the subsequent user-confirmed MCU resource validation and MPY build in the [board results](board-validation-results.en.md).

## Compilation recipe adaptation

The original `compile_c` uses a shell failure branch and cp/sed/rm dependency postprocessing. An explicit SD build profile can override that macro after original includes, call xhcc directly and request `-MD -MP -MF file.P`. Automatic-variable suffix references now support `$(@:.o=.P)`, and production tests check real ELF and dependency outputs. This does not claim the driver's dependency text is byte-identical to upstream sed output; removed-header, escaping and incremental behavior require their own tests. Unadapted shell operators must continue to fail during actual execution.

## Completion gates and recorded acceptance

The declared-profile host gates below have passed, as documented in the following historical runs. The user also confirmed physical-board resource validation, compilation and internal ELF/BIN linking on 2026-12-16; see [board results](board-validation-results.en.md). Each future profile still needs its own checks.

1. Run the real host producers and construct the source/profile-bound bundle.
2. Implement import/verification and stale-resource negative tests.
3. Have xhccm actually compile all 140 reference sources, logging current-module object identities.
4. Have the application link the 148 declared inputs, identifying the eight external runtime members and preserving their license/provenance limitations.
5. Validate ELF/BIN, natural Reset/REPL, unchanged incremental builds, source updates and stale-resource rejection.

A successful dry-run proves planned traversal and command printing only. It does not prove any of these execution gates.

## Recorded first real prepared build

The new SD `build-xhccm-first` used genuine GNU make/Python producers (7.870 seconds), producing 49 resources whose SHA-256 values all match the retained reference. A fixed xhccm module from source basis b3d3cda then compiled the actual 140-source/object reference set, producing 140 ARM ELF objects and 140 `.P` files. All 140 object hashes match the earlier standalone compiler reference; NLR instruction and seven startup relocation gates passed.

The first compilation used a 3962-record inventory. Postcompile dependency audit found two missing extmod headers; both and their directory membership were added without erasing the first manifest. A subsequent actual unchanged invocation under the strengthened 3965-record, 472236-byte manifest issued zero compilation commands, with identical SHA-256 and mtime_ns for all 329 object/dep/resource files. All 223 observed compiler include paths are now listed. This is evidence of actual compilation and unchanged incremental behavior, not a retrospective claim that the first inventory was complete.

Remaining boundaries: 22 external GNU producer headers have host SHA pins but their live originals are not checked by the WASI manifest; linemarkers do not prove exhaustive or negative-lookup closure. Invocation flags are compared by the trusted host runner, not automatically by arbitrary C CLI calls. The independent project stale-resource and successful source-update tests below are now recorded; producer failure recovery and automatic live CLI binding remain outside that evidence. Host preparation and xhccm consumption remain separate execution stages.

## Internal firmware link and fresh runtime probes

The same fixed 66d33b xhccm module subsequently ran a separate explicit link Makefile, internally invoking its own linker for 140 compiled objects plus eight declared GCC runtime members. Both ELF and BIN completed in one Wasmtime/xhccm invocation (117.895 seconds, exit 0); no external linker subprocess performed the link. This declared link graph complements the earlier adapted original compile graph; it does not execute the upstream SIZE/OBJCOPY/DFU/deploy recipes.

ELF is 1351124 bytes, SHA-256 `f8273f2172c0f243b383733121af03c8593310fd444ca083ff84d820535f41e6`; BIN is 527728 bytes, SHA-256 `951e37c4dc74bea1f3df7124043bbcc1fee5045f820623dbb77d5e6335a71b1a`. Both match the prior independently linked reference. Binary matches independent Flash PT_LOAD flattening; GNU objcopy's four trailing alignment-zero difference remains recorded. The linker reported 148 objects, 2047 sections, 22275 symbols and 2767784 requested heap bytes against its configured 12 MiB cap; requested heap is not total task RAM.

Fresh probes bound the new `build-xhccm-first/firmware.elf` path and immutable manifests: natural Reset reached main in 128853 instructions, and a second independent Reset passed all six REPL phases, including float-disabled TypeError/prompt and print(6) recovery. CPU writes covered all 8016 data and 2512 BSS bytes, matched independent ELF VMA/Flash LMA expectations and cleared BSS. No register presets, data precopy, ROM patches or function substitution were used. The explicit MMIO/USART simulation is not physical-board validation. The eight external runtime members retain their existing licensing and unverified corresponding-source provenance boundaries.

An actual second invocation of the same link graph returned 0 in 2.796 seconds with zero recipes; 339 checked files retained SHA-256 and mtime_ns. The full input seal covers 7705 pins. This unchanged-link result complements the earlier zero-compile incremental test; it is separate from the source-update/regeneration test below.

## Independent stale-resource and source-update run

A separate tested-profile clone and private package copy were used; no original/source-success BUILD was mutated or hardlinked. A complete source-copy preflight rejected 61834 files / 2077748326 bytes before copying. The documented bounded subset then copied 8272 files / 43975808 bytes, with coverage checks for 3632 source inputs, 235 package inputs and the 223 observed compiler includes. This subset is not a claim that all vendor repository content was cloned. The actual source assertion used a 30000-file / 512 MiB cap while the first ledger stated 20000 / 200 MiB; both admitted the actual subset, and the discrepancy remains recorded.

Fresh host producers succeeded (9.248 seconds), then xhccm compiled 140 unique objects (22.991 seconds). A baseline unchanged run issued zero compile commands. The baseline resource manifest had 3964 records; later source-update preparation used a distinct 3965-record manifest rather than silently replacing its identity. The added input binds sourceupdate.py itself; the existing main.c, input-list and profile digests changed as recorded.

Eight real mutations were rejected by the C gate with zero compilations: source text, bound header, producer script, private package resource, generated output bytes, missing generated output, unlisted source member and unlisted fragment member. The two added-member cases were checked against directory records and the diagnosed parent path. Other artifacts retained bytes and mtime; each mutated file was restored exactly and the verified-resource target succeeded again. A stale flags case was rejected by the trusted runner before process launch, not by arbitrary C CLI enforcement. The first source-rejection test misread the error wording; that test-only failure and its corrected digest/path assertions were retained.

The successful update appended `int xhccm_incremental_marker=17;` to clone main.c. The old manifest rejected it; a genuine GNU/Python `-B` regeneration then ran in the clone genhdr directory (5.598 seconds). All 49 resulting files had equal bytes, so their prior mtimes were restored. With a newly prepared manifest, the actual 140-target invocation recompiled only main.o (7.374 seconds). Its SHA changed from `9727b02113c34b0d315bcb33f082c4dad7918a94bab3831e7e02bc46ac67f081` to `51204fc23cf44fe54ae9d4dcaae8dab38a3ca018fabd904d22494102298406ee`; independent ELF inspection found a four-byte GLOBAL OBJECT marker containing `11000000` (17). The next invocation issued zero compilation commands (7.244 seconds), with stable outputs.

All 15795 declared protected paths retained SHA and mtime; this is the recorded historical/subset/prior-build/package inventory, not a before/after hash of the full 61834-file SD tree. Regeneration was performed in place inside the isolated clone and restored mtimes after success; it was not isolated staging/atomic selective publication. Producer-failure atomic recovery, mutation-variant linking/runtime probes and the existing external-toolchain/profile limitations remain unproven.
