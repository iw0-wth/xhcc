# Low-memory ELF globals resolution verification

This directory contains a native-only experiment and source regression tests. No COM, board, card, firmware module build, shared build output, or running board command is used. Generated programs and ELF outputs stay in this directory and are ignored by Git.

The frozen pre-edit translation unit is [elf_link.original.c](elf_link.original.c). SHA-256: `167341aa2ce3ee8043ca2043fb343c5421fb4ea3334419e7f9f76fb311c9eaeb`. The changed production source is [elf_link.c](../../src/link/elf_link.c). Exact source hashes are in [source-hashes.json](source-hashes.json), and the reviewable source-only diff is [linker-globals.patch](linker-globals.patch). No prior large-map prototype was present at the supplied locations, so none was ported or overwritten.

## Algorithm and semantic proof

The extra allocation is exactly `total_symbols * sizeof(uint32_t)`, via the existing bounded `take()` allocator. It is released by `drop()` on both success and semantic-error exits. Allocation failure occurs before mutations. Zero symbols require no allocation. An iterative in-place heapsort orders indexes by `(strcmp(name), original index)`. No recursion, pointer maps or second sort buffer are used.

A mutation-free first pass scans each name group in original index order, preserving the competition between duplicate-strong and invalid-COMMON errors within the inner loop. A failing group always fails on its first eligible outer index. Taking the smallest such index identifies precisely where the original outer loop stops, without leaking lexical group order into the diagnostic.

A second pass aggregates the first maximum rank, COMMON size and alignment per group, then applies only outer indexes strictly before that stopping point. An outer already at maximum rank keeps itself, because the original best starts at itself and only changes on strictly greater rank. Lower-ranked outers select the first maximum in original index order. COMMON maxima are invariant under the original size/value mutations; eligible COMMON winners receive those maxima individually. Mutations of later symbol indexes caused by earlier outers are retained, while later outers' own winner updates are suppressed. Names, binding and rank never mutate, and different names cannot affect one another. Thus lexical processing order preserves the final partial state even on errors.

The actual frozen source skips `!b->bind` inner records and writes `a->winner` only after the entire inner loop succeeds. Tests follow that actual behavior. Local records are present in the sorted index but do not contribute rank or COMMON values. All `Sym` bytes, including winner, resolved, size and value, are compared against the frozen implementation.

Owner lookup uses an upper-bound binary search across successfully scanned objects' monotonically increasing bases, then checks the range. Empty objects with repeated bases, gap probes and indexes at/past the end are tested. Production calls occur after all successful scans; scan itself does not call symbol lookup.

Work is `O(N log N)` name comparisons plus linear group passes, with `O(log objects)` owner lookup and constant stack space (excluding the length cost of strcmp). Large all-equal groups also remain within this bound. The only unrelated textual adjustment splits an existing misleading-indentation line in stream_metadata so the changed entire translation unit passes strict GCC warnings.

## Reproduction on this host

From the repository root in PowerShell:

```powershell
$env:PATH='D:\msys64\ucrt64\bin;'+$env:PATH
D:\miniconda3\python.exe tests/link-globals-optimized/run.py --cc D:\msys64\ucrt64\bin\gcc.exe --fuzz 1000 --corpus build/two-stage-board-kits/xhcc-link/project/ports/minimal/Board-link-002.mk
D:\miniconda3\python.exe tests/link-globals-optimized/integration.py --cc D:\msys64\ucrt64\bin\gcc.exe --corpus build/two-stage-board-kits/xhcc-link/project/ports/minimal/Board-link-002.mk
D:\arm-none-eabi\bin\arm-none-eabi-gcc.exe -std=c99 -Os -Wall -Wextra -Werror -mcpu=cortex-a5 -mthumb -Iinclude -c src/link/elf_link.c -o tests/link-globals-optimized/elf_link.cortex-a5.o
```

The differential runner compiles the complete original and candidate translation units, then extracts the tested static functions verbatim into instrumented native harnesses. The frozen original requires an exception for its existing misleading-indentation warning. The candidate full translation unit and both generated harnesses compile with `-Wall -Wextra -Werror`. The integration runner compiles the full real linker and host filesystem adapter; existing indentation warnings in unchanged ld_script and relocation dependencies are suppressed separately. No link function is replaced by a stub.

## Results

[results.json](results.json) records 1,515 passing differential cases: 11 targeted edges, 1,000 deterministic mixed/error fuzz cases, 500 deterministic successful weak/COMMON/local fuzz cases, three 12,000-symbol adversarial cases (sorted, reverse, all equal), and the real ordered 148-object corpus. Every case checks full symbol bytes, exact diagnostic and return value, no requested-byte leak, and exact 4N scratch peak. The large cases also enforce deterministic comparison/lookup count bounds.

For the real 22,275-symbol corpus, instrumented globals-only host CPU time was 34.263 s original versus 0.053 s candidate. Name comparisons fell from 194,128,489 to 617,185; symbol lookups from 699,999,093 to 1,286,256. (The commonly cited G*S estimate is an upper bound: original skips local inner records before strcmp.) Scratch is exactly 89,100 bytes. A limit of 89,099 bytes fails with `ELF link memory budget exceeded`, zero allocations/leaks and unchanged symbol state; 89,100 succeeds. Baseline metadata is deliberately excluded in this isolated scratch-boundary test.

[corpus-manifest.json](corpus-manifest.json) freezes per-object SHA-256 and original makefile order: 148 objects, 1,498,068 bytes. CRC32 of the concatenated raw payloads in this order is `c84c2da4`; this must not be confused with path-framed/native-order identity recipes.

[integration-results.json](integration-results.json) records a complete native link through the public report API using the real linker script. Original and candidate ELF bytes are identical: 1,351,124 bytes, SHA-256 `f8273f2172c0f243b383733121af03c8593310fd444ca083ff84d820535f41e6`. Both report 148 objects, 2,047 sections, 22,275 symbols and 1,911,828 requested heap bytes at peak. The scratch allocation is freed before later layout/output work, and does not increase this full-run peak. Host wall timings vary with concurrent activity; the first integration measured 54.80 s original versus 4.04 s candidate. The runner also checks the candidate public API with an explicit 3 MiB limit and identical ELF output.

The actual configurable defaults are in [xh_elf_link.h](../../include/xh_elf_link.h): 32 objects, 8,192 symbols, 512 KiB heap. The 148-object corpus exceeds those defaults even before this change, so the native integration uses explicit expanded profile defines (256 objects, 32,768 symbols, 4,096 sections, 1 MiB names, 4 MiB maximum heap). No defaults or release profile flags were changed. Requested heap reports exclude allocator overhead, stack, filesystem internals and runtime memory. These timings describe this native experiment only; they do not establish a board ETA or guest deployment budget. The project has separately confirmed successful MicroPython compilation and linking on physical hardware; see [board validation results](../../docs/board-validation-results.en.md) for the board scenarios and measurement boundaries.
